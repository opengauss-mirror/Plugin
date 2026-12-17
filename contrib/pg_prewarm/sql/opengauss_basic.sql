\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION pg_prewarm;
CREATE TABLE og_prewarm_basic(id integer, payload text) WITH (storage_type=astore);
INSERT INTO og_prewarm_basic SELECT i, repeat(md5(i::text), 20) FROM generate_series(1, 1000) i;
SELECT 'prewarm.buffer' AS test,
       pg_prewarm('og_prewarm_basic') = pg_relation_size('og_prewarm_basic') / current_setting('block_size')::integer AS passed;
SELECT 'prewarm.read' AS test,
       pg_prewarm('og_prewarm_basic', 'read') = pg_relation_size('og_prewarm_basic') / current_setting('block_size')::integer AS passed;
SELECT 'prewarm.prefetch' AS test,
       pg_prewarm('og_prewarm_basic', 'prefetch') = pg_relation_size('og_prewarm_basic') / current_setting('block_size')::integer AS passed;
SELECT 'prewarm.range' AS test, pg_prewarm('og_prewarm_basic', 'buffer', 'main', 1, 3) = 3 AS passed;
SELECT 'prewarm.rows' AS test, count(*) = 1000 AND sum(id) = 500500 AS passed FROM og_prewarm_basic;
DROP TABLE og_prewarm_basic;
DROP EXTENSION "pg_prewarm";
SELECT 'pg_prewarm.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'pg_prewarm') AS passed;
