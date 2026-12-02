/*-------------------------------------------------------------------------
 *
 * bloomfilter.cpp
 *	  Space-efficient set membership testing
 *
 * A Bloom filter is a probabilistic data structure that is used to test an
 * element's membership of a set.  False positives are possible, but false
 * negatives are not; a test of membership of the set returns either "possibly
 * in set" or "definitely not in set".
 *
 * Ported from PostgreSQL src/backend/lib/bloomfilter.c.
 *
 * Portions Copyright (c) 2018-2024, PostgreSQL Global Development Group
 * Portions Copyright (c) 2026, openGauss Contributors
 *
 * IDENTIFICATION
 *	  contrib/amcheck/bloomfilter.cpp
 *
 *-------------------------------------------------------------------------
 */
#include "postgres.h"
#include "knl/knl_variable.h"

#include <cmath>

#include "access/hash.h"
#include "port/pg_bitutils.h"

#include "bloomfilter.h"

#define MAX_HASH_FUNCS 10
#define BYTES_PER_KB 1024
#define MIN_BITSET_BYTES (UINT64CONST(1024) * BYTES_PER_KB)
#define BLOOM_BYTES_PER_ELEMENT 2
#define POPCOUNT_CHUNK_BYTES (1024 * 1024 * 1024)
#define MAX_BLOOM_POWER 32
#define BYTE_INDEX_SHIFT 3
#define BIT_IN_BYTE_MASK 7
#define HALF_WORD_BITS 32
#define MIX32_SHIFT1 16
#define MIX32_SHIFT2 13
#define MIX32_MULT1 0x85ebca6bU
#define MIX32_MULT2 0xc2b2ae35U
#define FNV1A32_OFFSET_BASIS 2166136261U
#define FNV1A32_PRIME 16777619U

struct amcheck_bloom_filter {
    /* K hash functions are used, seeded by caller's seed */
    int k_hash_funcs;
    uint64 seed;
    /* m is bitset size, in bits.  Must be a power of two <= 2^32.  */
    uint64 m;
    unsigned char bitset[FLEXIBLE_ARRAY_MEMBER];
};

static int my_bloom_power(uint64 target_bitset_bits);
static int optimal_k(uint64 bitset_bits, int64 total_elems);
static void k_hashes(amcheck_bloom_filter *filter, uint32 *hashes, unsigned char *elem, size_t len);
static inline uint32 mod_m(uint32 val, uint64 m);

/*
 * Create Bloom filter in caller's memory context.  We aim for a false positive
 * rate of between 1% and 2% when bitset size is not constrained by memory
 * availability.
 *
 * bloom_work_mem is sized in KB.  The bitset is always sized as a power of two
 * number of bits, and the largest possible bitset is 512MB (2^32 bits).
 */
amcheck_bloom_filter *amcheck_bloom_create(int64 total_elems, int bloom_work_mem, uint64 seed)
{
    amcheck_bloom_filter *filter = NULL;
    int bloom_power;
    uint64 bitset_bytes;
    uint64 bitset_bits;

    total_elems = Max(total_elems, 1);

    /*
     * Aim for two bytes per element; this is sufficient to get a false
     * positive rate below 1%, independent of the size of the bitset or total
     * number of elements.
     */
    bitset_bytes = Min((uint64)bloom_work_mem * BYTES_PER_KB, (uint64)total_elems * BLOOM_BYTES_PER_ELEMENT);
    bitset_bytes = Max(MIN_BITSET_BYTES, bitset_bytes);

    /* Size in bits should be the highest power of two <= target */
    bloom_power = my_bloom_power(bitset_bytes * BITS_PER_BYTE);
    bitset_bits = UINT64CONST(1) << bloom_power;
    bitset_bytes = bitset_bits / BITS_PER_BYTE;

    /* Allocate bloom filter with unset bitset (at most 512MB, below MaxAllocSize) */
    filter = (amcheck_bloom_filter *)palloc0(offsetof(amcheck_bloom_filter, bitset) + bitset_bytes);
    filter->k_hash_funcs = optimal_k(bitset_bits, total_elems);
    filter->seed = seed;
    filter->m = bitset_bits;

    return filter;
}

void amcheck_bloom_free(amcheck_bloom_filter *filter)
{
    pfree(filter);
}

