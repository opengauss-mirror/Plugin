# pg_cron

## Overview

pg_cron registers recurring SQL jobs, schedules them in the background, and records run history. The source version is 1.6.4 and SQL extension version is 1.6. The openGauss port retains pg_cron's scheduler and uses native background workers by default.

## Limitations

- An administrator must manually add `pg_cron` to `shared_preload_libraries` and restart the instance. The kernel must include the matching background lifecycle interfaces.
- Each instance stores job metadata in one database selected by cron.database_name. Restricted interfaces can schedule jobs in other databases.
- Background-worker mode does not support explicit transaction control inside a job.
- Each job runs serially; later triggers wait for an unfinished run. Different jobs are limited by total concurrency and available worker resources.
- Scheduling starts only on a primary node in normal writable operation. Successful registration does not mean the SQL has executed successfully.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/pg_cron` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/pg_cron all install
```

The kernel must include the background lifecycle interfaces.

An administrator must manually add `pg_cron` to the `shared_preload_libraries` list in `postgresql.conf` and configure the metadata database. Preserve existing library names. The following shows only this extension's settings and assumes exampledb already exists:

```conf
shared_preload_libraries = 'pg_cron'
cron.database_name = 'exampledb'
cron.timezone = 'Asia/Shanghai'
cron.max_running_jobs = 4
cron.use_background_workers = on
```

cron.launcher_user defaults to the database operating-system account name. If this differs from the database's initial administrator role, explicitly set the actual superuser. Restart the instance.

Run the following statements in the target database:

```sql
CREATE EXTENSION pg_cron;
```

## Interface Reference

Square brackets denote optional arguments. Functions use the cron schema.

| Interface | Description |
|---|---|
| cron.schedule(schedule text, command text) | Registers an unnamed job and returns its bigint jobid |
| cron.schedule(job_name text, schedule text, command text) | Registers a named job; the same name under the current role updates its definition. The name-typed overload is retained |
| cron.schedule_in_database(job_name, schedule, command, database[, username, active]) | Selects database, role, and enabled state; additional privileges are required |
| cron.alter_job(job_id[, schedule, command, database, username, active]) | Changes specified attributes while preserving omitted ones; can pause a job |
| cron.unschedule(job_id bigint), cron.unschedule(job_name text) | Cancels future scheduling and returns boolean; does not undo committed changes |
| cron.job | Job definitions, including jobid, schedule, command, database, role, and active |
| cron.job_run_details | Run history, including jobid, runid, bigint job_pid, status, return_message, start_time, and end_time |

Commands execute as the registered role and follow its database permissions and role settings. Before ordinary users call these interfaces, an administrator must grant `USAGE ON SCHEMA cron`. Cross-database scheduling, explicit execution identities, and job modification retain restricted default privileges. Scheduling cannot arbitrarily switch users to another role.

### Schedule Expressions

| Form | Description |
|---|---|
| `minute hour day month weekday` | Five-field calendar expression; for example, `0 2 * * *` means daily at 02:00 in the configured time zone |
| `1 seconds` through `59 seconds` | Second-based intervals |
| `0 12 $ * *` | Noon on the last day of each month |
| @hourly, @daily/@midnight, @weekly, @monthly, @yearly/@annually | Common schedule abbreviations |
| @reboot, @restart | Triggers when the scheduler starts |

### libpq Authentication

libpq mode follows pg_hba.conf and network authentication. If a password file is needed, use .pgpass in the database operating-system account's home directory, with format `host:port:database:user:password`. The file must belong to that account, normally have mode 0600, and not be a symbolic link. Background-worker mode does not require this connection password file, but still executes with the job role's privileges.

## GUC Parameters

### cron.database_name

**Parameter description**: Specifies the database that stores job definitions and run history. The scheduler connects to this database to read jobs.

This parameter is a POSTMASTER parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: String. The name of an existing database in the instance.

**Default value**: `postgres`

### cron.launcher_user

**Parameter description**: Specifies the role the scheduler uses to connect to the database named by `cron.database_name`. If the default account differs from the initial administrator role, specify the actual administrator role.

This parameter is a POSTMASTER parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: String. The name of a database role with administrator privileges in the instance.

**Default value**: The operating system user name of the database service account.

### cron.timezone

**Parameter description**: Specifies the time zone the scheduler uses to interpret calendar-based schedules.

This parameter is a POSTMASTER parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: String. A time zone name accepted by the database.

**Default value**: `GMT`

### cron.use_background_workers

**Parameter description**: Specifies how the scheduler runs jobs.

