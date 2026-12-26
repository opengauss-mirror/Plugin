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

/* openGauss thread and backend API adaptation for upstream pg_cron. */
#ifndef PG_CRON_OPENGAUSS_H
#define PG_CRON_OPENGAUSS_H
#include "postgres.h"
#include "miscadmin.h"
#include "utils/guc.h"
#include "storage/proc.h"
#include "storage/latch.h"
#include "postmaster/bgworker.h"
#include "postmaster/postmaster.h"

#define MaxConnections g_instance.attr.attr_network.MaxConnections
#define PostPortNumber g_instance.attr.attr_network.PostPortNumber
#define max_files_per_process g_instance.attr.attr_common.max_files_per_process
#define max_worker_processes g_max_worker_processes
#define MyProc t_thrd.proc
#define MyLatch (&t_thrd.proc->procLatch)
#define MyProcPid t_thrd.proc_cxt.MyProcPid
#define TopMemoryContext t_thrd.top_mem_cxt
#define CurrentResourceOwner t_thrd.utils_cxt.CurrentResourceOwner
#define process_shared_preload_libraries_in_progress u_sess->misc_cxt.process_shared_preload_libraries_in_progress
#define pqsignal gspqsignal
#define GetUserNameFromId(id, missing_ok) GetUserNameFromId(id)

/* The SDK requires the cursor argument explicitly. */
#include "executor/spi.h"
#define SPI_execute_with_args(q, n, t, v, z, r, c) SPI_execute_with_args(q, n, t, v, z, r, c, NULL)
struct CronTask;
struct CronJob;
extern bool RegisterBackgroundWorker(BgWorkerContext *, int);
extern void CronRegisterLauncher(void);
extern bool CronStartJobWorker(CronTask *, CronJob *);
extern int64 CronJobWorkerPid(CronTask *);
extern bool CronJobWorkerFinished(CronTask *);
extern void CronCancelJobWorker(CronTask *);
extern void CronCollectJobWorker(CronTask *, bool *, char **);
extern void CronCleanupConnections(void);
extern void CronExecuteWorkerCommand(const char *);
extern char *CronReadPassword(const char *, int, const char *, const char *);
extern void CronSetWorkerResult(const char *);
#endif
