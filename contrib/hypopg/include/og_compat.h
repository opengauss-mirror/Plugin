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

/* openGauss ABI and symbol isolation; upstream PG_VERSION_NUM is 90204. */
#ifndef HYPOPG_OG_COMPAT_H
#define HYPOPG_OG_COMPAT_H
#include "utils/builtins.h"
#include "knl/knl_variable.h"
#include "utils/guc.h"
#define hypopg_create_index og_hypopg_create_index
#define hypopg_drop_index og_hypopg_drop_index
#define hypopg_reset_index og_hypopg_reset_index
#define get_opclass_name og_hypopg_get_opclass_name
#define build_index_tlist og_hypopg_build_index_tlist
#define CheckPredicate og_hypopg_CheckPredicate
#define CheckMutability og_hypopg_CheckMutability
#define GetIndexOpClass og_hypopg_GetIndexOpClass
#define get_am_name og_hypopg_get_am_name
extern bytea *index_reloptions(Oid, Oid, Datum, bool);
#define work_mem u_sess->attr.attr_memory.work_mem
#endif
