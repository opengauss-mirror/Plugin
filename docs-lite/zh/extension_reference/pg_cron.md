# pg_cron

## 概述

pg_cron 在数据库中登记周期 SQL 任务，由后台调度并记录运行历史。源码版本为 1.6.4，SQL 扩展版本为 1.6。openGauss 适配保留 pg_cron 自身调度器，默认使用原生后台 worker 执行任务。

## 限制

- 需要管理员手动将 `pg_cron` 加入 `shared_preload_libraries`，并重启实例；内核须包含配套的后台生命周期接口。
- 一个实例使用 cron.database_name 指定的一个数据库保存任务元数据；可通过受限接口调度其他数据库中的任务。
- 后台 worker 模式不支持任务内部显式事务控制。
- 同一任务串行运行，前一次未结束时后续触发等待；不同任务受总并发数和可用 worker 资源限制。
- 仅在主节点正常可写运行状态下启动调度；任务登记成功不表示 SQL 已成功执行。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/pg_cron` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/pg_cron all install
```

内核须包含后台生命周期接口。

需要管理员手动将 `pg_cron` 加入 `postgresql.conf` 的 `shared_preload_libraries` 列表，并配置元数据库。保留已有库名，以下仅展示本插件的配置项，并假定 exampledb 已存在：

```conf
shared_preload_libraries = 'pg_cron'
cron.database_name = 'exampledb'
cron.timezone = 'Asia/Shanghai'
cron.max_running_jobs = 4
cron.use_background_workers = on
```

cron.launcher_user 默认取数据库操作系统账号名；若与初始化数据库的管理员角色不同，应显式设为实际超级用户。重启实例。

在目标数据库执行以下语句：

```sql
CREATE EXTENSION pg_cron;
```

## 接口参考

方括号表示可选参数；函数使用 cron schema。

| 接口 | 说明 |
|---|---|
| cron.schedule(schedule text, command text) | 登记无名称任务，返回 bigint jobid |
| cron.schedule(job_name text, schedule text, command text) | 登记命名任务；当前角色下同名任务更新原定义；保留 name 类型名称重载 |
| cron.schedule_in_database(job_name, schedule, command, database[, username, active]) | 指定目标数据库、角色和启用状态，受额外权限控制 |
| cron.alter_job(job_id[, schedule, command, database, username, active]) | 修改指定属性，未指定的属性保持；可暂停任务 |
| cron.unschedule(job_id bigint)、cron.unschedule(job_name text) | 取消任务后续调度，返回 boolean；不撤销已提交的业务修改 |
| cron.job | 任务定义，含 jobid、schedule、command、目标库、角色及 active |
| cron.job_run_details | 运行历史，含 jobid、runid、bigint job_pid、status、return_message、start_time、end_time |

任务命令按登记角色执行，遵循其数据库权限和角色级配置。普通用户使用前由管理员授予 `USAGE ON SCHEMA cron`；跨库、指定执行身份和修改任务等接口保留受限的默认授权。用户不能借调度接口任意切换成其他角色。

### 调度表达式

| 形式 | 说明 |
|---|---|
| `分 时 日 月 星期` | 五字段日历表达式，如 `0 2 * * *` 为所配置时区每天 02:00 |
| `1 seconds` 至 `59 seconds` | 秒级间隔 |
| `0 12 $ * *` | 每月最后一天 12:00 |
| @hourly、@daily/@midnight、@weekly、@monthly、@yearly/@annually | 常用周期简写 |
| @reboot、@restart | 调度器启动时触发 |

### libpq 连接认证

libpq 模式遵循 pg_hba.conf 和网络认证。需要密码文件时，使用数据库操作系统账号主目录中的 .pgpass，格式为 `host:port:database:user:password`；文件须归该账号所有，通常权限为 0600，不可为符号链接。后台 worker 模式无需该连接密码文件，但仍按任务角色的权限执行。

## GUC 参数

### cron.database_name

**参数说明**：指定保存任务定义和执行历史的数据库。调度器连接该数据库读取任务。

该参数属于POSTMASTER类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：字符串，实例中已存在的数据库名称。

**默认值**：`postgres`

### cron.launcher_user

**参数说明**：指定调度器连接 `cron.database_name` 所指数据库时使用的角色。如果默认账号与初始化管理员角色不同，请指定实际的管理员角色。

该参数属于POSTMASTER类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：字符串，实例中具有管理员权限的数据库角色名。

**默认值**：运行数据库服务的操作系统用户名。

### cron.timezone

**参数说明**：指定调度器解释日历调度表达式时使用的时区。

该参数属于POSTMASTER类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：字符串，可通过数据库时区校验的时区名称。

**默认值**：`GMT`

### cron.use_background_workers

**参数说明**：指定调度器执行任务的方式。

该参数属于POSTMASTER类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示使用后台线程执行任务。
- off表示通过 libpq 建立连接执行任务。

**默认值**：on

### cron.host

**参数说明**：指定 libpq 模式下执行任务的连接地址。后台线程模式忽略此参数。

该参数属于POSTMASTER类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：字符串，libpq 支持的主机名、IP 地址或 Unix 域套接字目录。

**默认值**：`localhost`

### cron.max_running_jobs

