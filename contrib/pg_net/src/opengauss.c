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

/* Native worker startup and retry; HTTP dispatch stays in upstream worker/core. */
#include "pg_prelude.h"
#include "tcop/tcopprot.h"
#include <pwd.h>
static THR_LOCAL BackgroundWorker *worker;
static THR_LOCAL postmaster_worker_tick_hook_type previous_tick;
static THR_LOCAL TimestampTz retry_after;
static THR_LOCAL char *database_name;
static THR_LOCAL char *username;
static pthread_once_t curl_once=PTHREAD_ONCE_INIT;
static void curl_init_once(void) { curl_global_init(CURL_GLOBAL_ALL); }
void NetCurlInit(void) { pthread_once(&curl_once,curl_init_once); }
static bool finished(BackgroundWorker *w) { return w->bgw_status==BGW_FAILED || w->bgw_status==BGW_TERMINATED; }
static void recycle(BackgroundWorker *w)
{
    slist_mutable_iter it;
    slist_foreach_modify(it,&t_thrd.bgworker_cxt.bgwlist) {
        if (slist_container(BackgroundWorker,rw_lnode,it.cur)==w) {
            slist_delete_current(&it);
            pthread_mutex_lock(&g_instance.bgw_base_lock);
            BGW_HDR *pool=(BGW_HDR *)g_instance.bgw_base;
            memset(w,0,sizeof(*w));
            w->links.next=(SHM_QUEUE *)pool->free_bgws;
            pool->free_bgws=w;
            pthread_mutex_unlock(&g_instance.bgw_base_lock);
            return;
        }
    }
}
static void main_entry(const BgWorkerContext *b)
{
    if (!t_thrd.mem_cxt.mask_password_mem_cxt)
        t_thrd.mem_cxt.mask_password_mem_cxt=AllocSetContextCreate(TopMemoryContext,
            "pg_net password mask",ALLOCSET_DEFAULT_SIZES);
    SetProcessingMode(NormalProcessing);
    if (!superuser()) ereport(ERROR,(errmsg("pg_net.username must be a superuser")));
    gspqsignal(SIGINT,StatementCancelHandler);
    NetWorkerMain();
}
static void tick(bool can_start,bool reload)
{
    if (previous_tick) previous_tick(can_start,reload);
    if (worker && finished(worker)) {
        recycle(worker);worker=NULL;
        retry_after=GetCurrentTimestamp()+1000000;
    }
    if (worker) {
        if (!can_start) gs_signal_send(worker->bgw_notify_pid,SIGTERM);
        else if (reload) gs_signal_send(worker->bgw_notify_pid,SIGHUP);
    } else if (can_start && GetCurrentTimestamp()>=retry_after) {
        MemoryContext ctx=INSTANCE_GET_MEM_CXT_GROUP(MEMORY_CONTEXT_STORAGE);
        BgWorkerContext *b=(BgWorkerContext *)MemoryContextAllocZero(ctx,sizeof(*b));
        b->databaseName=MemoryContextStrdup(ctx,database_name);
        b->userName=MemoryContextStrdup(ctx,username);
        b->main_entry=main_entry;b->flag=BGWORKER_FLAG_INDIVIDUAL_THREAD;
        if (RegisterBackgroundWorker(b,BGWORKER_FLAG_INDIVIDUAL_THREAD))
            worker=slist_head_element(BackgroundWorker,rw_lnode,&t_thrd.bgworker_cxt.bgwlist);
        else {pfree(b->databaseName);pfree(b->userName);pfree(b);}
        retry_after=GetCurrentTimestamp()+1000000;
    }
}
void NetRegisterWorker(const char *database,const char *user)
{
    if (IsUnderPostmaster) return;
    struct passwd *pw=getpwuid(geteuid());
    database_name=pstrdup(database);
    username=pstrdup(user && *user ? user : (pw ? pw->pw_name : ""));
    previous_tick = RegisterPostmasterWorkerTickHook(tick);
}
