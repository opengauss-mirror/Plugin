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

/* -------------------------------------------------------------------------
 *
 * The preceding Mulan PSL v2 notice applies to the Huawei portions of this file.
 *
 * execQual.h
 *    Server function-result cache interfaces used by Dolphin expressions.
 *
 * Portions Copyright (c) 2020 Huawei Technologies Co.,Ltd.
 *
 * -------------------------------------------------------------------------
 */
#ifndef DOLPHIN_EXECQUAL_H
#define DOLPHIN_EXECQUAL_H

#include "nodes/execnodes.h"

extern void EStateFuncAssignCache(ExprState* state, ExprContext* econtext, FuncExpr* fe, FuncExprState* fcache);
extern bool EStateFuncGetRetCache(FuncExprState* fcache, Datum* retvalue, bool* retnull);
extern bool EStateFuncPutRetCache(FuncExprState* fcache, Datum ret);

#endif /* DOLPHIN_EXECQUAL_H */
