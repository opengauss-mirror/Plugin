# pg_repack

## Overview

pg_repack reclaims bloat by rewriting tables and indexes, version 1.5.2. It consists of a database extension and a separate command-line client. While normal reads and writes continue, it copies existing data, records and replays incremental changes, then swaps physical files.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Run repacking as an administrator.
- Full-table repacking requires an ordinary persistent Astore heap table with a primary key or a suitable unique key whose columns are NOT NULL. Ordinary B-tree indexes, including multicolumn, expression, and partial indexes, are supported.
- UStore, partitioned or column-store tables, segment/bucket storage, temporary or UNLOGGED tables, encryption, ledger tables, compression, inheritance parent tables, OIDs/UIDs, materialized-view logs, and non-B-tree/INCLUDE indexes are unsupported.
- Initialization and the final swap still require brief exclusive locks; repacking is not completely lock-free.
- Reserve extra disk space for shadow tables, indexes, and incremental logs. Heavy write loads can prolong catch-up.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/pg_repack` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/pg_repack all install
```

The client and server extension must have matching versions. A matching libpq is required at runtime.

Run the following statements in the target database:

```sql
CREATE EXTENSION pg_repack;
SELECT repack.version();
```

## Usage Reference

### Common Client Options

Run pg_repack in an operating-system terminal, using connection parameters for the target database.

| Option | Description |
|---|---|
| -h, -p, -U, -d | Host or socket directory, port, role, and database |
| -t, --table | Selects a target table; can be repeated |
| -c, --schema | Selects tables in a schema |
| -n, --no-order | Removes bloat without reordering rows by index order |
| -o, --order-by | Rewrites rows in the order of specified columns or expressions |
| -x, --only-indexes | Rebuilds only the target table's indexes |
| -i, --index | Selects a specific index |
| -j, --jobs | Number of connections for applicable parallel index work |
| -s, --tablespace | Selects a tablespace for the repacked result |
| -S, --moveidx | Moves indexes together with the selected tablespace change |
| -T, --wait-timeout | Lock wait timeout in seconds |
| -D, --no-kill-backend | Does not cancel or terminate other sessions blocking repacking |
| --dry-run | Lists planned targets without repacking |

See `pg_repack --help` for other options. Without -n/-o, the tool reorders rows according to its chosen index. SQL queries without ORDER BY still have no guaranteed result order.

## Examples

### Version and Sample Data

Run in gsql:

```sql
SELECT repack.version();
SELECT repack.version_sql();
CREATE TABLE repack_example(id integer PRIMARY KEY, payload text)
WITH (storage_type=astore);
INSERT INTO repack_example
SELECT i, repeat('x', 100) FROM generate_series(1, 10000) AS i;
CREATE INDEX repack_payload_idx ON repack_example(payload);
CREATE INDEX repack_expr_idx ON repack_example((lower(payload)));
CREATE INDEX repack_partial_idx ON repack_example(id) WHERE id > 5000;
DELETE FROM repack_example WHERE id % 2 = 0;
```

### Preview and Full-Table Repacking

Run the following in a terminal, replacing connection details as appropriate:

```bash
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -t public.repack_example --dry-run
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -t public.repack_example -n -j 2 -D -T 10
```

The first command only previews targets. The second rewrites without index ordering and does not cancel other sessions after waiting more than 10 seconds for locks.

### Rewriting in Column Order

```bash
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -t public.repack_example -o 'id DESC' -D
```

The physical layout follows the specified expressions. The result order of an ordinary SELECT is still determined by that query's ORDER BY.

### Rebuilding All Indexes or One Index

```bash
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -t public.repack_example -x -j 2 -D
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -i public.repack_payload_idx -D
```

The first command processes the target table's indexes; the second processes only the specified index. Neither rewrites the entire table.

### Selecting Targets by Schema

```bash
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -c public --dry-run
```

After verifying the target scope, remove --dry-run to execute.

### Moving Tables and Indexes to a Tablespace

The following requires an existing example_ts tablespace and the corresponding tablespace privileges:

```bash
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -t public.repack_example -s example_ts -S -D
```

-s selects the tablespace, and -S moves indexes as well. Without -S, index tablespaces follow the tool's defaults.

### Verifying the Repacked Result

```sql
SELECT count(*) FROM repack_example;
-- 5000
SELECT indexname, indexdef FROM pg_indexes WHERE tablename = 'repack_example';
```

Business data and the original table OID are preserved, while physical file layout changes. If targets are skipped after lock timeouts, the client may still exit successfully; check its logs as well.

The repacking workflow automatically calls internal functions in the repack schema to create tables, replay changes, swap files, and clean up. These functions depend on client-held locks and temporary objects and should not be invoked separately. The full-table, index-only, and ordered examples cover the corresponding workflows.

### Privileges and Concurrency

Functions in the repack schema coordinate the client internally and are not granted to PUBLIC by default. Avoid conflicting DDL on a target table during repacking. After cancellation, inspect client logs and temporary-object state before retrying.

## Removing the Extension

```sql
DROP EXTENSION pg_repack;
```
