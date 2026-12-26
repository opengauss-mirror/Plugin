/*
 * Copyright 2021 Supabase
 * Licensed under the Apache License, Version 2.0 (see ../LICENSE).
 *
 * Modified for openGauss to export SQL functions with C linkage and
 * release libcurl buffers after converting URLs to text.
 */

#include "pg_prelude.h"
#include "curl_prelude.h"
#include "util.h"

extern "C" Datum _urlencode_string(PG_FUNCTION_ARGS);
PG_FUNCTION_INFO_V1(_urlencode_string);
extern "C" Datum _encode_url_with_params_array(PG_FUNCTION_ARGS);
PG_FUNCTION_INFO_V1(_encode_url_with_params_array);

Datum _urlencode_string(PG_FUNCTION_ARGS) {
    if(PG_GETARG_POINTER(0) == NULL)
      PG_RETURN_NULL();

    char *str = text_to_cstring(PG_GETARG_TEXT_P(0));
    char *urlencoded_str = NULL;

    urlencoded_str = curl_escape(str, strlen(str));

    pfree(str);

    text *result = cstring_to_text(urlencoded_str);
    curl_free(urlencoded_str);
    PG_RETURN_TEXT_P(result);
}

Datum _encode_url_with_params_array(PG_FUNCTION_ARGS) {
    if(PG_GETARG_POINTER(0) == NULL || PG_GETARG_POINTER(1) == NULL)
      PG_RETURN_NULL();

    char *url = text_to_cstring(PG_GETARG_TEXT_P(0));
    ArrayType *params = PG_GETARG_ARRAYTYPE_P(1);

    char *full_url = NULL;

    ArrayIterator iterator;
    Datum value;
    bool isnull;
    char *param;

    CURLU *h = curl_url();
    CURLUcode rc = curl_url_set(h, CURLUPART_URL, url, 0);
    if (rc != CURLUE_OK) {
        curl_url_cleanup(h);
        ereport(ERROR, (errcode(ERRCODE_INVALID_PARAMETER_VALUE), errmsg("Invalid URL (libcurl URL error %d)", (int) rc)));
    }

    iterator = array_create_iterator(params, 0, NULL);
    while (array_iterate(iterator, &value, &isnull)) {
        if (isnull)
            continue;

        param = TextDatumGetCString(value);
        rc = curl_url_set(h, CURLUPART_QUERY, param, CURLU_APPENDQUERY);
        if (rc != CURLUE_OK) {
            elog(ERROR, "curl_url returned: %d", rc);
        }
        pfree(param);
    }
    array_free_iterator(iterator);

    rc = curl_url_get(h, CURLUPART_URL, &full_url, 0);
    if (rc != CURLUE_OK) {
        elog(ERROR, "curl_url returned: %d", rc);
    }

    pfree(url);
    curl_url_cleanup(h);

    text *result = cstring_to_text(full_url);
    curl_free(full_url);
    PG_RETURN_TEXT_P(result);
}

