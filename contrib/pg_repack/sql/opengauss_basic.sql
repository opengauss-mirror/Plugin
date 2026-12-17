\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION pg_repack;
SELECT 'repack.version' AS test,
       repack.version() = 'pg_repack 1.5.2' AND repack.version_sql() = repack.version() AS passed;
CREATE TABLE og_repack_basic(id integer PRIMARY KEY, payload text) WITH (storage_type=astore);
INSERT INTO og_repack_basic SELECT i, repeat(md5(i::text), 10) FROM generate_series(1, 1000) i;
DELETE FROM og_repack_basic WHERE id % 2 = 0;
CREATE TEMP TABLE og_repack_before AS
SELECT relfilenode FROM pg_class WHERE oid = 'og_repack_basic'::regclass;
SELECT 'repack.order_by' AS test,
       repack.get_order_by('og_repack_basic_pkey'::regclass, 'og_repack_basic'::regclass) = 'id' AS passed;
-- Run the client against the current regression connection.
\setenv PGHOST :HOST
\setenv PGPORT :PORT
\setenv PGDATABASE :DBNAME
\setenv PGUSER :USER
\! pg_repack --no-order --table=public.og_repack_basic > repack-basic.log 2>&1
SELECT 'repack.rewritten' AS test, c.relfilenode <> b.relfilenode AS passed
FROM pg_class c, og_repack_before b WHERE c.oid = 'og_repack_basic'::regclass;
SELECT 'repack.contents' AS test,
       count(*) = 500 AND sum(id) = 250000 AND bool_and(payload = repeat(md5(id::text), 10)) AS passed
FROM og_repack_basic;
SELECT 'repack.cleanup' AS test,
       NOT EXISTS (SELECT 1 FROM pg_trigger WHERE tgname = 'repack_trigger') AND
       NOT EXISTS (SELECT 1 FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace
                   WHERE n.nspname = 'repack' AND c.relkind IN ('r', 'i', 'S')) AS passed;
DROP TABLE og_repack_basic;
DROP TABLE og_repack_before;
DROP EXTENSION "pg_repack";
SELECT 'pg_repack.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'pg_repack') AS passed;
