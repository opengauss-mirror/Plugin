/*
 * Copyright (c) 2026 pg_hashids openGauss port contributors.
 * pg_hashids is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 *
 * hashids.cpp
 *
 * Hashids algorithm implementation for openGauss.
 *
 * Derived from hashids.c 1.2.1 (https://github.com/tzvetkoff/hashids.c)
 * as bundled with pg_hashids 1.3.0 (https://github.com/iCyberon/pg_hashids).
 * Portions Copyright (c) 2013 Magnus Persson (MIT License).
 *
 * openGauss port changes:
 *   - included postgres.h first, compiled as C++ (openGauss contrib rule);
 *   - palloc()/pfree() are used as the allocator, as in the original port;
 *   - hashids_errno is thread-local because openGauss is multi-threaded;
 *   - NULL salt and oversized salt no longer rely on undefined behavior.
 */
#include "postgres.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

#include "securec.h"
#include "securec_check.h"

#include "hashids.h"

/* branch prediction hinting */
#if defined(__GNUC__) || defined(__clang__)
#   define HASHIDS_LIKELY(x)        (__builtin_expect(!!(x), 1))
#   define HASHIDS_UNLIKELY(x)      (__builtin_expect(!!(x), 0))
#else
#   define HASHIDS_LIKELY(x)        (x)
#   define HASHIDS_UNLIKELY(x)      (x)
#endif

/* thread-local storage: openGauss runs one process with many threads */
#if defined(_MSC_VER)
#   define HASHIDS_TLS __declspec(thread)
#elif defined(__GNUC__)
#   define HASHIDS_TLS __thread
#else
#   define HASHIDS_TLS
#endif

/*
 * Named constants for the values used by the original algorithm. The values
 * must not be changed: they guarantee that the encoded output stays
 * byte-for-byte compatible with pg_hashids 1.3.0.
 */
#define HASHIDS_HALF 2
#define HASHIDS_MIN_SEPARATORS_COUNT 2
#define HASHIDS_ENCODED_ZERO_LENGTH 2
#define HASHIDS_HASH_MOD_BASE 100
#define HASHIDS_TRAILING_GUARD_POSITION 2
#define HASHIDS_HEX_EXTRA_LENGTH 2
#define HASHIDS_HEX_BASE 16
#define HASHIDS_HEX_LAST_DECIMAL_VALUE 9
#define HASHIDS_HEX_FIRST_LETTER_VALUE 10
#define HASHIDS_LOG2_TABLE_INDEX_SHIFT 58

/* thread-safe hashids_errno indirection */
HASHIDS_TLS int hashids_errno_val;

int *hashids_errno_addr(void)
{
    return &hashids_errno_val;
}

/* default alloc() implementation */
static inline void *hashids_alloc_f(size_t size)
{
    return palloc0(size);
}

/* default free() implementation */
static inline void hashids_free_f(void *ptr)
{
    pfree(ptr);
}

void *(*_hashids_alloc)(size_t size) = hashids_alloc_f;
void (*_hashids_free)(void *ptr) = hashids_free_f;

/* fast ceil(x / y) for size_t arguments */
static inline size_t hashids_div_ceil_size_t(size_t x, size_t y)
{
    if (y == 0) {
        return x;
    }

    return x / y + !!(x % y);
}

/* fast ceil(x / y) for unsigned short arguments */
static inline unsigned short hashids_div_ceil_unsigned_short(unsigned short x,
    unsigned short y)
{
    if (y == 0) {
        return x;
    }

    return x / y + !!(x % y);
}

/* fast log2(x) for unsigned long long */
static const unsigned short hashids_log2_64_tab[64] = {
    63,  0, 58,  1, 59, 47, 53,  2,
    60, 39, 48, 27, 54, 33, 42,  3,
    61, 51, 37, 40, 49, 18, 28, 20,
    55, 30, 34, 11, 43, 14, 22,  4,
    62, 57, 46, 52, 38, 26, 32, 41,
    50, 36, 17, 19, 29, 10, 13, 21,
    56, 45, 25, 31, 35, 16,  9, 12,
    44, 24, 15,  8, 23,  7,  6,  5
};

