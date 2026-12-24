# pgaudit

## Overview

pgaudit writes session and object-access activity to structured server audit logs, extension version 17.1. It selects audit content by statement class, object, and role.

## Limitations

- In openGauss Lite, `disable_memory_stats` defaults to `on`. Set it to `off` in `postgresql.conf` before preloading `pgaudit` to prevent client connections from hanging.
- An administrator must manually add `pgaudit` to `shared_preload_libraries` and restart the instance. The kernel must include the matching function-access notifications and audit execution-path support.
- When a permission-audit hook is present, related OpFusion fast paths fall back to the regular executor. This may occur even with pgaudit.log=none after preloading; assess its impact for your workload.
- When a request contains multiple SQL statements, audit text may contain the entire request rather than only the current statement.
- The extension adds neither SQL syntax unsupported by the database nor a built-in audit-results table.
- SQL and parameter logs may contain sensitive data. Control logging scope, access, and retention.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/pgaudit` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/pgaudit all install
```

The kernel must include function-access notifications and permission-audit execution-path support.

An administrator must manually add `pgaudit` to the `shared_preload_libraries` list in `postgresql.conf`, preserving existing library names. Also set `disable_memory_stats` to `off`, then restart the instance.

```conf
disable_memory_stats = off
shared_preload_libraries = 'pgaudit'
```

Keep pgaudit.log=none before creating the extension.

Run the following statements in the target database:

```sql
CREATE EXTENSION pgaudit;
```

## Configuration Reference

### Audit Classes

| Class | Description |
|---|---|
| READ | SELECT and applicable read/COPY operations |
| WRITE | INSERT, UPDATE, DELETE, and other writes |
| FUNCTION | Function calls, including execution inside expressions |
| ROLE | Role and privilege management |
| DDL | Object definition operations |
| MISC, MISC_SET | Other applicable operations and SET statements |

### Log Format

Audit records have an AUDIT prefix and fields including SESSION/OBJECT, statement/substatement identifiers, class, command, object type/name, SQL, parameters, and optional row counts. CSV fields can contain quotes and commas; parsers must follow CSV rules.

## GUC Parameters

Administrators can configure these audit parameters by session or by role.

### pgaudit.log

**Parameter description**: Selects the statement classes for session auditing. `none` disables session auditing and `all` selects every class. `pgaudit.role` determines the scope of object auditing.

This parameter is a SUSET parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: String. Use `none`, `all`, or a comma-separated list of `read`, `write`, `function`, `role`, `ddl`, `misc`, and `misc_set`. Prefix a class with `-` to exclude it.

**Default value**: `none`

### pgaudit.role

**Parameter description**: Specifies the role used for object auditing. The extension selects objects based on the table and column privileges of this role.

This parameter is a SUSET parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: String. A database role name or an empty string. An empty string leaves the audit role unspecified.

**Default value**: An empty string (`''`).

### pgaudit.log_catalog

**Parameter description**: Controls whether session auditing includes statements that access only system catalogs.

This parameter is a SUSET parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Boolean

- **on** includes statements that access only system catalogs if their audit class is enabled.
- **off** excludes catalog-only statements. Queries that also access user tables remain subject to the selected audit classes.

**Default value**: **on**

### pgaudit.log_client

**Parameter description**: Controls whether the extension also sends audit messages to the client when writing them to the server log.

This parameter is a SUSET parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Boolean

- **on** also sends audit messages to the client.
- **off** keeps audit messages out of the client output.

**Default value**: **off**

### pgaudit.log_level

**Parameter description**: Sets the audit message level when `pgaudit.log_client` is enabled. When client output is disabled, the level is always `LOG`. `debug` is an alias for `debug2`.

This parameter is a SUSET parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: String. Valid values are `debug5`, `debug4`, `debug3`, `debug2`, `debug1`, `debug`, `info`, `notice`, `warning`, `log`.

**Default value**: `log`

### pgaudit.log_parameter

**Parameter description**: Controls whether audit records include bound parameter values.

This parameter is a SUSET parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Boolean

- **on** logs bound values when `pgaudit.log_statement` is enabled.
- **off** omits bound values.

**Default value**: **off**

### pgaudit.log_parameter_max_size

**Parameter description**: Limits the size in bytes of each variable-length bound parameter in the audit log. `0` means unlimited. The extension replaces the entire value with a placeholder when it exceeds the limit.

This parameter is a SUSET parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Integer from `0` to `1073741823` bytes.

**Default value**: `0`

