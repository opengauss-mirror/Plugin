# pg_prewarm

## Overview

pg_prewarm proactively reads relation pages into the operating-system cache or database shared buffers. Extension version 1.2 provides manual prewarming.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Supports ordinary persistent Astore row tables and ordinary B-tree indexes.
- UStore, partitioned or column-store relations, segment/bucket storage, temporary or UNLOGGED relations, compression, encryption, and direct TOAST-table access are unsupported. init/bcm forks are unsupported.
- Does not provide autoprewarm background cache-list saving, restart restoration, or its related functions and parameters.
- Later workloads may evict prewarmed pages. If a relation exceeds cache capacity, all its pages are not guaranteed to remain cached simultaneously.
- The caller needs SELECT privileges on the target relation.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/pg_prewarm` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/pg_prewarm all install
```

Run the following statements in the target database:

```sql
CREATE EXTENSION pg_prewarm;
```

## Function Reference

```sql
pg_prewarm(regclass, mode text DEFAULT 'buffer', fork text DEFAULT 'main',
           first_block bigint DEFAULT 0, last_block bigint DEFAULT NULL)
RETURNS bigint
```

| Parameter | Description |
|---|---|
| regclass | Target table or index; can be specified as `'schema.table'::regclass` |
| mode | buffer, read, or prefetch |
| fork | An existing main, fsm, or vm fork; defaults to main |
| first_block | First block number, starting at 0, inclusive |
| last_block | Last block number, inclusive; NULL selects the end of the fork |

Returns the number of blocks processed. An empty table or valid reversed range returns 0. Invalid modes, missing forks, and out-of-range blocks raise errors.

| Mode | Behavior and Return Value |
|---|---|
| buffer | Synchronously accesses database shared buffers; already cached pages also count |
| read | Synchronously reads files to warm the operating-system cache without loading shared buffers |
| prefetch | Issues asynchronous operating-system read-ahead hints; returns the number of hinted blocks without guaranteeing completion or residency |

## Examples

```sql
CREATE TABLE prewarm_example(id integer, payload text)
WITH (storage_type=astore);
INSERT INTO prewarm_example
SELECT i, repeat('x', 100) FROM generate_series(1, 10000) AS i;

SELECT pg_prewarm('prewarm_example'::regclass);
SELECT pg_prewarm('prewarm_example'::regclass, 'read');
SELECT pg_prewarm('prewarm_example'::regclass, 'prefetch');
SELECT pg_prewarm('prewarm_example'::regclass, 'buffer', 'main', 0, 1);
-- The last call accesses blocks 0 and 1 and returns 2; the relation must contain at least two blocks.
```

Prewarming does not modify business data or guarantee a fixed query speedup.

### Prewarming Indexes and Other Forks

```sql
CREATE INDEX prewarm_example_id_idx ON prewarm_example(id);
SELECT pg_prewarm('prewarm_example_id_idx'::regclass, 'buffer');
VACUUM prewarm_example;
SELECT pg_prewarm('prewarm_example'::regclass, 'read', 'fsm');
SELECT pg_prewarm('prewarm_example'::regclass, 'buffer', 'vm');
```

The fsm and vm forks must already exist. Each call returns the number of blocks processed in that fork.

## Removing the Extension

```sql
DROP EXTENSION pg_prewarm;
```
