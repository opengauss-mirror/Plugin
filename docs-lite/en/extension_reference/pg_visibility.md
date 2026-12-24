# pg_visibility

## Overview

pg_visibility reads and checks visibility maps (VM) and heap-page header flags, extension version 1.2. This port supports the native all_visible capability.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Native VM has no all_frozen bit. Every all_frozen result column is NULL, and pg_check_frozen raises 0A000. NULL indicates the capability is absent.
- Supports nonpartitioned Astore heap tables, eligible TOAST tables, materialized views, session-local temporary tables, and UNLOGGED tables.
- UStore, column storage, segment/bucket storage, partition addressing, other sessions' temporary tables, and objects without heap VM such as indexes, ordinary views, sequences, and foreign tables are unsupported.
- pg_check_visible is supported only on the primary node and is not a general corruption checker.
- Clearing VM is a nontransactional physical operation that SQL rollback cannot undo; it does not delete heap data.
- All functions revoke PUBLIC execution by default. Administrators can grant access as needed; predefined monitoring roles are not created automatically.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/pg_visibility` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/pg_visibility all install
```

Run the following statements in the target database:

```sql
CREATE EXTENSION pg_visibility;
```

## Interface Reference

| Function | Result |
|---|---|
| pg_visibility_map(regclass, blkno bigint) | all_visible and all_frozen for one page |
| pg_visibility_map(regclass) | Set of blkno, all_visible, and all_frozen for the relation |
| pg_visibility(regclass, blkno bigint) | VM flags and page-header pd_all_visible for one page |
| pg_visibility(regclass) | Set of blkno, VM flags, and pd_all_visible for the relation |
| pg_visibility_map_summary(regclass) | Count of all_visible pages and all_frozen; the latter is NULL |
| pg_check_visible(regclass) | t_ctid values of visibility violations on pages marked all_visible; empty for a healthy relation |
| pg_check_frozen(regclass) | Unsupported in this port; raises 0A000 |
| pg_truncate_visibility_map(regclass) | Clears VM, returns void, and holds AccessExclusiveLock |

regclass identifies the relation; blkno is a zero-based block number. Grant checking and map-modification privileges to appropriate roles separately, avoiding maintenance privileges for ordinary query users.

## Examples

### Preparing a Sample Relation

Perform the following on a dedicated sample table:

```sql
CREATE TABLE visibility_example(id integer) WITH (storage_type=astore);
INSERT INTO visibility_example SELECT generate_series(1, 1000);
VACUUM visibility_example;
```

### Querying VM for One Page or a Whole Table

```sql
SELECT * FROM pg_visibility_map('visibility_example'::regclass, 0);
SELECT * FROM pg_visibility_map('visibility_example'::regclass);
```

### Checking Heap-Page Header Flags

```sql
SELECT * FROM pg_visibility('visibility_example'::regclass, 0);
SELECT * FROM pg_visibility('visibility_example'::regclass);
```

Compare VM all_visible with page-header pd_all_visible. all_frozen is always NULL.

### Summary and Consistency Checks

```sql
SELECT * FROM pg_visibility_map_summary('visibility_example'::regclass);
SELECT * FROM pg_check_visible('visibility_example'::regclass);
```

pg_check_visible returns an empty set for a healthy relation. Long-running transactions, defer_csn_cleanup_time, and cleanup rules affect all_visible; VACUUM does not guarantee every bit is immediately set.

### Clearing and Rebuilding the Map

```sql
SELECT pg_truncate_visibility_map('visibility_example'::regclass);
SELECT * FROM pg_visibility_map_summary('visibility_example'::regclass);
VACUUM visibility_example;
SELECT * FROM pg_visibility_map_summary('visibility_example'::regclass);
```

Clearing VM does not delete heap data, but is a nontransactional physical operation. ROLLBACK cannot restore the original map.

### Current Frozen-Page Check Limitation

```sql
SELECT * FROM pg_check_frozen('visibility_example'::regclass);
-- Raises 0A000: all_frozen is currently unsupported.
```

This statement demonstrates an unsupported interface boundary.

## Removing the Extension

```sql
DROP EXTENSION pg_visibility;
```
