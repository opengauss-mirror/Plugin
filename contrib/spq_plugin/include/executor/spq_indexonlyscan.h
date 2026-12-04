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
* spq_indexonlyscan.h
* 
* Portions Copyright (c) 2023 Huawei Technologies Co.,Ltd.
* -------------------------------------------------------------------------
 */
#ifndef SPQ_INDEXONLYSCAN_H
#define SPQ_INDEXONLYSCAN_H

#include "nodes/execnodes.h"
#include "executor/node/nodeSpqIndexonlyscan.h"

IndexScanState* ExecInitSpqIndexOnlyScan(SpqIndexScan* node, EState* estate, int eflags);
TupleTableSlot* ExecSpqIndexOnlyScan(PlanState* state);
TupleTableSlot* SpqIndexOnlyNext(IndexOnlyScanState* node);

void init_spqindexonlyscan_hook();
void restore_spqindexonlyscan_hook();

#endif  // SPQ_INDEXONLYSCAN_H
