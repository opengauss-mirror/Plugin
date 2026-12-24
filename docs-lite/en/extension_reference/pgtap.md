# pgtap

## Overview

pgtap provides SQL test assertions and TAP text output, extension version 1.2.0. It checks expressions, query results, exceptions, timings, and database object definitions and organizes execution of test functions.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Installs the complete 1.2.0 extension without separate core/schema packages, historical upgrade chains, or the Perl pg_prove client.
- Assertion failures normally return not ok text rather than SQL errors. Automation must parse TAP instead of checking only the gsql exit status.
- The equality assertion `is` uses a keyword; call it as `"is"(...)` or qualify it with a schema.
- Session counters use temporary Astore tables; rolling back a savepoint also rolls back assertion numbering.
- Materialized-result comparisons reject EXECUTE of prepared statements with parameters, reporting 0A000.
- Partition, policy, and similar assertions reflect the catalogs and features supported by openGauss. Unsupported structured exception diagnostic fields are left empty.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/pgtap` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/pgtap all install
```

This is a SQL-only extension. The commands prepare and install extension files without producing a separate shared library for this extension.

For each installation or test connection, preserve behavior_compat_options and add accept_empty_str and bind_procedure_searchpath. The latter makes test functions resolve extension functions through search_path. The following preserves existing options and adds missing ones.

Run the following statements in the target database:

```sql
SELECT set_config('behavior_compat_options',
    array_to_string(ARRAY(
        SELECT DISTINCT option_name
        FROM unnest(string_to_array(current_setting('behavior_compat_options'), ',')
             || ARRAY['accept_empty_str', 'bind_procedure_searchpath']) AS option_name
        WHERE option_name <> ''), ','), false);
CREATE EXTENSION pgtap;
```

An administrator creates the extension; ordinary users run assertions after receiving the relevant object privileges. Test functions in custom schemas can explicitly qualify extension function names.

## Interface Reference

Most assertions have overloads with or without descriptive text. When referring to catalog names, explicitly using name, text, name[], and similar types is recommended.

| Feature | Representative Interfaces and Behavior |
|---|---|
| Planning and completion | plan(n), no_plan(), finish(); expected counts, dynamic counting, and final diagnostics |
| Basic assertions | ok, pass, fail, is, isnt, cmp_ok, isa_ok |
| Text matching | LIKE/regex assertions such as alike/ialike, unalike/unialike, matches/imatches, and doesnt_match |
| Exceptions | throws_ok, throws_like, throws_ilike, throws_matching, throws_imatching, lives_ok |
| Sets | set_eq/ne/has/hasnt, ignoring order and duplicate counts |
| Multisets | bag_eq/ne/has/hasnt, preserving duplicate counts |
| Ordered results | results_eq/ne, row_eq, is_empty, isnt_empty; SQL, array, and cursor overloads as supported by each interface |
| Tables and columns | has_table, has_column, columns_are, col_type_is, col_not_null, default-value and check assertions |
| Constraints and indexes | Primary/unique/foreign keys, fk_ok, and index method/column/expression/property assertions |
| Functions and types | has_function, function_returns, strict/volatility/definer properties, and domain/enum/composite assertions |
| Other catalog objects | Schemas, views, materialized views, foreign tables, sequences, triggers, rules, languages, databases, tablespaces, casts, operators, opclasses, and extensions |
| Roles and privileges | Role attributes, memberships, and privileges on databases, tables, columns, functions, schemas, sequences, FDWs/servers, and related objects |
| Partitions and policies | is_partitioned, partitions_are, is_partition_of, policies_are, policy_cmd_is, policy_roles_are |
| Timings | performs_ok, performs_within; results depend on system workload |
| Test organization | skip, todo, todo_start/end, diag, findfuncs, do_tap, runtests |
| Version information | pgtap_version, pg_version, pg_version_num, os_name |

runtests supports test functions and setup/teardown/startup/shutdown lifecycle functions. Default-expression and exception-text checks should follow native deparsing and diagnostic output.

## Examples

The following demonstrates common assertions and assumes installation in public. Each group runs in a transaction, then rolls back example objects and test counters.

### Basic Assertions and Table Structure

```sql
BEGIN;
CREATE TABLE tap_example(id integer PRIMARY KEY, label text NOT NULL)
WITH (storage_type=astore);
INSERT INTO tap_example VALUES (1, 'Alice'), (2, 'Bob');
SELECT plan(10);
SELECT ok(1 + 1 = 2, '布尔断言');
SELECT "is"('Alice'::text, 'Alice'::text, '文本相等');
SELECT isnt(1, 2, '不相等');
SELECT cmp_ok(3, '>', 2, '运算符比较');
SELECT has_table('public'::name, 'tap_example'::name, '表存在');
SELECT has_column('public'::name, 'tap_example'::name, 'label'::name, '列存在');
SELECT col_type_is('public'::name, 'tap_example'::name, 'label'::name,
    'text'::text, '列类型'::text);
SELECT col_not_null('public'::name, 'tap_example'::name, 'label'::name, '非空列');
SELECT has_pk('public'::name, 'tap_example'::name, '存在主键');
SELECT results_eq('SELECT id FROM tap_example ORDER BY id', ARRAY[1,2], '查询结果');
SELECT * FROM finish();
ROLLBACK;
```

Returns a 1..10 plan and 10 ok records. Failed assertions return not ok and diagnostic information.

### Exceptions, Text, and Result Sets

```sql
BEGIN;
SELECT * FROM no_plan();
SELECT throws_ok('SELECT 1/0', '22012'::char(5), NULL, '捕获除零异常');
SELECT lives_ok('SELECT 42', '语句正常执行');
SELECT alike('abcdef'::text, 'abc%', 'LIKE 匹配');
SELECT matches('abc123'::text, '^abc[0-9]+$', '正则匹配');
SELECT set_eq('VALUES (1),(2),(2)', 'VALUES (2),(1)', '忽略顺序和重复次数');
SELECT bag_eq('VALUES (1),(1),(2)', 'VALUES (2),(1),(1)', '保留重复次数');
SELECT is_empty('SELECT 1 WHERE false', '空结果');
SELECT * FROM finish();
ROLLBACK;
```

Use no_plan when the assertion count is not known in advance; finish outputs the final count.

### Organizing Test Functions

```sql
BEGIN;
CREATE SCHEMA tap_example_suite;
CREATE FUNCTION tap_example_suite.test_one() RETURNS SETOF text
AS $$ BEGIN RETURN NEXT public.ok(1 + 1 = 2, '测试函数'); END; $$ LANGUAGE plpgsql;
SELECT * FROM runtests('tap_example_suite'::name, '^test_');
ROLLBACK;
```

runtests discovers and executes matching test functions and supports startup, setup, teardown, and shutdown lifecycle functions.

## Removing the Extension

```sql
DROP EXTENSION pgtap;
```