**参数说明**：限制同时运行的任务数。实际并发数还受可用连接数、文件描述符和后台线程槽位限制。调度器会将低于 1 的上限调整为 1。要暂停启动任务，请关闭 `cron.launch_active_jobs`。

该参数属于POSTMASTER类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：整型，后台线程模式为 `0`～`W - 1`，libpq 模式为 `0`～`C`。`W` 表示内核后台线程容量（`g_max_worker_processes`），`C` 表示最大连接数（`MaxConnections`）。

**默认值**：后台线程模式为 `min(W - 1, 5)`，libpq 模式为 `min(C, 32)`。

### cron.launch_active_jobs

**参数说明**：控制调度器是否启动已启用的任务。

该参数属于SIGHUP类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示按计划启动已启用的任务。
- off表示暂停启动新任务，正在运行的任务继续执行。

**默认值**：on

### cron.enable_superuser_jobs

**参数说明**：控制是否允许调度以超级用户身份执行的任务。

该参数属于POSTMASTER类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示允许以超级用户身份执行任务。
- off表示禁止以超级用户身份执行任务。

**默认值**：on

### cron.log_statement

**参数说明**：控制调度器是否在执行任务前将任务的 SQL 语句写入服务器日志。

该参数属于POSTMASTER类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示执行任务前将 SQL 语句写入服务器日志。
- off表示调度器在执行任务前不记录 SQL 语句。

**默认值**：on

### cron.log_run

**参数说明**：控制是否将每次任务的执行历史写入 `cron.job_run_details` 表。

该参数属于POSTMASTER类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示将每次任务的执行历史写入 `cron.job_run_details` 表。
- off表示不向该表写入新的执行历史。

**默认值**：on

### cron.log_min_messages

**参数说明**：指定调度器写入服务器日志的最低消息级别。`debug` 等同于 `debug2`。

该参数属于SIGHUP类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：枚举型，`debug5`、`debug4`、`debug3`、`debug2`、`debug1`、`debug`、`info`、`notice`、`warning`、`error`、`log`、`fatal`、`panic`。

**默认值**：`warning`

## 使用示例

以下示例在元数据库的同一 gsql 连接中执行。`\gset` 保存返回的 jobid，后续修改和取消均使用实际编号。

### 无名称与命名任务

```sql
CREATE TABLE cron_example(created_at timestamptz DEFAULT clock_timestamp());
SELECT cron.schedule('0 2 * * *', 'SELECT 1') AS anonymous_job \gset
SELECT cron.schedule('example-job'::text, '2 seconds',
    'INSERT INTO public.cron_example DEFAULT VALUES') AS named_job \gset
SELECT cron.schedule('name-type-job'::name, '@daily', 'SELECT 1') AS name_job \gset
SELECT jobid, jobname, schedule, command, database, username, active
FROM cron.job WHERE jobid IN (:anonymous_job, :named_job, :name_job);
SELECT pg_sleep(5);
SELECT * FROM cron_example;
SELECT jobid, status, return_message, start_time, end_time
FROM cron.job_run_details WHERE jobid = :named_job ORDER BY runid DESC;
```

同名任务可再次调用 schedule 更新定义。业务记录和运行历史的条数受实际调度时间与负载影响。

### 更新、暂停与恢复

```sql
SELECT cron.schedule('example-job'::text, '3 seconds',
    'INSERT INTO public.cron_example DEFAULT VALUES');
SELECT cron.alter_job(:named_job, active := false);
SELECT jobid, schedule, active FROM cron.job WHERE jobid = :named_job;
SELECT cron.alter_job(:named_job, schedule := '5 seconds',
    command := 'INSERT INTO public.cron_example DEFAULT VALUES',
    database := current_database(), username := current_user::text,
    active := true);
```

### 指定目标数据库

```sql
SELECT cron.schedule_in_database('database-job', '@hourly', 'SELECT 1',
    current_database(), current_user::text, false) AS database_job \gset
SELECT jobid, database, username, active
FROM cron.job WHERE jobid = :database_job;
```

示例先以停用状态登记。调度其他已存在的数据库时，将 current_database() 替换为目标库名，并确认执行角色和权限。

### 调度表达式

```sql
SELECT cron.schedule('calendar-job', '0 2 * * *', 'SELECT 1');
SELECT cron.schedule('last-day-job', '0 12 $ * *', 'SELECT 1');
SELECT cron.schedule('hourly-job', '@hourly', 'SELECT 1');
SELECT cron.schedule('startup-job', '@reboot', 'SELECT 1');
```

依次表示每天 02:00、每月最后一天 12:00、每小时和调度器启动时执行。其他简写与秒级范围见调度表达式表。

### 按编号或名称取消

```sql
SELECT cron.unschedule(:anonymous_job::bigint);
SELECT cron.unschedule('example-job'::text);
SELECT cron.unschedule('name-type-job'::name);
SELECT cron.unschedule(:database_job::bigint);
SELECT cron.unschedule(jobid) FROM cron.job
WHERE jobname IN ('calendar-job', 'last-day-job', 'hourly-job', 'startup-job');
```

cron.job_cache_invalidate 是任务表的触发器函数，登记和修改任务时自动执行，无需单独调用。

## 删除扩展

```sql
DROP EXTENSION pg_cron;
```
