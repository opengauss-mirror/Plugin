/*-------------------------------------------------------------------------
 *
 * bloomfilter.h
 *	  Space-efficient set membership testing, used by heapallindexed checks.
 *
 * openGauss does not ship lib/bloomfilter, so amcheck carries its own copy.
 *
 * Portions Copyright (c) 2018-2024, PostgreSQL Global Development Group
 * Portions Copyright (c) 2026, openGauss Contributors
 *
 * IDENTIFICATION
 *	  contrib/amcheck/bloomfilter.h
 *
 *-------------------------------------------------------------------------
 */
#ifndef AMCHECK_BLOOMFILTER_H
#define AMCHECK_BLOOMFILTER_H

typedef struct amcheck_bloom_filter amcheck_bloom_filter;

extern amcheck_bloom_filter *amcheck_bloom_create(int64 total_elems, int bloom_work_mem, uint64 seed);
extern void amcheck_bloom_free(amcheck_bloom_filter *filter);
extern void amcheck_bloom_add_element(amcheck_bloom_filter *filter, unsigned char *elem, size_t len);
extern bool amcheck_bloom_lacks_element(amcheck_bloom_filter *filter, unsigned char *elem, size_t len);
extern double amcheck_bloom_prop_bits_set(amcheck_bloom_filter *filter);

#endif /* AMCHECK_BLOOMFILTER_H */
