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

/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2025-2025. All rights reserved.
 *
 */

#ifndef SPQ_CSTORESCAN_H
#define SPQ_CSTORESCAN_H

#ifdef ENABLE_HTAP
#include "nodes/execnodes.h"
#include "vecexecutor/vecspqcstorescan.h"

IMCStoreScanState* ExecInitSpqCStoreScan(
    SpqCStoreScan* node, Relation parent_heap_rel, EState* estate, int eflags, bool codegen_in_up_level);
VectorBatch* ExecSpqCStoreScan(PlanState* state);

void init_spqcstorescan_hook();
void restore_spqcstorescan_hook();
#endif
#endif  // SPQ_CSTORESCAN_H