static inline unsigned short hashids_log2_64(unsigned long long x)
{
    unsigned long long shift = 1;
    size_t table_size = sizeof(hashids_log2_64_tab) /
        sizeof(hashids_log2_64_tab[0]);

    while (shift < table_size) {
        x |= x >> shift;
        shift <<= 1;
    }

    /* pure evil : ieee abuse */
    return hashids_log2_64_tab[
        ((unsigned long long)((x - (x >> 1)) * 0x07EDD5E59A4E28C2)) >>
        HASHIDS_LOG2_TABLE_INDEX_SHIFT];
}

/* consistent shuffle */
void hashids_shuffle(char *str, size_t str_length, char *salt,
    size_t salt_length)
{
    ssize_t i;
    size_t j;
    size_t v;
    size_t p;
    char temp;

    /* meh, meh */
    if (!salt_length) {
        return;
    }

    /* the original implementation unrolls this loop, the result is the same */
    i = (ssize_t)(str_length - 1);
    v = 0;
    p = 0;

    while (i > 0) {
        if (v == salt_length) {
            v = 0;
        }

        p += salt[v];
        j = (salt[v] + v + p) % (size_t)i;
        temp = str[i];
        str[i] = str[j];
        str[j] = temp;

        --i;
        ++v;
    }
}

/* "destructor" */
void hashids_free(hashids_t *hashids)
{
    if (hashids) {
        if (hashids->alphabet) {
            _hashids_free(hashids->alphabet);
        }
        if (hashids->alphabet_copy_1) {
            _hashids_free(hashids->alphabet_copy_1);
        }
        if (hashids->alphabet_copy_2) {
            _hashids_free(hashids->alphabet_copy_2);
        }
        if (hashids->salt) {
            _hashids_free(hashids->salt);
        }
        if (hashids->separators) {
            _hashids_free(hashids->separators);
        }
        if (hashids->guards) {
            _hashids_free(hashids->guards);
        }

        _hashids_free(hashids);
    }
}

