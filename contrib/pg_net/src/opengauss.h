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

#ifndef PG_NET_OPENGAUSS_H
#define PG_NET_OPENGAUSS_H
#include "postgres.h"
#include "miscadmin.h"
#include "storage/proc.h"
#include "storage/latch.h"
#include "postmaster/bgworker.h"
#include "postmaster/postmaster.h"
#include "executor/spi.h"
#include "utils/memutils.h"
#include "utils/acl.h"
#include <pthread.h>
#define MyProc t_thrd.proc
#define TopMemoryContext t_thrd.top_mem_cxt
#define process_shared_preload_libraries_in_progress u_sess->misc_cxt.process_shared_preload_libraries_in_progress
#define pqsignal gspqsignal
#define array_create_iterator(a, b, c) array_create_iterator(a, b)
static inline int NetSPIExecute(const char* q, int n, const Oid* t, const Datum* v, const char* z, bool r, long c)
{
    return SPI_execute_with_args(q, n, const_cast<Oid*>(t), const_cast<Datum*>(v), const_cast<char*>(z), r, c, NULL);
}
extern bool RegisterBackgroundWorker(BgWorkerContext*, int);
#include <initializer_list>
#define PG_WAIT_EXTENSION 0
#define WL_EXIT_ON_PM_DEATH WL_POSTMASTER_DEATH
#define WaitLatch(l, f, t, e) WaitLatch(l, f, t)
#define XACT_EVENT_PARALLEL_COMMIT ((XactEvent)101)
#define XACT_EVENT_PARALLEL_ABORT ((XactEvent)102)
#define XACT_EVENT_PARALLEL_PRE_COMMIT ((XactEvent)103)
extern void NetRegisterWorker(const char*, const char*);
extern void NetWorkerMain(void);
extern void NetProcessSignals(void);
extern void NetCurlInit(void);
#endif
