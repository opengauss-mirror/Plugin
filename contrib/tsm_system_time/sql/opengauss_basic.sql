\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION tsm_system_time;
SELECT tsm_system_time_init();
CREATE TABLE og_time_basic(id integer) WITH (storage_type=astore);
INSERT INTO og_time_basic SELECT generate_series(1, 1000);
SELECT 'time.zero' AS test, count(*) = 0 AS passed FROM og_time_basic TABLESAMPLE SYSTEM_TIME(0);
SELECT 'time.full' AS test, count(*) = 1000 AND sum(id) = 500500 AS passed
FROM og_time_basic TABLESAMPLE SYSTEM_TIME(100000);
SELECT 'time.function' AS test, count(*) = 0 AS passed FROM system_time(NULL::og_time_basic, 0);
SELECT 'time.function_full' AS test, count(*) = 1000 AS passed FROM system_time(NULL::og_time_basic, 100000);
DROP TABLE og_time_basic;
DROP EXTENSION "tsm_system_time";
SELECT 'tsm_system_time.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'tsm_system_time') AS passed;