/* common init */
hashids_t *hashids_init3(const char *salt, size_t min_hash_length,
    const char *alphabet)
{
    hashids_t *result;
    size_t i;
    size_t j;
    size_t len;
    size_t alphabet_max;
    size_t separators_max;
    char ch;
    char *p;

    hashids_errno = HASHIDS_ERROR_OK;

    /* allocate the structure */
    result = (hashids_t *)_hashids_alloc(sizeof(hashids_t));
    if (HASHIDS_UNLIKELY(!result)) {
        hashids_errno = HASHIDS_ERROR_ALLOC;
        return NULL;
    }

    /* allocate enough space for the alphabet */
    len = strlen(alphabet) + 1;
    alphabet_max = len;
    result->alphabet = (char *)_hashids_alloc(len);

    /* extract only the unique characters */
    result->alphabet[0] = '\0';
    for (i = 0, j = 0; i < len; ++i) {
        ch = alphabet[i];
        if (!strchr(result->alphabet, ch)) {
            result->alphabet[j++] = ch;
        }
    }
    result->alphabet[j] = '\0';

    /* store alphabet length */
    result->alphabet_length = j;

    /* check length and whitespace */
    if (result->alphabet_length < HASHIDS_MIN_ALPHABET_LENGTH) {
        hashids_free(result);
        hashids_errno = HASHIDS_ERROR_ALPHABET_LENGTH;
        return NULL;
    }
    if (strchr(result->alphabet, 0x20) || strchr(result->alphabet, 0x09)) {
        hashids_free(result);
        hashids_errno = HASHIDS_ERROR_ALPHABET_SPACE;
        return NULL;
    }

    /* copy salt: a NULL salt is equivalent to the empty salt */
    result->salt_length = (salt != NULL) ? strlen(salt) : 0;
    result->salt = (char *)_hashids_alloc(result->salt_length + 1);
    if (HASHIDS_UNLIKELY(!result->salt)) {
        hashids_free(result);
        hashids_errno = HASHIDS_ERROR_ALLOC;
        return NULL;
    }
    if (result->salt_length > 0) {
        securec_check_c(memcpy_s(result->salt, result->salt_length + 1, salt,
            result->salt_length), "", "");
    }
    result->salt[result->salt_length] = '\0';

    /* allocate enough space for separators */
    len = strlen(HASHIDS_DEFAULT_SEPARATORS);
    j = (size_t)
        (ceil((float)result->alphabet_length / HASHIDS_SEPARATOR_DIVISOR) + 1);
    if (j < len + 1) {
        j = len + 1;
    }

    separators_max = j;
    result->separators = (char *)_hashids_alloc(j);
    if (HASHIDS_UNLIKELY(!result->separators)) {
        hashids_free(result);
        hashids_errno = HASHIDS_ERROR_ALLOC;
        return NULL;
    }

    /* take default separators out of the alphabet */
    for (i = 0, j = 0; i < strlen(HASHIDS_DEFAULT_SEPARATORS); ++i) {
        ch = HASHIDS_DEFAULT_SEPARATORS[i];

        /* check if separator is actually in the used alphabet */
        if ((p = strchr(result->alphabet, ch))) {
            result->separators[j++] = ch;

            /* remove that separator */
            size_t tail = strlen(result->alphabet) -
                (size_t)(p - result->alphabet) + 1;
            securec_check_c(memmove_s(p, tail, p + 1, tail - 1), "", "");
        }
    }

    /* store separators length */
    result->separators_count = j;

    /* subtract separators count from alphabet length */
    result->alphabet_length -= result->separators_count;

    /* shuffle the separators */
    if (result->separators_count) {
        hashids_shuffle(result->separators, result->separators_count,
            result->salt, result->salt_length);
    }

    /* check if we have any/enough separators */
    if (!result->separators_count ||
        (((float)result->alphabet_length / (float)result->separators_count) >
            HASHIDS_SEPARATOR_DIVISOR)) {
        size_t separators_count = (size_t)ceil(
            (float)result->alphabet_length / HASHIDS_SEPARATOR_DIVISOR);
        if (separators_count == 1) {
            separators_count = HASHIDS_MIN_SEPARATORS_COUNT;
        }

        if (separators_count > result->separators_count) {
            /* we need more separators - get some from alphabet */
            size_t diff = separators_count - result->separators_count;
            securec_check_c(strncat_s(result->separators, separators_max,
                result->alphabet, diff), "", "");
            securec_check_c(memmove_s(result->alphabet, alphabet_max,
                result->alphabet + diff,
                result->alphabet_length - diff + 1), "", "");

            result->separators_count += diff;
            result->alphabet_length -= diff;
        } else {
            /* we have more than enough - truncate */
            result->separators[separators_count] = '\0';
            result->separators_count = separators_count;
        }
    }

    /* shuffle alphabet */
    hashids_shuffle(result->alphabet, result->alphabet_length,
        result->salt, result->salt_length);

    /* allocate guards */
    result->guards_count = hashids_div_ceil_size_t(result->alphabet_length,
        HASHIDS_GUARD_DIVISOR);
    result->guards = (char *)_hashids_alloc(result->guards_count + 1);
    if (HASHIDS_UNLIKELY(!result->guards)) {
        hashids_free(result);
        hashids_errno = HASHIDS_ERROR_ALLOC;
        return NULL;
    }

    if (HASHIDS_UNLIKELY(result->alphabet_length < 3)) {
        /* take some from separators */
        securec_check_c(memcpy_s(result->guards, result->guards_count + 1,
            result->separators, result->guards_count), "", "");
        securec_check_c(memmove_s(result->separators, separators_max,
            result->separators + result->guards_count,
            result->separators_count - result->guards_count + 1), "", "");

        result->separators_count -= result->guards_count;
    } else {
        /* take them from alphabet */
        securec_check_c(memcpy_s(result->guards, result->guards_count + 1,
            result->alphabet, result->guards_count), "", "");
        securec_check_c(memmove_s(result->alphabet, alphabet_max,
            result->alphabet + result->guards_count,
            result->alphabet_length - result->guards_count + 1), "", "");

        result->alphabet_length -= result->guards_count;
    }

    /* allocate enough space for the alphabet copies */
    result->alphabet_copy_1 = (char *)_hashids_alloc(result->alphabet_length +
        1);
    result->alphabet_copy_2 = (char *)_hashids_alloc(result->alphabet_length +
        1);
    if (HASHIDS_UNLIKELY(!result->alphabet || !result->alphabet_copy_1 ||
        !result->alphabet_copy_2)) {
        hashids_free(result);
        hashids_errno = HASHIDS_ERROR_ALLOC;
        return NULL;
    }

    /* set min hash length */
    result->min_hash_length = min_hash_length;

    /* return result happily */
    return result;
}

