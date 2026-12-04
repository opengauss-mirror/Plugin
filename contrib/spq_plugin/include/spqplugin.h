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
 * spqplugin.h
 *        prototypes for functions in contrib/spq/spqplugin.cpp
 *
 * Portions Copyright (c) 2023 Huawei Technologies Co.,Ltd.
 * Portions Copyright (c) 1996-2012, PostgreSQL Global Development Group
 *
 * IDENTIFICATION
 *        contrib/spq/spqplugin.h
 *
 * -------------------------------------------------------------------------
 */
#ifndef SPQPLUGIN_H
#define SPQPLUGIN_H

extern "C" void _PG_init(void);
extern "C" void _PG_fini(void);
extern "C" void spqplugin_invoke(void);
extern THR_LOCAL MemoryContext OptimizerMemoryContext;
extern THR_LOCAL bool SPQ_IN_PROCESSING;

#endif // SPQPLUGIN_H