This parameter is a POSTMASTER parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Boolean

- **on** runs jobs in background workers.
- **off** opens a libpq connection for each job.

**Default value**: **on**

### cron.host

**Parameter description**: Specifies the connection address for jobs that use libpq. Background workers ignore this setting.

This parameter is a POSTMASTER parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: String. A host name, IP address, or Unix-domain socket directory accepted by libpq.

**Default value**: `localhost`

### cron.max_running_jobs

**Parameter description**: Limits the number of jobs that can run concurrently. Available connections, file descriptors, and worker slots can further restrict concurrency. The scheduler raises a limit of zero to one. To pause new jobs, disable `cron.launch_active_jobs`.

This parameter is a POSTMASTER parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Integer. In background worker mode, `0` to `W - 1`. In libpq mode, `0` to `C`. `W` is the kernel worker capacity (`g_max_worker_processes`), and `C` is the maximum number of connections (`MaxConnections`).

**Default value**: `min(W - 1, 5)` in background worker mode and `min(C, 32)` in libpq mode.

### cron.launch_active_jobs

**Parameter description**: Controls whether the scheduler starts enabled jobs.

This parameter is a SIGHUP parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Boolean

- **on** starts enabled jobs on schedule.
- **off** suspends new job launches and lets running jobs finish.

**Default value**: **on**

### cron.enable_superuser_jobs

**Parameter description**: Controls whether the scheduler can run jobs as a superuser.

This parameter is a POSTMASTER parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Boolean

- **on** allows jobs to run as a superuser.
- **off** prevents jobs from running as a superuser.

**Default value**: **on**

### cron.log_statement

**Parameter description**: Controls whether the scheduler writes the SQL statement to the server log before running a job.

This parameter is a POSTMASTER parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Boolean

- **on** logs the SQL statement before each job runs.
- **off** skips logging the SQL statement before each job runs.

**Default value**: **on**

### cron.log_run

**Parameter description**: Controls whether the scheduler records each job run in the `cron.job_run_details` table.

This parameter is a POSTMASTER parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Boolean

- **on** records each job run in `cron.job_run_details`.
- **off** skips recording new job runs in that table.

**Default value**: **on**

### cron.log_min_messages

**Parameter description**: Sets the minimum severity of scheduler messages written to the server log. `debug` is an alias for `debug2`.

This parameter is a SIGHUP parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Enumerated type. Valid values are `debug5`, `debug4`, `debug3`, `debug2`, `debug1`, `debug`, `info`, `notice`, `warning`, `error`, `log`, `fatal`, `panic`.

**Default value**: `warning`

## Examples

Run these examples in the same gsql connection to the metadata database. `\gset` saves the returned jobid; later modifications and cancellations use the actual identifier.

### Unnamed and Named Jobs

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

Calling schedule again with the same name updates the definition. Business-row and run-history counts depend on actual scheduling times and workload.

### Updating, Pausing, and Resuming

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

### Selecting a Target Database

```sql
SELECT cron.schedule_in_database('database-job', '@hourly', 'SELECT 1',
    current_database(), current_user::text, false) AS database_job \gset
SELECT jobid, database, username, active
FROM cron.job WHERE jobid = :database_job;
```

The example first registers a disabled job. To schedule in another existing database, replace current_database() with its name and verify the execution role and permissions.

### Schedule Expressions

```sql
SELECT cron.schedule('calendar-job', '0 2 * * *', 'SELECT 1');
SELECT cron.schedule('last-day-job', '0 12 $ * *', 'SELECT 1');
SELECT cron.schedule('hourly-job', '@hourly', 'SELECT 1');
SELECT cron.schedule('startup-job', '@reboot', 'SELECT 1');
```

These forms mean daily at 02:00, noon on each month's last day, hourly, and on scheduler startup, respectively. Other abbreviations and second-based intervals are listed above.

### Cancellation by Identifier or Name

```sql
SELECT cron.unschedule(:anonymous_job::bigint);
SELECT cron.unschedule('example-job'::text);
SELECT cron.unschedule('name-type-job'::name);
SELECT cron.unschedule(:database_job::bigint);
SELECT cron.unschedule(jobid) FROM cron.job
WHERE jobname IN ('calendar-job', 'last-day-job', 'hourly-job', 'startup-job');
```

cron.job_cache_invalidate is the trigger function on the job table. Registration and modification invoke it automatically; manual calls are unnecessary.

## Removing the Extension

```sql
DROP EXTENSION pg_cron;
```