/* init with salt and minimum hash length */
hashids_t *hashids_init2(const char *salt, size_t min_hash_length)
{
    return hashids_init3(salt, min_hash_length, HASHIDS_DEFAULT_ALPHABET);
}

/* init with hash only */
hashids_t *hashids_init(const char *salt)
{
    return hashids_init2(salt, HASHIDS_DEFAULT_MIN_HASH_LENGTH);
}

/* estimate buffer size (generic) */
size_t hashids_estimate_encoded_size(hashids_t *hashids, size_t numbers_count,
    unsigned long long *numbers)
{
    size_t i;
    size_t result_len;

    for (i = 0, result_len = 1; i < numbers_count; ++i) {
        if (numbers[i] == 0) {
            result_len += HASHIDS_ENCODED_ZERO_LENGTH;
        } else if (numbers[i] == 0xFFFFFFFFFFFFFFFFuLL) {
            result_len += hashids_div_ceil_unsigned_short(
                hashids_log2_64(numbers[i]),
                hashids_log2_64(hashids->alphabet_length)) - 1;
        } else {
            result_len += hashids_div_ceil_unsigned_short(
                hashids_log2_64(numbers[i] + 1),
                hashids_log2_64(hashids->alphabet_length));
        }
    }

    if (numbers_count > 1) {
        result_len += numbers_count - 1;
    }

    if (result_len < hashids->min_hash_length) {
        result_len = hashids->min_hash_length;
    }

    /* fast log2 & ceil sometimes undershoot by 1 */
    return result_len + HASHIDS_ENCODED_ZERO_LENGTH;
}

/*
 * Pad the encoded hash up to the configured minimum length by adding half of
 * the shuffled alphabet on both ends.
 */
static bool hashids_pad_to_min_length(hashids_t *hashids, char *buffer,
    size_t buffer_max, size_t *result_len)
{
    size_t half_length_ceil = hashids_div_ceil_size_t(hashids->alphabet_length,
        HASHIDS_HALF);
    size_t half_length_floor = (size_t)floor(
        (float)hashids->alphabet_length / HASHIDS_HALF);

    while (*result_len < hashids->min_hash_length) {
        size_t left;
        size_t right;
        errno_t rc;

        /* shuffle the alphabet */
        rc = memcpy_s(hashids->alphabet_copy_2,
            hashids->alphabet_length + 1, hashids->alphabet_copy_1,
            hashids->alphabet_length);
        if (rc != EOK) {
            return false;
        }
        hashids->alphabet_copy_2[hashids->alphabet_length] = '\0';
        hashids_shuffle(hashids->alphabet_copy_1, hashids->alphabet_length,
            hashids->alphabet_copy_2, hashids->alphabet_length);

        /* left pad from the end of the alphabet */
        left = hashids_div_ceil_size_t(hashids->min_hash_length - *result_len,
            HASHIDS_HALF);
        /* right pad from the beginning */
        right = (size_t)floor(
            (float)(hashids->min_hash_length - *result_len) / HASHIDS_HALF);

        /* check bounds */
        if (left > half_length_ceil) {
            left = half_length_ceil;
        }
        if (right > half_length_floor) {
            right = half_length_floor;
        }

        /* handle excessively excessive excess */
        if ((left + right) % HASHIDS_HALF == 0 &&
            hashids->alphabet_length % HASHIDS_HALF == 1) {
            ++left;
            --right;
        }

        /* move the current result to "center" */
        rc = memmove_s(buffer + left, buffer_max - left, buffer, *result_len);
        if (rc != EOK) {
            return false;
        }
        /* pad left */
        rc = memmove_s(buffer, buffer_max,
            hashids->alphabet_copy_1 + hashids->alphabet_length - left, left);
        if (rc != EOK) {
            return false;
        }
        /* pad right */
        rc = memmove_s(buffer + left + *result_len,
            buffer_max - left - *result_len,
            hashids->alphabet_copy_1, right);
        if (rc != EOK) {
            return false;
        }

        /* increment result_len */
        *result_len += left + right;
    }

    return true;
}

