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

/* Native openGauss worker lifecycle; scheduling stays in pg_cron.c. */
#include "opengauss.h"
#include "cron.h"
#include "pg_cron.h"
#include "job_metadata.h"
#include "task_states.h"
#include "storage/ipc.h"
#include "access/xact.h"
#include "utils/memutils.h"
#include "utils/acl.h"
#include "tcop/tcopprot.h"
#include <pwd.h>
#include <sys/stat.h>
#include <fcntl.h>

extern void PgCronLauncherMain(Datum);

struct CronWorkerResult {
    bool success;
    char message[1024];
};
struct CronWorkerArgs {
    CronWorkerResult *result;
    char command[FLEXIBLE_ARRAY_MEMBER];
};
struct CronWorkerHandle {
    BackgroundWorker *native;
    CronWorkerResult *result;
};
static THR_LOCAL CronWorkerResult *workerResult;
static THR_LOCAL List *jobWorkers = NIL;
static THR_LOCAL BackgroundWorker *launcher;
static THR_LOCAL postmaster_worker_tick_hook_type previousTick;
static THR_LOCAL TimestampTz retryAfter;

static bool Finished(BackgroundWorker *w)
{
    return w->bgw_status == BGW_FAILED || w->bgw_status == BGW_TERMINATED;
}

/* Recycle only this handle: other completed tasks still need their errors.
 * This is the same native free-list protocol as BgworkerListRecycleFinished. */
static void Recycle(BackgroundWorker *worker)
{
    slist_mutable_iter it;
    slist_foreach_modify(it, &t_thrd.bgworker_cxt.bgwlist) {
        BackgroundWorker *w = slist_container(BackgroundWorker, rw_lnode, it.cur);
        if (w == worker && Finished(w)) {
            slist_delete_current(&it);
            pthread_mutex_lock(&g_instance.bgw_base_lock);
            BGW_HDR *pool = (BGW_HDR *)g_instance.bgw_base;
            memset(w, 0, sizeof(*w));
            w->links.next = (SHM_QUEUE *)pool->free_bgws;
            pool->free_bgws = w;
            pthread_mutex_unlock(&g_instance.bgw_base_lock);
            return;
        }
    }
}

/* Contexts consumed by native individual workers must live at instance level. */
static BgWorkerContext *NewContext(const char *database, const char *user,
                                   bgworker_main main, void *args)
{
    MemoryContext ctx = INSTANCE_GET_MEM_CXT_GROUP(MEMORY_CONTEXT_STORAGE);
    BgWorkerContext *b = (BgWorkerContext *)MemoryContextAllocZero(ctx, sizeof(*b));
    b->databaseName = MemoryContextStrdup(ctx, database);
    b->userName = MemoryContextStrdup(ctx, user);
    b->main_entry = main;
    b->bgshared = args;
    b->flag = BGWORKER_FLAG_INDIVIDUAL_THREAD;
    return b;
}
static BackgroundWorker *Start(BgWorkerContext *b)
{
    if (!RegisterBackgroundWorker(b, BGWORKER_FLAG_INDIVIDUAL_THREAD)) {
        pfree(b->databaseName);
        pfree(b->userName);
        if (b->bgshared) pfree(b->bgshared);
        pfree(b);
        return NULL;
    }
    return slist_head_element(BackgroundWorker, rw_lnode, &t_thrd.bgworker_cxt.bgwlist);
}

/* Native index workers do not create the error-reporting mask context. */
static void InitErrorContext(void)
{
    if (!t_thrd.mem_cxt.mask_password_mem_cxt)
        t_thrd.mem_cxt.mask_password_mem_cxt = AllocSetContextCreate(TopMemoryContext,
            "pg_cron mask password", ALLOCSET_DEFAULT_MINSIZE,
            ALLOCSET_DEFAULT_INITSIZE, ALLOCSET_DEFAULT_MAXSIZE);
}

static void JobMain(const BgWorkerContext *b)
{
    InitErrorContext();
    /* Individual workers ignore SIGINT by default. SQL execution needs it for
     * statement_timeout and pg_cancel_backend, just like a regular backend. */
    gspqsignal(SIGINT, StatementCancelHandler);
    CronWorkerArgs *a = (CronWorkerArgs *)b->bgshared;
    workerResult = a->result;
    CronExecuteWorkerCommand(a->command);
    workerResult->success = true;
}
void CronSetWorkerResult(const char *tag)
{
    if (workerResult)
        snprintf(workerResult->message, sizeof(workerResult->message), "%s", tag);
}

