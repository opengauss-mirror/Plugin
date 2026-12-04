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
* spq_seqscan.h
*
* Portions Copyright (c) 1996-2012, PostgreSQL Global Development Group
* Portions Copyright (c) 1994, Regents of the University of California
*
* -------------------------------------------------------------------------
 */
#ifndef SPQ_SEQSCAN_H
#define SPQ_SEQSCAN_H

#include "executor/node/nodeSpqSeqscan.h"
#include "nodes/execnodes.h"

SpqSeqScanState* ExecInitSpqSeqScan(SpqSeqScan* node, EState* estate, int eflags);
TupleTableSlot* ExecSpqSeqScan(PlanState* node);
void ExecEndSpqSeqScan(SpqSeqScanState* node);
void ExecReScanSpqSeqScan(SpqSeqScanState* node);

void init_spqseqscan_hook();
void restore_spqseqscan_hook();

extern void GetInstanceIDAndSliceNumber(PlannedStmt* stmt, int totaldop, int &sliceNumber, int &instanceID);
#endif  // SPQ_SEQSCAN_H