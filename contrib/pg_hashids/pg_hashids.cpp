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
 * pg_hashids.cpp
 *
 * Short unique id generator for openGauss, using the Hashids algorithm.
 *
 * Derived from pg_hashids 1.3.0 (https://github.com/iCyberon/pg_hashids).
 * Portions Copyright (c) 2013 Magnus Persson (MIT License).
 *
 * openGauss port changes:
 *   - built as C++ as required by the openGauss extension build system,
 *     every SQL-callable function is exported with C linkage;
 *   - openGauss ArrayType layout is handled exclusively through ARR_* macros;
 *   - input validation for arrays and minimum hash length;
 *   - decoding works on uint64 buffers instead of type-punned int64 buffers;
 *   - decode return values are checked before building the result array.
 */
#include "postgres.h"

#include "fmgr.h"
#include "funcapi.h"

#include "catalog/pg_type.h"
#include "utils/array.h"
#include "utils/builtins.h"

#include "hashids.h"

PG_MODULE_MAGIC;

PG_FUNCTION_INFO_V1(id_encode);
PG_FUNCTION_INFO_V1(id_encode_array);
PG_FUNCTION_INFO_V1(id_decode);
PG_FUNCTION_INFO_V1(id_decode_once);

extern "C" PGDLLEXPORT Datum id_encode(PG_FUNCTION_ARGS);
extern "C" PGDLLEXPORT Datum id_encode_array(PG_FUNCTION_ARGS);
extern "C" PGDLLEXPORT Datum id_decode(PG_FUNCTION_ARGS);
extern "C" PGDLLEXPORT Datum id_decode_once(PG_FUNCTION_ARGS);

/* SQL argument layout: (value [, salt [, min_length [, alphabet]]]) */
#define PG_HASHIDS_ARG_SALT 1
#define PG_HASHIDS_ARG_MIN_LENGTH 2
#define PG_HASHIDS_ARG_ALPHABET 3
#define PG_HASHIDS_NARGS_SALT 2
#define PG_HASHIDS_NARGS_MIN_LENGTH 3
#define PG_HASHIDS_NARGS_ALPHABET 4

static void hashids_error(void)
{
    switch (hashids_errno) {
        case HASHIDS_ERROR_ALLOC:
            ereport(ERROR,
                (errcode(ERRCODE_OUT_OF_MEMORY), errmsg("allocation failed")));
            break;
        case HASHIDS_ERROR_ALPHABET_LENGTH:
            ereport(ERROR,
                (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                    errmsg("alphabet is too short")));
            break;
        case HASHIDS_ERROR_ALPHABET_SPACE:
            ereport(ERROR,
                (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                    errmsg("alphabet contains whitespace characters")));
            break;
        case HASHIDS_ERROR_INVALID_HASH:
            ereport(ERROR,
                (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                    errmsg("invalid hash")));
            break;
        default:
            ereport(ERROR,
                (errcode(ERRCODE_INTERNAL_ERROR), errmsg("unknown error")));
            break;
    }
}

/*
 * Build a hashids object from the optional trailing SQL arguments:
 *   (value [, salt [, min_length [, alphabet]]])
 *
 * Argument 0 is the value (number, array or hash) and is not inspected here.
 */
static hashids_t *hashids_create(FunctionCallInfo fcinfo)
{
    int nargs = PG_NARGS();
    hashids_t *hashids = NULL;

    if (nargs == 1) {
        hashids = hashids_init(HASHIDS_DEFAULT_SALT);
    } else if (nargs == PG_HASHIDS_NARGS_SALT) {
        hashids = hashids_init2(
            text_to_cstring(PG_GETARG_TEXT_PP(PG_HASHIDS_ARG_SALT)), 0);
    } else if (nargs == PG_HASHIDS_NARGS_MIN_LENGTH) {
        int32 min_length = PG_GETARG_INT32(PG_HASHIDS_ARG_MIN_LENGTH);
        if (min_length < 0) {
            ereport(ERROR,
                (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                    errmsg("minimum hash length must not be negative")));
        }
        hashids = hashids_init2(
            text_to_cstring(PG_GETARG_TEXT_PP(PG_HASHIDS_ARG_SALT)),
            (size_t) min_length);
    } else if (nargs == PG_HASHIDS_NARGS_ALPHABET) {
        int32 min_length = PG_GETARG_INT32(PG_HASHIDS_ARG_MIN_LENGTH);
        if (min_length < 0) {
            ereport(ERROR,
                (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                    errmsg("minimum hash length must not be negative")));
        }
        hashids = hashids_init3(
            text_to_cstring(PG_GETARG_TEXT_PP(PG_HASHIDS_ARG_SALT)),
            (size_t) min_length,
            text_to_cstring(PG_GETARG_TEXT_PP(PG_HASHIDS_ARG_ALPHABET)));
    } else {
        ereport(ERROR,
            (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                errmsg("invalid number of arguments")));
    }

    if (!hashids) {
        hashids_error();
    }

    return hashids;
}

/*
 * Build a one-dimensional bigint[] result.
 * Based on contrib/intarray new_intArrayType(), adapted to the openGauss
 * ArrayType layout by using the ARR_* access macros only.
 */
static ArrayType *new_intArrayType(int num)
{
    int nbytes = (int) (ARR_OVERHEAD_NONULLS(1) + sizeof(int64) * (size_t) num);
    ArrayType *r = (ArrayType *) palloc0((Size) nbytes);

    SET_VARSIZE(r, nbytes);
    ARR_NDIM(r) = 1;
    r->dataoffset = 0;  /* marker for no null bitmap */
    ARR_ELEMTYPE(r) = INT8OID;
    ARR_DIMS(r)[0] = num;
    ARR_LBOUND(r)[0] = 1;

    return r;
}

Datum id_encode(PG_FUNCTION_ARGS)
{
    int64 number = PG_GETARG_INT64(0);
    unsigned long long value = (unsigned long long) number;
    hashids_t *hashids = hashids_create(fcinfo);
    size_t estimate;
    size_t bytes_encoded;
    char *hash;
    text *hash_string;

    estimate = hashids_estimate_encoded_size(hashids, 1, &value);
    hash = (char *) palloc0(estimate);
    bytes_encoded = hashids_encode_one(hashids, hash, value);
    hash_string = cstring_to_text_with_len(hash, bytes_encoded);

    hashids_free(hashids);
    pfree(hash);

    PG_RETURN_TEXT_P(hash_string);
}

Datum id_encode_array(PG_FUNCTION_ARGS)
{
    ArrayType *numbers = PG_GETARG_ARRAYTYPE_P(0);
    int ndim = ARR_NDIM(numbers);
    int count;
    int i;
    unsigned long long *values = NULL;
    const int64 *data;
    hashids_t *hashids;
    size_t estimate;
    size_t bytes_encoded;
    char *hash;
    text *hash_string;

    if (ARR_ELEMTYPE(numbers) != INT8OID) {
        ereport(ERROR,
            (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                errmsg("only bigint arrays are supported")));
    }
    if (ndim > 1) {
        ereport(ERROR,
            (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                errmsg("only one-dimensional arrays are supported")));
    }

    count = (ndim == 0) ? 0 : ARR_DIMS(numbers)[0];
    if (count < 0 || (Size) count > MaxArraySize) {
        ereport(ERROR,
            (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                errmsg("invalid array size")));
    }
    if (count > 0 && array_contains_nulls(numbers)) {
        ereport(ERROR,
            (errcode(ERRCODE_NULL_VALUE_NOT_ALLOWED),
                errmsg("null value not allowed for array element")));
    }

    hashids = hashids_create(fcinfo);

    if (count > 0) {
        values = (unsigned long long *) palloc(
            sizeof(unsigned long long) * (Size) count);
        data = (const int64 *) ARR_DATA_PTR(numbers);
        for (i = 0; i < count; ++i) {
            values[i] = (unsigned long long) data[i];
        }
    }

    estimate = hashids_estimate_encoded_size(hashids, (size_t) count, values);
    hash = (char *) palloc0(estimate);
    bytes_encoded = hashids_encode(hashids, hash, (size_t) count, values);
    hash_string = cstring_to_text_with_len(hash, bytes_encoded);

    hashids_free(hashids);
    if (values != NULL) {
        pfree(values);
    }
    pfree(hash);

    PG_RETURN_TEXT_P(hash_string);
}

Datum id_decode(PG_FUNCTION_ARGS)
{
    char *hash = text_to_cstring(PG_GETARG_TEXT_PP(0));
    hashids_t *hashids;
    size_t numbers_count;
    size_t decoded_count;
    size_t i;
    unsigned long long *numbers;
    ArrayType *result_array;
    int64 *result_values;

    hashids = hashids_create(fcinfo);

    numbers_count = hashids_numbers_count(hashids, hash);
    if (numbers_count == 0) {
        hashids_error();
    }
    if (numbers_count > (size_t) MaxArraySize) {
        ereport(ERROR,
            (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                errmsg("invalid hash")));
    }

    numbers = (unsigned long long *) palloc0(
        sizeof(unsigned long long) * numbers_count);
    decoded_count = hashids_decode(hashids, hash, numbers, numbers_count);
    if (decoded_count == 0) {
        hashids_error();
    }

    result_array = new_intArrayType((int) decoded_count);
    result_values = (int64 *) ARR_DATA_PTR(result_array);
    for (i = 0; i < decoded_count; ++i) {
        result_values[i] = (int64) numbers[i];
    }

    hashids_free(hashids);
    pfree(numbers);
    pfree(hash);

    PG_RETURN_ARRAYTYPE_P(result_array);
}

Datum id_decode_once(PG_FUNCTION_ARGS)
{
    char *hash = text_to_cstring(PG_GETARG_TEXT_PP(0));
    hashids_t *hashids;
    size_t numbers_count;
    size_t decoded_count;
    unsigned long long number = 0;

    hashids = hashids_create(fcinfo);

    numbers_count = hashids_numbers_count(hashids, hash);
    if (numbers_count == 0) {
        hashids_error();
    }

    decoded_count = hashids_decode(hashids, hash, &number, 1);
    if (decoded_count == 0) {
        hashids_error();
    }

    hashids_free(hashids);
    pfree(hash);

    PG_RETURN_INT64((int64) number);
}
