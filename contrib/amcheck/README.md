## Introduction
amcheck provides functions to verify the logical consistency of relations, ported
from PostgreSQL 17 `contrib/amcheck` (extension version 1.4).

* `bt_index_check` / `bt_index_parent_check` verify astore B-Tree indexes: page item
  order, high keys, sibling links, parent/child consistency (parent check only),
  deduplicated (posting list) tuples, optional "every heap tuple is indexed"
  verification (`heapallindexed`), re-finding every tuple from the root
  (`rootdescend`) and uniqueness of unique indexes (`checkunique`).
* `verify_heapam` verifies astore heap tables, materialized views and TOAST tables:
  line pointers, tuple headers, 64-bit transaction IDs and multixacts against the
  relation and cluster horizons, HOT/update chains, attribute lengths and optionally
  TOAST pointers (`check_toast`). Corruption is returned as rows instead of errors.

`bt_index_check` only takes `AccessShareLock`, so it can run alongside normal reads
and writes. `bt_index_parent_check` takes `ShareLock` and blocks concurrent writes to
the table. `verify_heapam` takes `AccessShareLock`.

## Installation
Copy the amcheck directory to openGauss-server/contrib and make.
```
cp contrib/amcheck /YOUR_PATH/openGauss-server/contrib -r
cd /YOUR_PATH/openGauss-server/contrib/amcheck
make && make install
```

## Usage
```sql
CREATE EXTENSION amcheck;

-- B-Tree structure only
SELECT bt_index_check('t_pkey');
-- structure + every visible heap tuple must be indexed + uniqueness
SELECT bt_index_check('t_pkey', heapallindexed => true, checkunique => true);
-- stricter check including parent/child relationships
SELECT bt_index_parent_check('t_pkey', heapallindexed => true, rootdescend => true);

-- heap check, empty result means no corruption was found
SELECT * FROM verify_heapam('t', check_toast => true);
SELECT * FROM verify_heapam('t', on_error_stop => true, startblock => 0, endblock => 99);

-- check all user B-Tree indexes in the current database
SELECT n.nspname, c.relname, bt_index_check(c.oid, true)
FROM pg_index i JOIN pg_class c ON c.oid = i.indexrelid
JOIN pg_class t ON t.oid = i.indrelid
JOIN pg_namespace n ON n.oid = c.relnamespace
JOIN pg_am a ON a.oid = c.relam
WHERE a.amname = 'btree' AND i.indisvalid
  AND n.nspname NOT IN ('pg_catalog', 'information_schema', 'pg_toast')
  AND c.relpersistence <> 't' AND t.parttype = 'n'
  AND COALESCE(t.reloptions::text, '') NOT LIKE '%storage_type=ustore%';
```
All functions are revoked from PUBLIC. Grant `EXECUTE` explicitly to let a
non-superuser run them.

## Supported objects and limitations
| Object | Supported |
| --- | --- |
| astore B-Tree index (including system catalogs, unique, expression, partial, deduplication) | yes |
| astore heap table, materialized view, TOAST table, temporary and unlogged tables | yes |
| segment-page (`segment = on`) and page-compressed (`compresstype`) tables and indexes | yes |
| UStore B-Tree index | no, use the built-in `gs_index_verify()` |
| UStore tables, column store tables, sequences | no |
| partitioned tables / local and global partitioned indexes | no |
| hash bucket tables | no |
| hash, gin, gist, spgist, brin indexes | no |

Differences from PostgreSQL:
* openGauss astore B-Tree has no INCLUDE columns, and deleted pages do not record a
  full transaction ID, so the level of deleted pages is never checked.
* System catalog indexes use B-Tree version 2 (not heapkeyspace), so `rootdescend`
  is rejected for them, the same as for pre-v4 indexes in PostgreSQL.
* The visibility map has no all-frozen bit: `skip => 'all-frozen'` is accepted for
  compatibility but never skips a page, and a NOTICE says so.
* Only on-disk TOAST pointers are reconciled with the TOAST table. Bucket, LOB and
  huge TOAST pointers are recognized but not followed. Attributes of compressed heap
  tuples (`HEAP_COMPRESSED`) are not walked.
* Multixact IDs are only checked against `relminmxid` and the next multixact ID.
* openGauss has no equivalent of `XactTruncationLock`: VACUUM truncates pg_clog
  before it advances the oldest transaction ID. A corrupt xmin or xmax that falls
  into that window can make `verify_heapam` fail with "could not access status of
  transaction" instead of returning a corruption row. Transaction IDs of healthy
  tuples are never older than `relfrozenxid`, so they are not affected.
* openGauss does not export `hash_bytes_extended`, so the Bloom filter used by
  `heapallindexed` uses a seeded `hash_any` and FNV-1a instead.

## Regression tests
```
cd /YOUR_PATH/openGauss-server/contrib/amcheck
make installcheck
```