/* encode many (generic) */
size_t hashids_encode(hashids_t *hashids, char *buffer, size_t numbers_count,
    unsigned long long *numbers)
{
    size_t i;
    size_t j;
    size_t result_len;
    size_t guard_index;
    size_t buffer_max;
    size_t salt_copy;
    unsigned long long number;
    unsigned long long number_copy;
    unsigned long long numbers_hash;
    int p_max;
    char lottery;
    char ch;
    char temp_ch;
    char *p;
    char *buffer_end;
    char *buffer_temp;

    /* bail out if no numbers */
    if (HASHIDS_UNLIKELY(!numbers_count)) {
        buffer[0] = '\0';

        return 0;
    }

    /* return an estimation if no buffer */
    if (HASHIDS_UNLIKELY(!buffer)) {
        return hashids_estimate_encoded_size(hashids, numbers_count, numbers);
    }

    buffer_max = hashids_estimate_encoded_size(hashids, numbers_count, numbers);

    /* copy the alphabet into internal buffer 1 */
    securec_check_c(memcpy_s(hashids->alphabet_copy_1,
        hashids->alphabet_length + 1, hashids->alphabet,
        hashids->alphabet_length), "", "");
    hashids->alphabet_copy_1[hashids->alphabet_length] = '\0';

    /* walk arguments once and generate a hash */
    for (i = 0, numbers_hash = 0; i < numbers_count; ++i) {
        number = numbers[i];
        numbers_hash += number % (i + HASHIDS_HASH_MOD_BASE);
    }

    /* lottery character */
    lottery = hashids->alphabet[numbers_hash % hashids->alphabet_length];

    /* start output buffer with it (or don't) */
    buffer[0] = lottery;
    buffer_end = buffer + 1;

    /* alphabet-like buffer used for salt at each iteration */
    hashids->alphabet_copy_2[0] = lottery;
    hashids->alphabet_copy_2[1] = '\0';
    salt_copy = (hashids->salt_length < hashids->alphabet_length)
        ? hashids->salt_length : hashids->alphabet_length - 1;
    securec_check_c(memcpy_s(hashids->alphabet_copy_2 + 1,
        hashids->alphabet_length, hashids->salt, salt_copy), "", "");
    hashids->alphabet_copy_2[1 + salt_copy] = '\0';

    p = NULL;
    p_max = (hashids->alphabet_length > hashids->salt_length + 1)
        ? (int)(hashids->alphabet_length - 1 - hashids->salt_length) : 0;
    if (p_max > 0) {
        p = hashids->alphabet_copy_2 + hashids->salt_length + 1;
        securec_check_c(memcpy_s(p,
            hashids->alphabet_length - hashids->salt_length,
            hashids->alphabet, (size_t)p_max), "", "");
        p[p_max] = '\0';
    } else {
        hashids->alphabet_copy_2[hashids->alphabet_length] = '\0';
    }

    for (i = 0; i < numbers_count; ++i) {
        /* take number */
        number = number_copy = numbers[i];

        /* create a salt for this iteration */
        if (p_max > 0) {
            securec_check_c(memcpy_s(p,
                hashids->alphabet_length - hashids->salt_length,
                hashids->alphabet_copy_1, (size_t)p_max), "", "");
        }

        /* shuffle the alphabet */
        hashids_shuffle(hashids->alphabet_copy_1, hashids->alphabet_length,
            hashids->alphabet_copy_2, hashids->alphabet_length);

        /* hash the number */
        buffer_temp = buffer_end;
        do {
            ch = hashids->alphabet_copy_1[number % hashids->alphabet_length];
            *buffer_end++ = ch;
            number /= hashids->alphabet_length;
        } while (number);

        /* reverse the hash we got */
        for (j = 0; j < (size_t)((buffer_end - buffer_temp) / HASHIDS_HALF);
            ++j) {
            temp_ch = *(buffer_temp + j);
            *(buffer_temp + j) = *(buffer_end - 1 - j);
            *(buffer_end - 1 - j) = temp_ch;
        }

        if (i + 1 < numbers_count) {
            number_copy %= ch + i;
            *buffer_end = hashids->separators[number_copy %
                hashids->separators_count];
            ++buffer_end;
        }
    }

    /* intermediate string length */
    result_len = (size_t)(buffer_end - buffer);

    if (result_len < hashids->min_hash_length) {
        /* add a guard before the encoded numbers */
        guard_index = (numbers_hash + buffer[0]) % hashids->guards_count;
        securec_check_c(memmove_s(buffer + 1, buffer_max - 1, buffer,
            result_len), "", "");
        buffer[0] = hashids->guards[guard_index];
        ++result_len;

        if (result_len < hashids->min_hash_length) {
            /* add a guard after the encoded numbers */
            guard_index = (numbers_hash +
                buffer[HASHIDS_TRAILING_GUARD_POSITION]) %
                hashids->guards_count;
            buffer[result_len] = hashids->guards[guard_index];
            ++result_len;

            /* pad with half alphabet before and after */
            if (!hashids_pad_to_min_length(hashids, buffer, buffer_max,
                &result_len)) {
                return 0;
            }
        }
    }

    buffer[result_len] = '\0';
    return result_len;
}

