\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION pg_visibility;
CREATE TABLE og_visibility_basic(id integer) WITH (storage_type=astore);
SELECT 'visibility.empty' AS test, count(*) = 0 AS passed FROM pg_visibility('og_visibility_basic');
INSERT INTO og_visibility_basic SELECT generate_series(1, 1000);
VACUUM og_visibility_basic;
SELECT 'visibility.pages' AS test, count(*) > 0 AND bool_and(all_frozen IS NULL) AS passed
FROM pg_visibility('og_visibility_basic');
SELECT 'visibility.consistent' AS test,
       all_visible = (SELECT count(*) FROM pg_visibility_map('og_visibility_basic') WHERE all_visible) AS passed
FROM pg_visibility_map_summary('og_visibility_basic');
SELECT 'visibility.healthy' AS test, count(*) = 0 AS passed FROM pg_check_visible('og_visibility_basic');
SELECT pg_truncate_visibility_map('og_visibility_basic');
SELECT 'visibility.reset' AS test, all_visible = 0 AS passed FROM pg_visibility_map_summary('og_visibility_basic');
SELECT 'visibility.rows' AS test, count(*) = 1000 AND sum(id) = 500500 AS passed FROM og_visibility_basic;
DROP TABLE og_visibility_basic;
DROP EXTENSION "pg_visibility";
SELECT 'pg_visibility.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'pg_visibility') AS passed;
