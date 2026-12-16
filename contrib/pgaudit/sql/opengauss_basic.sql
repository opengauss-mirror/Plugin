\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION pgaudit;
SET pgaudit.log = 'ddl,read,write';
SET pgaudit.log_relation = on;
SELECT 'pgaudit.enabled' AS test, current_setting('pgaudit.log') = 'ddl,read,write' AS passed;
SELECT 'pgaudit.triggers' AS test, count(*) = 2 AS passed FROM pg_event_trigger
WHERE evtname IN ('pgaudit_ddl_command_end', 'pgaudit_sql_drop');
CREATE TABLE og_audit_basic(id integer, payload text) WITH (storage_type=astore);
INSERT INTO og_audit_basic VALUES (1, 'before');
UPDATE og_audit_basic SET payload = 'after' WHERE id = 1;
SELECT 'pgaudit.read_write' AS test, count(*) = 1 AND bool_and(payload = 'after') AS passed FROM og_audit_basic;
DELETE FROM og_audit_basic;
DROP TABLE og_audit_basic;
SET pgaudit.log = 'none';
DROP EXTENSION "pgaudit";
SELECT 'pgaudit.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'pgaudit') AS passed;
