# amcheck

## Overview

amcheck checks structural and data consistency of Astore tables and B-tree indexes to identify possible corruption, extension version 1.4. It provides basic index, parent/child page, and heap-page checks without repairing data.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Supports nonpartitioned Astore tables, materialized views, TOAST tables, and their valid B-tree indexes, including system catalogs, session-local temporary tables, UNLOGGED tables, segment-page storage, and page-compressed objects.
- UStore, UBtree, column storage, partitioned tables and their indexes, hash-bucket objects, and other index methods are unsupported. Use built-in `gs_index_verify()` for UBtree.
- `rootdescend` supports only B-tree version 3. It cannot be enabled for version 2 indexes such as system-catalog indexes.
- `bt_index_check` and `verify_heapam` hold AccessShareLock, allowing normal concurrent reads/writes. `bt_index_parent_check` holds ShareLock, blocking writes and VACUUM; use a maintenance window.
- TOAST checks follow ordinary on-disk pointers, not bucket, LOB, or huge pointers. Row-compressed tuples receive page and tuple-header checks without field-by-field decompression.
- UNLOGGED objects are skipped during recovery; parent/child checks are subject to recovery restrictions on ShareLock.
- All functions revoke PUBLIC execution by default. Grant EXECUTE to selected roles as needed. Once execution is granted, the target table's SELECT privilege is not additionally checked.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/amcheck` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/amcheck all install
```

Run the following statements in the target database:

```sql
CREATE EXTENSION amcheck;
```

## Interface Reference

### Index Checks

| Function | Behavior |
|---|---|
| `bt_index_check(index regclass)` | Checks within-page ordering, boundary keys, sibling links, deduplicated index items, and related invariants |
| `bt_index_check(index regclass, heapallindexed boolean)` | Optionally checks that table rows are covered by the index |
| `bt_index_check(index regclass, heapallindexed boolean, checkunique boolean)` | Optionally checks duplicate rows in a unique index |
| `bt_index_parent_check(index regclass)` | Adds parent/child page and downlink checks to the basic checks |
| `bt_index_parent_check(index regclass, heapallindexed boolean)` | Optionally checks that table rows are covered by the index |
| `bt_index_parent_check(index regclass, heapallindexed boolean, rootdescend boolean)` | Optionally searches again from the root for leaf-page index items |
| `bt_index_parent_check(index regclass, heapallindexed boolean, rootdescend boolean, checkunique boolean)` | Optionally checks duplicate rows in a unique index |

`index` is the index to check. Omitted Boolean arguments are treated as false. A successful check returns void; detected corruption raises an error.

- `heapallindexed=true`: verifies that visible table rows eligible for indexing appear in the index, including expression and partial indexes. The check uses a Bloom filter and can miss corruption.
- `rootdescend=true`: searches again from the root for index items to further verify index search paths.
- `checkunique=true`: checks for visible duplicate rows in a unique index.

### Heap-Page Checks

```sql
verify_heapam(
    relation regclass,
    on_error_stop boolean DEFAULT false,
    check_toast boolean DEFAULT false,
    skip text DEFAULT 'none',
    startblock bigint DEFAULT NULL,
    endblock bigint DEFAULT NULL
)
```

Checks page line pointers, tuple headers, transaction-ID ranges, update chains, and field lengths.

| Option | Description |
|---|---|
| `relation` | Target table, materialized view, or TOAST table |
| `on_error_stop` | If true, completes the page where corruption is found, then stops scanning later pages and returns collected problems |
| `check_toast` | If true, also checks external TOAST data |
| `skip` | `none` checks all specified pages; `all-visible` skips pages marked all-visible; `all-frozen` emits a NOTICE and still checks all pages. Values are case-insensitive |
| `startblock`, `endblock` | Inclusive zero-based first/last blocks. NULL selects the first/last relation block, respectively; non-NULL bounds must be within the relation |

Returns a set of problem records containing `blkno bigint` (block), `offnum integer` (page item position), `attnum integer` (attribute), and `msg text` (description). No problems yields an empty set. Severe corruption can raise an error directly; not every problem is guaranteed to be returned as a row.

## Examples

### Preparing a Sample Table

```sql
CREATE TABLE amcheck_example(id integer PRIMARY KEY, payload text)
WITH (storage_type=astore);
ALTER TABLE amcheck_example ALTER COLUMN payload SET STORAGE EXTERNAL;
INSERT INTO amcheck_example
SELECT i, repeat(md5(i::text), 300) FROM generate_series(1, 1000) AS i;
```

### Basic Index, Coverage, and Uniqueness Checks

```sql
-- Basic check.
SELECT bt_index_check('amcheck_example_pkey');
-- Also check table-row index coverage.
SELECT bt_index_check('amcheck_example_pkey', true);
-- Also check for visible duplicates in a unique index.
SELECT bt_index_check('amcheck_example_pkey', true, true);
```

### Parent/Child Pages and Search Paths

```sql
-- Check parent/child relationships.
SELECT bt_index_parent_check('amcheck_example_pkey');
-- Also check table-row index coverage.
SELECT bt_index_parent_check('amcheck_example_pkey', true);
-- Also search again from the root for index items.
SELECT bt_index_parent_check('amcheck_example_pkey', true, true);
-- Also check uniqueness.
SELECT bt_index_parent_check('amcheck_example_pkey', true, true, true);
```

Successful completion without an error means these checks found no problem.

### Heap-Page and TOAST Checks

```sql
SELECT * FROM verify_heapam('amcheck_example');
SELECT * FROM verify_heapam('amcheck_example', check_toast => true);
```

No detected problems yields an empty set in both cases.

### Block Ranges and Stop Conditions

```sql
-- Check only block 0; if corruption is found, complete this page and stop.
SELECT * FROM verify_heapam('amcheck_example',
    on_error_stop => true, startblock => 0, endblock => 0);
```

### Page-Skipping Options

```sql
VACUUM amcheck_example;
-- Skip pages marked all-visible.
SELECT * FROM verify_heapam('amcheck_example', skip => 'all-visible');
-- Check all pages, the default behavior.
SELECT * FROM verify_heapam('amcheck_example', skip => 'none');
-- Emit a NOTICE and still check all pages.
SELECT * FROM verify_heapam('amcheck_example', skip => 'all-frozen');
```

## Removing the Extension

```sql
DROP EXTENSION amcheck;
```