### pgaudit.log_relation

**Parameter description**: Controls whether session auditing generates a separate audit record for each relation referenced by a read or write statement.

This parameter is a SUSET parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Boolean

- **on** generates a separate session audit record for each relation.
- **off** generates one session audit record per statement.

**Default value**: **off**

### pgaudit.log_rows

**Parameter description**: Controls whether audit records include the number of rows returned or affected by a statement.

This parameter is a SUSET parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Boolean

- **on** records the number of rows returned or affected.
- **off** omits the row count.

**Default value**: **off**

### pgaudit.log_statement

**Parameter description**: Controls whether audit records include SQL text and bound parameter values.

This parameter is a SUSET parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Boolean

- **on** logs SQL text and includes bound values if `pgaudit.log_parameter` is enabled.
- **off** omits both SQL text and bound values.

**Default value**: **on**

### pgaudit.log_statement_once

**Parameter description**: Controls whether SQL text and parameters appear only once for each combination of statement ID and substatement ID. This setting applies only to fields enabled for logging.

This parameter is a SUSET parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Boolean

- **on** includes SQL text and parameters only in the first audit record.
- **off** repeats SQL text and parameters in every audit record.

**Default value**: **off**

## Examples

### Session Auditing and Log Fields

Temporarily enable client output in the demonstration connection. Routine use normally reads server logs:

```sql
SET pgaudit.log = 'all, -misc';
SET pgaudit.log_client = on;
SET pgaudit.log_level = notice;
SET pgaudit.log_relation = on;
SET pgaudit.log_statement = on;
SET pgaudit.log_statement_once = on;
SET pgaudit.log_rows = on;
SET pgaudit.log_catalog = off;
CREATE TABLE audit_example(id integer, payload text);
INSERT INTO audit_example VALUES (1, 'first');
SELECT * FROM audit_example;
UPDATE audit_example SET payload = 'updated' WHERE id = 1;
DELETE FROM audit_example WHERE id = 1;
```

Inspect DDL, READ, and WRITE records, relation names, SQL, and processed row counts. Disabling log_catalog reduces system-catalog query logs.

### Function and Configuration Auditing

```sql
SET pgaudit.log = 'function,misc_set';
CREATE FUNCTION audit_example_fn(integer) RETURNS integer
AS $$ BEGIN RETURN $1 + 1; END; $$ LANGUAGE plpgsql;
SELECT audit_example_fn(1);
SET application_name = 'audit-example';
DROP FUNCTION audit_example_fn(integer);
RESET application_name;
```

### Parameter Auditing

```sql
SET pgaudit.log = 'read';
SET pgaudit.log_parameter = on;
SET pgaudit.log_parameter_max_size = 128;
PREPARE audit_lookup(integer) AS SELECT * FROM audit_example WHERE id = $1;
EXECUTE audit_lookup(1);
DEALLOCATE audit_lookup;
RESET pgaudit.log_parameter;
RESET pgaudit.log_parameter_max_size;
```

Parameter visibility also depends on the calling protocol. Applications binding parameters through the extended query protocol can check bound values and length limits. Do not use this option to log actual secrets.

### Role and Object Auditing

Use the existing audit-scope role audit_reader:

```sql
SET pgaudit.log = 'role';
GRANT SELECT ON audit_example TO audit_reader;
SET pgaudit.role = 'audit_reader';
SET pgaudit.log = 'none';
SELECT * FROM audit_example;
-- Produces an OBJECT READ record.
RESET pgaudit.role;
SET pgaudit.log = 'role';
REVOKE SELECT ON audit_example FROM audit_reader;
```

Privileges granted to audit_reader select the object-audit scope; actual users still need their own access privileges.

### DDL and Object-Drop Auditing

```sql
SET pgaudit.log = 'ddl';
CREATE TABLE audit_ddl_example(id integer);
ALTER TABLE audit_ddl_example ADD COLUMN note text;
DROP TABLE audit_ddl_example;
SET pgaudit.log = 'none';
RESET pgaudit.log_relation;
RESET pgaudit.log_statement;
RESET pgaudit.log_statement_once;
RESET pgaudit.log_rows;
RESET pgaudit.log_catalog;
RESET pgaudit.log_client;
RESET pgaudit.log_level;
```

pgaudit_ddl_command_end and pgaudit_sql_drop are event-trigger functions automatically invoked by the DDL/DROP operations above. Do not call them as ordinary SQL functions.

## Removing the Extension

```sql
DROP EXTENSION pgaudit;
```
