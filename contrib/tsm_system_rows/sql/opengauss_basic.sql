\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION tsm_system_rows;
SELECT tsm_system_rows_init();
CREATE TABLE og_rows_basic(id integer) WITH (storage_type=astore);
INSERT INTO og_rows_basic SELECT generate_series(1, 1000);
SELECT 'rows.sample' AS test, count(*) = 23 AND count(DISTINCT id) = 23 AS passed
FROM og_rows_basic TABLESAMPLE SYSTEM_ROWS(23);
SELECT 'rows.zero' AS test, count(*) = 0 AS passed FROM og_rows_basic TABLESAMPLE SYSTEM_ROWS(0);
SELECT 'rows.exhaust' AS test, count(*) = 1000 AS passed FROM og_rows_basic TABLESAMPLE SYSTEM_ROWS(2000);
SELECT 'rows.function' AS test, count(*) = 7 AS passed FROM system_rows(NULL::og_rows_basic, 7);
DROP TABLE og_rows_basic;
DROP EXTENSION "tsm_system_rows";
SELECT 'tsm_system_rows.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'tsm_system_rows') AS passed;