/* encode one */
size_t hashids_encode_one(hashids_t *hashids, char *buffer,
    unsigned long long number)
{
    return hashids_encode(hashids, buffer, 1, &number);
}

/* numbers count */
size_t hashids_numbers_count(hashids_t *hashids, const char *str)
{
    size_t numbers_count;
    char ch;
    const char *p;

    /* skip characters until we find a guard */
    if (hashids->min_hash_length) {
        p = str;
        while ((ch = *p)) {
            if (strchr(hashids->guards, ch)) {
                str = p + 1;
                break;
            }

            p++;
        }
    }

    /* parse */
    numbers_count = 0;
    while ((ch = *str)) {
        if (strchr(hashids->guards, ch)) {
            break;
        }
        if (strchr(hashids->separators, ch)) {
            numbers_count++;
            str++;
            continue;
        }
        if (!strchr(hashids->alphabet, ch)) {
            hashids_errno = HASHIDS_ERROR_INVALID_HASH;
            return 0;
        }

        str++;
    }

    /* account for the last number */
    return numbers_count + 1;
}

/* decode */
size_t hashids_decode(hashids_t *hashids, const char *str,
    unsigned long long *numbers, size_t numbers_max)
{
    size_t numbers_count;
    size_t salt_copy;
    unsigned long long number;
    char lottery;
    char ch;
    char *p;
    char *c;
    int p_max;

    if (!numbers || !numbers_max) {
        return hashids_numbers_count(hashids, str);
    }

    /* skip characters until we find a guard */
    if (hashids->min_hash_length) {
        p = (char *)str;
        while ((ch = *p)) {
            if (strchr(hashids->guards, ch)) {
                str = p + 1;
                break;
            }

            p++;
        }
    }

    /* get the lottery character */
    lottery = *str++;

    /* copy the alphabet into internal buffer 1 */
    securec_check_c(memcpy_s(hashids->alphabet_copy_1,
        hashids->alphabet_length + 1, hashids->alphabet,
        hashids->alphabet_length), "", "");
    hashids->alphabet_copy_1[hashids->alphabet_length] = '\0';

    /* alphabet-like buffer used for salt at each iteration */
    hashids->alphabet_copy_2[0] = lottery;
    hashids->alphabet_copy_2[1] = '\0';
    salt_copy = (hashids->salt_length < hashids->alphabet_length)
        ? hashids->salt_length : hashids->alphabet_length - 1;
    securec_check_c(memcpy_s(hashids->alphabet_copy_2 + 1,
        hashids->alphabet_length, hashids->salt, salt_copy), "", "");
    hashids->alphabet_copy_2[1 + salt_copy] = '\0';

    p = NULL;
    p_max = (hashids->alphabet_length > hashids->salt_length + 1)
        ? (int)(hashids->alphabet_length - 1 - hashids->salt_length) : 0;
    if (p_max > 0) {
        p = hashids->alphabet_copy_2 + hashids->salt_length + 1;
        securec_check_c(memcpy_s(p,
            hashids->alphabet_length - hashids->salt_length,
            hashids->alphabet, (size_t)p_max), "", "");
        p[p_max] = '\0';
    } else {
        hashids->alphabet_copy_2[hashids->alphabet_length] = '\0';
    }

    /* first shuffle */
    hashids_shuffle(hashids->alphabet_copy_1, hashids->alphabet_length,
        hashids->alphabet_copy_2, hashids->alphabet_length);

    /* parse */
    numbers_count = 0;
    number = 0;
    while ((ch = *str)) {
        if (strchr(hashids->guards, ch)) {
            break;
        }
        if (strchr(hashids->separators, ch)) {
            /* store the number */
            *numbers++ = number;

            /* check limit */
            if (++numbers_count >= numbers_max) {
                return numbers_count;
            }

            number = 0;

            /* resalt the alphabet */
            if (p_max > 0) {
                securec_check_c(memcpy_s(p,
                    hashids->alphabet_length - hashids->salt_length,
                    hashids->alphabet_copy_1, (size_t)p_max), "", "");
            }
            hashids_shuffle(hashids->alphabet_copy_1, hashids->alphabet_length,
                hashids->alphabet_copy_2, hashids->alphabet_length);

            str++;
            continue;
        }
        if (!(c = strchr(hashids->alphabet_copy_1, ch))) {
            hashids_errno = HASHIDS_ERROR_INVALID_HASH;
            return 0;
        }

        number *= hashids->alphabet_length;
        number += c - hashids->alphabet_copy_1;

        str++;
    }

    /* store last number */
    *numbers = number;

    return numbers_count + 1;
}