bool CronStartJobWorker(CronTask *task, CronJob *job)
{
    MemoryContext ctx = INSTANCE_GET_MEM_CXT_GROUP(MEMORY_CONTEXT_STORAGE);
    CronWorkerHandle *h = (CronWorkerHandle *)MemoryContextAllocZero(TopMemoryContext, sizeof(*h));
    CronWorkerArgs *a = (CronWorkerArgs *)MemoryContextAllocZero(ctx, sizeof(*a) + strlen(job->command) + 1);
    h->result = (CronWorkerResult *)MemoryContextAllocZero(ctx, sizeof(*h->result));
    a->result = h->result;
    strcpy(a->command, job->command);
    h->native = Start(NewContext(job->database, job->userName, JobMain, a));
    if (!h->native) {
        pfree(h->result);
        pfree(h);
        return false;
    }
    MemoryContext old = MemoryContextSwitchTo(TopMemoryContext);
    jobWorkers = lappend(jobWorkers, h);
    MemoryContextSwitchTo(old);
    task->worker = h;
    return true;
}
int64 CronJobWorkerPid(CronTask *task)
{
    return (int64)((CronWorkerHandle *)task->worker)->native->bgw_notify_pid;
}
bool CronJobWorkerFinished(CronTask *task)
{
    return Finished(((CronWorkerHandle *)task->worker)->native);
}
void CronCancelJobWorker(CronTask *task)
{
    CronWorkerHandle *h = (CronWorkerHandle *)task->worker;
    if (!Finished(h->native)) gs_signal_send(h->native->bgw_notify_pid, SIGTERM);
    /* Keep the handle alive until the worker exits, including its error path. */
    while (!Finished(h->native)) pg_usleep(10000);
    bool success;
    char *message;
    CronCollectJobWorker(task, &success, &message);
}
void CronCollectJobWorker(CronTask *task, bool *success, char **message)
{
    CronWorkerHandle *h = (CronWorkerHandle *)task->worker;
    *success = h->result->success && h->native->bgw_status != BGW_FAILED;
    *message = pstrdup(*success ? h->result->message :
        (h->native->bgw_edata.message[0] ? h->native->bgw_edata.message : "background worker terminated"));
    jobWorkers = list_delete_ptr(jobWorkers, h);
    Recycle(h->native);
    pfree(h->result);
    pfree(h);
    task->worker = NULL;
}
static void CleanupJobs(int code, Datum arg)
{
    CronCleanupConnections();
    ListCell *cell;
    foreach(cell, jobWorkers) {
        CronWorkerHandle *h = (CronWorkerHandle *)lfirst(cell);
        if (!Finished(h->native)) gs_signal_send(h->native->bgw_notify_pid, SIGTERM);
    }
    foreach(cell, jobWorkers) {
        CronWorkerHandle *h = (CronWorkerHandle *)lfirst(cell);
        while (!Finished(h->native)) pg_usleep(10000);
        Recycle(h->native);
        pfree(h->result);
    }
}
static void LauncherMain(const BgWorkerContext *b)
{
    InitErrorContext();
    if (!superuser()) ereport(ERROR, (errmsg("cron.launcher_user must be a superuser")));
    on_shmem_exit(CleanupJobs, 0);
    PgCronLauncherMain(0);
}
static void Tick(bool canStart, bool reload)
{
    if (previousTick) previousTick(canStart, reload);
    if (launcher && Finished(launcher)) {
        Recycle(launcher);
        launcher = NULL;
        retryAfter = GetCurrentTimestamp() + 1000000;
    }
    if (launcher) {
        if (!canStart) gs_signal_send(launcher->bgw_notify_pid, SIGTERM);
        else if (reload) gs_signal_send(launcher->bgw_notify_pid, SIGHUP);
    } else if (canStart && GetCurrentTimestamp() >= retryAfter) {
        /* The initial database owner normally has the instance OS account name.
         * A custom bootstrap role can be selected explicitly with this GUC. */
        extern char *CronLauncherUser;
        launcher = Start(NewContext(CronTableDatabaseName, CronLauncherUser, LauncherMain, NULL));
        retryAfter = GetCurrentTimestamp() + 1000000;
    }
}
char *CronLauncherUser;
void CronRegisterLauncher(void)
{
    static char defaultUser[NAMEDATALEN];
    if (!IsUnderPostmaster) {
        struct passwd *pw = getpwuid(geteuid());
        snprintf(defaultUser, sizeof(defaultUser), "%s", pw ? pw->pw_name : "");
    }
    DefineCustomStringVariable("cron.launcher_user", "Superuser used by the scheduler thread.",
        NULL, &CronLauncherUser, defaultUser, PGC_POSTMASTER,
        GUC_SUPERUSER_ONLY, NULL, NULL, NULL);
    if (!IsUnderPostmaster) {
        previousTick = RegisterPostmasterWorkerTickHook(Tick);
    }
}

/* Some openGauss libpq builds disable SUPPORT_PGPASSFILE. Keep upstream
 * pg_cron's per-user authentication model without storing passwords in SQL. */
char *CronReadPassword(const char *host, int port, const char *database, const char *user)
{
    const char *path = getenv("PGPASSFILE");
    char defaultPath[MAXPGPATH];
    if (!path || !*path) {
        const char *home = getenv("HOME");
        if (!home) return NULL;
        snprintf(defaultPath, sizeof(defaultPath), "%s/.pgpass", home);
        path = defaultPath;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        (st.st_mode & (S_IRWXG | S_IRWXO)) || st.st_uid != geteuid()) {
        close(fd);
        ereport(WARNING, (errmsg("pg_cron password file must be a regular file owned by the server account with mode 0600")));
        return NULL;
    }
    FILE *file = fdopen(fd, "r");
    if (!file) { close(fd); return NULL; }
    char *line = NULL;
    size_t capacity = 0;
    char portText[16];
    snprintf(portText, sizeof(portText), "%d", port);
    const char *match[4] = {host[0] == '/' ? "localhost" : host, portText, database, user};
    char *password = NULL;
    while (getline(&line, &capacity, file) >= 0) {
        if (line[0] == '#' || line[0] == '\n') continue;
        char *fields[5];
        char *read = line, *write = line;
        int n = 0;
        fields[n++] = write;
        while (*read && *read != '\n' && *read != '\r') {
            if (*read == '\\' && read[1]) { ++read; *write++ = *read++; }
            else if (*read == ':' && n < 5) {
                *write++ = '\0'; ++read; fields[n++] = write;
            } else *write++ = *read++;
        }
        *write = '\0';
        bool found = n == 5;
        for (int i = 0; found && i < 4; ++i)
            found = strcmp(fields[i], "*") == 0 || strcmp(fields[i], match[i]) == 0;
        if (found) { password = pstrdup(fields[4]); break; }
    }
    if (line) { memset_s(line, capacity, 0, capacity); free(line); }
    fclose(file);
    return password;
}
