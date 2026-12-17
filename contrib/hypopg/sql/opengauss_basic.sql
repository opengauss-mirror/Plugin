\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE SCHEMA hypo;
CREATE EXTENSION hypopg WITH SCHEMA hypo;
CREATE TABLE og_hypo_basic(id integer, payload text) WITH (storage_type=astore);
INSERT INTO og_hypo_basic SELECT i, repeat('x', 100) FROM generate_series(1, 10000) i;
ANALYZE og_hypo_basic;
SELECT 'hypopg.empty' AS test, count(*) = 0 AS passed FROM hypo.hypopg();
SELECT 'hypopg.create' AS test, count(*) = 1 AS passed
FROM hypo.hypopg_create_index('CREATE INDEX ON og_hypo_basic(id)');
SELECT 'hypopg.metadata' AS test,
       count(*) = 1 AND bool_and(hypo.hypopg_relation_size(indexrelid) > 0) AND
       bool_and(hypo.hypopg_get_indexdef(indexrelid) LIKE '%og_hypo_basic%') AS passed FROM hypo.hypopg();
CREATE FUNCTION og_hypo_plan() RETURNS boolean LANGUAGE plpgsql AS $$
DECLARE line text;
BEGIN
    FOR line IN EXECUTE 'EXPLAIN SELECT * FROM og_hypo_basic WHERE id = 42' LOOP
        IF line LIKE '%Index%Scan%' AND line LIKE '%btree%' THEN RETURN true; END IF;
    END LOOP;
    RETURN false;
END;
$$;
SELECT 'hypopg.plan' AS test, og_hypo_plan() AS passed;
SELECT 'hypopg.no_physical_index' AS test,
       NOT EXISTS (SELECT 1 FROM pg_indexes WHERE tablename = 'og_hypo_basic') AS passed;
SELECT 'hypopg.drop_index' AS test, hypo.hypopg_drop_index(indexrelid) AS passed FROM hypo.hypopg();
CREATE INDEX og_hypo_real ON og_hypo_basic(id);
SELECT 'hypopg.hide' AS test, hypo.hypopg_hide_index('og_hypo_real'::regclass) AS passed;
SELECT 'hypopg.hidden' AS test, count(*) = 1 AS passed FROM hypo.hypopg_hidden_indexes();
SELECT 'hypopg.unhide' AS test, hypo.hypopg_unhide_index('og_hypo_real'::regclass) AS passed;
SELECT hypo.hypopg_reset();
SELECT 'hypopg.reset' AS test, count(*) = 0 AS passed FROM hypo.hypopg();
DROP FUNCTION og_hypo_plan();
DROP TABLE og_hypo_basic;
DROP EXTENSION "hypopg";
SELECT 'hypopg.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'hypopg') AS passed;
DROP SCHEMA hypo;
