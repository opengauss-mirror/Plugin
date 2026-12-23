# index_advisor

## Overview

index_advisor evaluates candidate hypothetical indexes for a single query, compares estimated planning costs, and returns suggested DDL. Extension version 0.2.0 depends on hypopg and creates no real indexes.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Inherits hypopg's requirement: enable_global_plancache=off.
- Candidates are single-column B-tree indexes on supported types in ordinary persistent Astore tables for which the caller has SELECT privileges. System/extension objects, existing equivalent single-column indexes, and unsupported storage are skipped.
- Accepts one SELECT statement, optionally with parameter placeholders. Concatenated multiple statements are rejected.
- Suggestions depend on current statistics and optimizer estimates. They do not exhaust all multicolumn indexes or guarantee lower actual query latency.
- Existing hypothetical/hidden indexes affect the baseline. For a baseline using only real indexes, reset/unhide them first.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/hypopg` and `contrib/index_advisor` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install them separately:

```bash
make -C contrib/hypopg all install
make -C contrib/index_advisor all install
```

This is a SQL-only extension. The commands prepare and install extension files without producing a separate shared library for this extension.

Depends on hypopg. The first command builds and installs that dependency and can be omitted if a matching version is already available.

Run the following statements in the target database:

```sql
CREATE SCHEMA hypo;
CREATE EXTENSION hypopg WITH SCHEMA hypo;
CREATE EXTENSION index_advisor;
```

An existing hypopg installation can be reused; the advisor locates its actual installation schema.

## Interface Reference

```sql
index_advisor(query text)
```

| Result Column | Type | Description |
|---|---|---|
| startup_cost_before, startup_cost_after | jsonb | Startup costs before and after adding candidate indexes |
| total_cost_before, total_cost_after | jsonb | Total costs before and after adding candidate indexes |
| index_statements | text[] | DDL for candidate indexes used by the final plan |
| errors | text[] | Evaluation errors; empty on success. Costs can be NULL on failure |

Parameterized queries are compared using generic plans. On completion or error, the call removes its own new candidate indexes and prepared statements and restores parameter changes, preserving the caller's previous state.

## Examples

```sql
CREATE TABLE advisor_example(id integer, payload text)
WITH (storage_type=astore);
INSERT INTO advisor_example
SELECT i, repeat('x', 100) FROM generate_series(1, 100000) AS i;
ANALYZE advisor_example;

SELECT * FROM public.index_advisor(
    'SELECT * FROM public.advisor_example WHERE id = 42');
SELECT * FROM public.index_advisor(
    'SELECT * FROM public.advisor_example WHERE id = $1');
```

Inspect errors, before/after costs, and index_statements. After evaluating disk usage, write-maintenance costs, and actual business plans, an authorized user can execute the suggested DDL.

### Errors and Session State After a Call

```sql
SELECT errors FROM public.index_advisor(
    'SELECT * FROM public.advisor_example WHERE missing_column = 1');
SELECT * FROM hypo.hypopg_list_indexes;
```

The first query's errors explain why evaluation failed; the second checks that no new candidates remain. Hypothetical indexes that existed before the call are retained.

## Removing the Extension

```sql
DROP EXTENSION index_advisor;
```
