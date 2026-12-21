# hypopg

## Overview

hypopg registers hypothetical indexes in the current session so EXPLAIN can estimate plans and costs as if those indexes existed. Version 1.4.1 creates no physical index files and does not directly accelerate actual queries.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Requires enable_global_plancache=off; otherwise module initialization reports unsupported operation.
- Supports B-tree hypothetical indexes on ordinary nonpartitioned, nonbucketed Astore tables, including multicolumn, unique, expression, partial, ordering, and fillfactor options. UStore, column storage, partitioning, INCLUDE, and non-B-tree hypothetical indexes are unsupported.
- Only plain EXPLAIN uses hypothetical indexes. Actual SELECT, EXECUTE, and EXPLAIN ANALYZE use real executable plans.
- A unique hypothetical index does not enforce uniqueness on actual writes.
- openGauss has built-in functions with the same names. Qualify extension functions with their schema; this page consistently uses hypo.

## Installation

Follow the [openGauss build guide](https://atomgit.com/opengauss/openGauss-server/blob/master/README.en.md#compilation) to prepare an openGauss source tree that has been built using configure/Make.

Place `contrib/hypopg` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/hypopg all install
```

Run the following statements in the target database:

```sql
SHOW enable_global_plancache;
CREATE SCHEMA hypo;
CREATE EXTENSION hypopg WITH SCHEMA hypo;
```

## Interface Reference

The functions and views below are all in the hypo schema.

| Interface | Result and Behavior |
|---|---|
| hypopg_create_index(sql text) | Parses CREATE INDEX and returns indexrelid and indexname |
| hypopg() | Lists session hypothetical-index names, OIDs, tables, columns, and definition metadata; indexprs/indpred are serialized text |
| hypopg_list_indexes view | Lists hypothetical indexes, schemas, tables, access methods, and related information |
| hypopg_get_indexdef(oid) | Returns index DDL text |
| hypopg_relation_size(oid) | Returns estimated index bytes without allocating a file |
| hypopg_drop_index(oid) | Removes one hypothetical index and returns boolean |
| hypopg_reset(), hypopg_reset_index() | Clears hypothetical indexes in the current session |
| hypopg_hide_index(oid) | Hides a real or hypothetical index from EXPLAIN in this session |
| hypopg_unhide_index(oid), hypopg_unhide_all_indexes() | Restores a specified index or clears all hidden-index state |
| hypopg_hidden_indexes(), hypopg_hidden_indexes view | Lists hidden indexes |
| hypopg_check_query(text) | Parses and validates a single query for index_advisor |

| Option | Description |
|---|---|
| hypopg.enabled | Controls whether hypothetical indexes participate in planning |
| hypopg.use_real_oids | Controls hypothetical-index identifier allocation; does not create physical indexes |

Hypothetical and hidden-index state is isolated by session. While this state exists, session cached plans are invalidated around EXPLAIN; prepared-statement definitions remain, so subsequent execution replans them.

## Examples

### Creating and Inspecting Hypothetical Indexes

Run the following sequentially in the same gsql connection. `\gset` saves the returned index identifier.

```sql
CREATE TABLE hypo_example(id integer, payload text)
WITH (storage_type=astore);
INSERT INTO hypo_example
SELECT i, repeat('x', 100) FROM generate_series(1, 100000) AS i;
ANALYZE hypo_example;

SELECT hypo.hypopg_check_query(
    'SELECT * FROM public.hypo_example WHERE id = 42');
EXPLAIN SELECT * FROM hypo_example WHERE id = 42;
SELECT indexrelid AS hypo_id FROM hypo.hypopg_create_index(
    'CREATE INDEX ON public.hypo_example(id)') \gset
SELECT * FROM hypo.hypopg();
SELECT * FROM hypo.hypopg_list_indexes;
SELECT hypo.hypopg_get_indexdef(:hypo_id::oid);
SELECT hypo.hypopg_relation_size(:hypo_id::oid);
EXPLAIN SELECT * FROM hypo_example WHERE id = 42;
```

Compare the two plans and estimated costs. The index size is estimated; no physical file is created.

### Enabling, Disabling, and Real Execution

```sql
SET hypopg.enabled = off;
EXPLAIN SELECT * FROM hypo_example WHERE id = 42;
SET hypopg.enabled = on;
EXPLAIN SELECT * FROM hypo_example WHERE id = 42;
EXPLAIN ANALYZE SELECT * FROM hypo_example WHERE id = 42;
SELECT count(*) FROM hypo_example WHERE id = 42;
SHOW hypopg.use_real_oids;
```

EXPLAIN ANALYZE and real queries do not use hypothetical indexes. use_real_oids controls identifier allocation for subsequent hypothetical indexes.

### Hiding and Restoring Indexes

```sql
SELECT hypo.hypopg_hide_index(:hypo_id::oid);
SELECT * FROM hypo.hypopg_hidden_indexes();
SELECT * FROM hypo.hypopg_hidden_indexes;
EXPLAIN SELECT * FROM hypo_example WHERE id = 42;
SELECT hypo.hypopg_unhide_index(:hypo_id::oid);

CREATE INDEX hypo_example_real_idx ON hypo_example(id);
SELECT hypo.hypopg_hide_index('hypo_example_real_idx'::regclass::oid);
EXPLAIN SELECT * FROM hypo_example WHERE id = 42;
SELECT hypo.hypopg_unhide_all_indexes();
```

Hiding affects only EXPLAIN in the current session. It neither removes real indexes nor changes actual query execution capabilities.

### Index Definitions and Identifier Allocation

```sql
SET hypopg.use_real_oids = on;
SELECT * FROM hypo.hypopg_create_index(
    'CREATE UNIQUE INDEX ON public.hypo_example(id, payload) WITH (fillfactor=80)');
SELECT * FROM hypo.hypopg_create_index(
    'CREATE INDEX ON public.hypo_example((lower(payload))) WHERE id > 100');
SELECT * FROM hypo.hypopg_create_index(
    'CREATE INDEX ON public.hypo_example(id DESC NULLS LAST)');
SELECT * FROM hypo.hypopg_list_indexes;
RESET hypopg.use_real_oids;
```

The examples demonstrate a multicolumn unique index with storage parameters, an expression/partial index, and ordering options. Hypothetical uniqueness does not constrain actual writes.

### Removal and Cleanup

```sql
SELECT hypo.hypopg_drop_index(:hypo_id::oid);
SELECT * FROM hypo.hypopg_create_index(
    'CREATE INDEX ON public.hypo_example(payload)');
SELECT hypo.hypopg_reset_index();
SELECT * FROM hypo.hypopg_create_index(
    'CREATE INDEX ON public.hypo_example(id)');
SELECT hypo.hypopg_reset();
SELECT * FROM hypo.hypopg_list_indexes;
```

The final query should return no hypothetical-index entries.

## Removing the Extension

```sql
DROP EXTENSION hypopg;
```