void amcheck_bloom_add_element(amcheck_bloom_filter *filter, unsigned char *elem, size_t len)
{
    uint32 hashes[MAX_HASH_FUNCS];

    k_hashes(filter, hashes, elem, len);

    /* Map a bit-wise address to a byte-wise address + bit offset */
    for (int i = 0; i < filter->k_hash_funcs; i++) {
        filter->bitset[hashes[i] >> BYTE_INDEX_SHIFT] |= 1 << (hashes[i] & BIT_IN_BYTE_MASK);
    }
}

/*
 * Returns true if the element is definitely not in the set of elements
 * observed by amcheck_bloom_add_element().  Otherwise, returns false.
 */
bool amcheck_bloom_lacks_element(amcheck_bloom_filter *filter, unsigned char *elem, size_t len)
{
    uint32 hashes[MAX_HASH_FUNCS];

    k_hashes(filter, hashes, elem, len);

    for (int i = 0; i < filter->k_hash_funcs; i++) {
        if (!(filter->bitset[hashes[i] >> BYTE_INDEX_SHIFT] & (1 << (hashes[i] & BIT_IN_BYTE_MASK)))) {
            return true;
        }
    }

    return false;
}

/* What proportion of bits are currently set? */
double amcheck_bloom_prop_bits_set(amcheck_bloom_filter *filter)
{
    uint64 bitset_bytes = filter->m / BITS_PER_BYTE;
    uint64 bits_set = 0;

    for (uint64 done = 0; done < bitset_bytes;) {
        int chunk = (int)Min(bitset_bytes - done, (uint64)POPCOUNT_CHUNK_BYTES);
        bits_set += pg_popcount((char *)filter->bitset + done, chunk);
        done += (uint64)chunk;
    }

    return bits_set / (double)filter->m;
}

/*
 * Which element in the sequence of powers of two is less than or equal to
 * target_bitset_bits?  Bitset is never allowed to exceed 2 ^ 32 bits (512MB).
 */
static int my_bloom_power(uint64 target_bitset_bits)
{
    int bloom_power = -1;

    while (target_bitset_bits > 0 && bloom_power < MAX_BLOOM_POWER) {
        bloom_power++;
        target_bitset_bits >>= 1;
    }

    return bloom_power;
}

/*
 * Determine optimal number of hash functions based on size of filter in bits,
 * and projected total number of elements.
 */
static int optimal_k(uint64 bitset_bits, int64 total_elems)
{
    int k = (total_elems > 0) ? (int)rint(log(2.0) * bitset_bits / total_elems) : 1;

    return Max(1, Min(k, MAX_HASH_FUNCS));
}

/* murmur3 32-bit finalizer */
static inline uint32 mix32(uint32 h)
{
    h ^= h >> MIX32_SHIFT1;
    h *= MIX32_MULT1;
    h ^= h >> MIX32_SHIFT2;
    h *= MIX32_MULT2;
    h ^= h >> MIX32_SHIFT1;
    return h;
}

/* 32-bit FNV-1a, used as the second hash function independent of hash_any() */
static inline uint32 fnv1a32(const unsigned char *elem, size_t len, uint32 seed)
{
    uint32 h = FNV1A32_OFFSET_BASIS ^ seed;

    for (size_t i = 0; i < len; i++) {
        h ^= elem[i];
        h *= FNV1A32_PRIME;
    }
    return mix32(h);
}

/*
 * Generate k hash values for element, using enhanced double hashing on top of
 * two independent 32-bit hashes.
 *
 * PostgreSQL derives both from hash_any_extended(), which the openGauss
 * server does not export to extensions, so the seeded hash_any() result and a
 * seeded FNV-1a hash are used instead.
 */
static void k_hashes(amcheck_bloom_filter *filter, uint32 *hashes, unsigned char *elem, size_t len)
{
    uint32 x;
    uint32 y;
    uint64 m;

    x = mix32(DatumGetUInt32(hash_any(elem, (int)len)) ^ (uint32)filter->seed);
    y = fnv1a32(elem, len, (uint32)(filter->seed >> HALF_WORD_BITS));
    m = filter->m;

    x = mod_m(x, m);
    y = mod_m(y, m);

    hashes[0] = x;
    for (int i = 1; i < filter->k_hash_funcs; i++) {
        x = mod_m(x + y, m);
        y = mod_m(y + i, m);

        hashes[i] = x;
    }
}

/* Calculate "val MOD m" inexpensively; m is a power of two */
static inline uint32 mod_m(uint32 val, uint64 m)
{
    Assert(m <= PG_UINT32_MAX + UINT64CONST(1));
    Assert(((m - 1) & m) == 0);

    return val & (m - 1);
}
