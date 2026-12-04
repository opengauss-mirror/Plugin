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
* spq_bitmap_heapscan.h
*
* Portions Copyright (c) 2023, Huawei Technologies Co.,Ltd.
*
* -------------------------------------------------------------------------
 */
#ifndef SPQ_BITMAPHEAPSCAN_H
#define SPQ_BITMAPHEAPSCAN_H

#include "nodes/execnodes.h"
#include "executor/node/nodeSpqBitmapHeapscan.h"

IndexScanState* ExecSpqInitBitmapHeapScan(BitmapHeapScan* node, EState* estate, int eflags);
TupleTableSlot* ExecSpqBitmapHeapScan(PlanState* state);
TupleTableSlot* BitmapHeapTblNext(BitmapHeapScanState* node);

void init_spqbitmapheapscan_hook();
void restore_spqbitmapheapscan_hook();

#endif  // SPQ_BITMAPHEAPSCAN_H
