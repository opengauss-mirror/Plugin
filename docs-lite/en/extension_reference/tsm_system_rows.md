# tsm_system_rows

## Overview

tsm_system_rows provides random block sampling by target row count, extension version 1.0. With enough data, it returns the specified number of visible rows without randomly sorting the whole table.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Only ordinary persistent Astore heap tables are supported. UStore, column-store or partitioned tables, inheritance parents, segment/bucket storage, temporary or UNLOGGED tables, compression, encryption, and row-level-security tables are unsupported.
- REPEATABLE, system columns such as ctid/tableoid, and FOR UPDATE on sampling results are unsupported.
- Sampling is block-based; rows in the same block may be correlated. Independent, equal-probability row sampling is not guaranteed.
- Results are materialized by Function Scan, are subject to work_mem, and may spill to temporary files.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/tsm_system_rows` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/tsm_system_rows all install
```

Run the following statements in the target database:

```sql
CREATE EXTENSION tsm_system_rows;
```

## Interface Reference

| Interface | Description |
|---|---|
| tsm_system_rows_init() | Enables SYSTEM_ROWS TABLESAMPLE syntax adaptation for the current connection |
| FROM table_name TABLESAMPLE SYSTEM_ROWS(n) | Returns up to n rows from the target table |
| system_rows(NULL::table_name, n) | Samples directly without syntax adaptation, returning a set of the table's row type |

n is a nonnegative bigint. 0 returns an empty set; negative values and NULL raise errors. A target exceeding the visible row count returns all sampleable rows. The first argument of the direct function specifies the table's row type: pass `NULL::schema.table`, not a scalar type.

Call init in every new connection before using TABLESAMPLE. The direct function avoids this initialization requirement. If a query contains a CTE with the same name, qualify the physical table as schema.table. The caller needs extension-schema and function privileges plus SELECT on the entire table.

## Examples

```sql
CREATE TABLE sample_rows_example(id integer, payload text)
WITH (storage_type=astore);
INSERT INTO sample_rows_example
SELECT i, 'value-' || i FROM generate_series(1, 1000) AS i;

SELECT tsm_system_rows_init();
SELECT count(*) FROM sample_rows_example TABLESAMPLE SYSTEM_ROWS(10);
-- 10

SELECT * FROM system_rows(NULL::sample_rows_example, 5);
SELECT count(*) FROM sample_rows_example TABLESAMPLE SYSTEM_ROWS(10)
WHERE id > 500;
-- WHERE is applied after sampling, so the last query may return fewer than 10 rows.
```

EXPLAIN shows Function Scan. After saving the query as a view, its deparsed form shows a function call.

### Zero Rows, Full-Table Limits, and Execution Plans

```sql
SELECT count(*) FROM system_rows(NULL::sample_rows_example, 0);
-- 0
SELECT count(*) FROM system_rows(NULL::sample_rows_example, 2000);
-- 1000: a target larger than the sample table returns all sampleable rows.
EXPLAIN SELECT * FROM sample_rows_example TABLESAMPLE SYSTEM_ROWS(10);
```

## Removing the Extension

```sql
DROP EXTENSION tsm_system_rows;
```
