\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE SCHEMA hypo;
CREATE EXTENSION hypopg WITH SCHEMA hypo;
CREATE EXTENSION index_advisor;
CREATE TABLE og_advisor_basic(id integer, payload text) WITH (storage_type=astore);
INSERT INTO og_advisor_basic SELECT i, repeat('x', 100) FROM generate_series(1, 20000) i;
ANALYZE og_advisor_basic;
SELECT 'advisor.recommendation' AS test,
       coalesce(array_length(index_statements, 1), 0) > 0 AND
       coalesce(array_length(errors, 1), 0) = 0 AS passed
FROM index_advisor('SELECT * FROM og_advisor_basic WHERE id = $1');
SELECT 'advisor.costs' AS test,
       total_cost_after::text::numeric < total_cost_before::text::numeric AS passed
FROM index_advisor('SELECT * FROM og_advisor_basic WHERE id = $1');
SELECT 'advisor.cleanup' AS test, count(*) = 0 AS passed FROM hypo.hypopg();
SELECT 'advisor.no_physical_index' AS test,
       NOT EXISTS (SELECT 1 FROM pg_indexes WHERE tablename = 'og_advisor_basic') AS passed;
DROP TABLE og_advisor_basic;
DROP EXTENSION "index_advisor";
SELECT 'index_advisor.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'index_advisor') AS passed;
DROP EXTENSION hypopg;
DROP SCHEMA hypo;
