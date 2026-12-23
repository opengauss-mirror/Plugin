# tsm_system_time

## Overview

tsm_system_time provides random block sampling with a millisecond budget, extension version 1.0. Row counts vary with caches, hardware, row width, workload, and table size.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Only ordinary persistent Astore heap tables are supported.
- UStore, column-store or partitioned tables, inheritance parents, segment/bucket storage, temporary or UNLOGGED tables, compression, encryption, and row-level-security tables are unsupported.
- REPEATABLE, system columns, and FOR UPDATE on sampling results are unsupported.
- The budget covers sampling and is checked at block boundaries; processing one block may overrun it. Outer expressions, sorting, and client fetch time are excluded.
- Function Scan materializes results and may spill to temporary files. Block sampling does not guarantee independent, equal-probability row selection.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/tsm_system_time` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/tsm_system_time all install
```

Run the following statements in the target database:

```sql
CREATE EXTENSION tsm_system_time;
```

## Interface Reference

| Interface | Description |
|---|---|
| tsm_system_time_init() | Enables SYSTEM_TIME TABLESAMPLE syntax adaptation for the current connection |
| FROM table_name TABLESAMPLE SYSTEM_TIME(ms) | Samples using a millisecond budget |
| system_time(NULL::table_name, ms) | Calls sampling directly and returns the table's row type without init |

ms is a nonnegative double precision value in milliseconds. 0 returns an empty set; negative values, NaN, and NULL raise errors. Positive infinity permits processing all accessible blocks. The first argument's NULL only specifies the table's row type.

Call init in every new connection before using TABLESAMPLE. Qualify the target as schema.table when a CTE has the same name. The caller needs extension-schema and function privileges plus SELECT on the entire table.

## Examples

```sql
CREATE TABLE sample_time_example(id integer, payload text)
WITH (storage_type=astore);
INSERT INTO sample_time_example
SELECT i, repeat('x', 100) FROM generate_series(1, 10000) AS i;

SELECT tsm_system_time_init();
SELECT count(*) FROM sample_time_example TABLESAMPLE SYSTEM_TIME(5);
SELECT * FROM system_time(NULL::sample_time_example, 1);
SELECT count(*) FROM sample_time_example TABLESAMPLE SYSTEM_TIME(0);
-- The last query returns 0; the other row counts are not fixed.
```

Use the database statement_timeout parameter to limit the entire SQL statement. A sampling budget does not replace a statement timeout.

### Direct Calls with Zero and Infinite Budgets

```sql
SELECT count(*) FROM system_time(NULL::sample_time_example, 0);
-- 0
SELECT count(*) FROM system_time(NULL::sample_time_example, 'Infinity'::float8);
-- 10000: an infinite budget permits processing all accessible blocks.
EXPLAIN SELECT * FROM sample_time_example TABLESAMPLE SYSTEM_TIME(5);
```

## Removing the Extension

```sql
DROP EXTENSION tsm_system_time;
```
