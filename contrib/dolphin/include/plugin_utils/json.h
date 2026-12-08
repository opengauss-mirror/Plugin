/*
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * Plugin is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

/*-------------------------------------------------------------------------
 *
 * The preceding Mulan PSL v2 notice applies to the Huawei portions of this file.
 *
 * json.h
 *	  Declarations for JSON data type support.
 *
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * openGauss-server is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 * Portions Copyright (c) 1996-2014, PostgreSQL Global Development Group
 * Portions Copyright (c) 1994, Regents of the University of California
 *
 * dolphin/include/plugin_utils/json.h
 *
 *-------------------------------------------------------------------------
 */

#ifndef PLUGIN_JSON_H
#define PLUGIN_JSON_H

#include "fmgr.h"
#include "lib/stringinfo.h"

#define VALTYPE_IS_JSON(v) \
    ((v) == UNKNOWNOID || (v) == JSONOID || (v) == JSONBOID || (v) == CSTRINGOID || (v) == TEXTOID || \
     (v) == CHAROID || (v) == VARCHAROID || (v) == BPCHAROID)

extern void get_keys_order(char **a, int l, int r, int pos[]);
extern Datum json_path_exists(PG_FUNCTION_ARGS);
extern Datum json_textcontains(PG_FUNCTION_ARGS);
extern Datum json_textcontains_text(PG_FUNCTION_ARGS);
extern Datum jsonb_path_exists(PG_FUNCTION_ARGS);
extern Datum jsonb_path_query_first(PG_FUNCTION_ARGS);

extern int json_typeof_internal(text* json);

#endif   /* PLUGIN_JSON_H */