/* unsafe decode */
size_t hashids_decode_unsafe(hashids_t *hashids, const char *str,
    unsigned long long *numbers)
{
    return hashids_decode(hashids, str, numbers, (size_t)-1);
}

/* safe decode */
size_t hashids_decode_safe(hashids_t *hashids, const char *str,
    unsigned long long *numbers, size_t numbers_max)
{
    size_t numbers_count;
    size_t len;
    char *p;

    numbers_count = hashids_decode(hashids, str, numbers, numbers_max);
    if (HASHIDS_UNLIKELY(!numbers_count)) {
        hashids_errno = HASHIDS_ERROR_INVALID_HASH;
        return 0;
    }

    len = hashids_estimate_encoded_size(hashids, numbers_count, numbers);

    p = (char *)_hashids_alloc(len);
    if (HASHIDS_UNLIKELY(!p)) {
        hashids_errno = HASHIDS_ERROR_ALLOC;
        return 0;
    }

    len = hashids_encode(hashids, p, numbers_count, numbers);
    if (HASHIDS_UNLIKELY(!len)) {
        _hashids_free(p);
        return 0;
    }

    if (strcmp(str, p) != 0) {
        _hashids_free(p);
        hashids_errno = HASHIDS_ERROR_INVALID_HASH;
        return 0;
    }

    _hashids_free(p);
    return numbers_count;
}

/* encode hex */
size_t hashids_encode_hex(hashids_t *hashids, char *buffer,
    const char *hex_str)
{
    size_t len;
    char *temp;
    char *p;
    size_t result;
    unsigned long long number;
    errno_t rc;

    len = strlen(hex_str);
    temp = (char *)_hashids_alloc(len + HASHIDS_HEX_EXTRA_LENGTH);
    if (!temp) {
        hashids_errno = HASHIDS_ERROR_ALLOC;
        return 0;
    }

    temp[0] = '1';
    rc = memcpy_s(temp + 1, len + 1, hex_str, len);
    if (rc != EOK) {
        _hashids_free(temp);
        return 0;
    }
    temp[len + 1] = '\0';

    number = strtoull(temp, &p, HASHIDS_HEX_BASE);

    if (p == temp) {
        _hashids_free(temp);
        hashids_errno = HASHIDS_ERROR_INVALID_NUMBER;
        return 0;
    }

    result = hashids_encode(hashids, buffer, 1, &number);
    _hashids_free(temp);

    return result;
}

/* decode hex */
size_t hashids_decode_hex(hashids_t *hashids, char *str, char *output)
{
    size_t result;
    size_t i;
    unsigned long long number;
    char ch;
    char *temp;

    result = hashids_numbers_count(hashids, str);
    if (result != (size_t)1) {
        return 0;
    }

    result = hashids_decode_unsafe(hashids, str, &number);
    if (result != (size_t)1) {
        return 0;
    }

    temp = output;

    do {
        ch = number % HASHIDS_HEX_BASE;
        if (ch > HASHIDS_HEX_LAST_DECIMAL_VALUE) {
            ch += 'A' - HASHIDS_HEX_FIRST_LETTER_VALUE;
        } else {
            ch += '0';
        }

        *temp++ = (char)ch;

        number /= HASHIDS_HEX_BASE;
    } while (number);

    temp--;
    *temp = 0;

    for (i = 0; i < (size_t)((temp - output) / HASHIDS_HALF); ++i) {
        ch = *(output + i);
        *(output + i) = *(temp - 1 - i);
        *(temp - 1 - i) = ch;
    }

    return 1;
}
