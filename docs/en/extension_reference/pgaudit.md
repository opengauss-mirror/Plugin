# pgaudit

## Overview

pgaudit writes session and object-access activity to structured server audit logs, extension version 17.1. It selects audit content by statement class, object, and role.

## Limitations

- An administrator must manually add `pgaudit` to `shared_preload_libraries` and restart the instance. The kernel must include the matching function-access notifications and audit execution-path support.
- When a permission-audit hook is present, related OpFusion fast paths fall back to the regular executor. This may occur even with pgaudit.log=none after preloading; assess its impact for your workload.
- When a request contains multiple SQL statements, audit text may contain the entire request rather than only the current statement.
- The extension adds neither SQL syntax unsupported by the database nor a built-in audit-results table.
- SQL and parameter logs may contain sensitive data. Control logging scope, access, and retention.

## Installation

Follow the [openGauss build guide](https://atomgit.com/opengauss/openGauss-server/blob/master/README.en.md#compilation) to prepare an openGauss source tree that has been built using configure/Make.

Place `contrib/pgaudit` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/pgaudit all install
```

The kernel must include function-access notifications and permission-audit execution-path support.

An administrator must manually add `pgaudit` to the `shared_preload_libraries` list in `postgresql.conf`, preserving existing library names. The following shows only this extension's setting. Restart the instance after changing it:

```conf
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

pgaudit.log accepts none, all, or comma-separated classes, including exclusions. SESSION auditing selects classes; OBJECT auditing selects objects through table/column privileges held by the role specified in pgaudit.role.

### Parameters

Authorized administrators set these parameters; role-level configuration is also supported.

| Option | Description |
|---|---|
| pgaudit.log | Session audit classes; defaults to none |
| pgaudit.role | Role selecting the object-audit scope |
| pgaudit.log_catalog | Whether to include related system-catalog access |
| pgaudit.log_relation | Whether to expand records by relation |
| pgaudit.log_statement | Whether to include SQL text |
| pgaudit.log_statement_once | Whether to output text only once for the same statement |
| pgaudit.log_parameter | Whether to include bound parameters |
| pgaudit.log_parameter_max_size | Maximum parameter output size |
| pgaudit.log_rows | Whether to record processed row counts |
| pgaudit.log_client | Whether to also send records to clients; normally off |
| pgaudit.log_level | Message level used when client output is enabled |

Audit records have an AUDIT prefix and fields including SESSION/OBJECT, statement/substatement identifiers, class, command, object type/name, SQL, parameters, and optional row counts. CSV fields can contain quotes and commas; parsers must follow CSV rules.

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
