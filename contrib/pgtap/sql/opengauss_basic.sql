\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
SET behavior_compat_options = 'accept_empty_str,bind_procedure_searchpath';
CREATE EXTENSION pgtap;
BEGIN;
CREATE TABLE og_tap_basic(id integer PRIMARY KEY, label text) WITH (storage_type=astore);
INSERT INTO og_tap_basic VALUES (1, 'hello'), (2, '中文');
SELECT plan(6);
SELECT ok(2 + 2 = 4, 'arithmetic');
SELECT "is"((SELECT label FROM og_tap_basic WHERE id = 2), '中文'::text, 'text equality');
SELECT has_table('og_tap_basic'::name, 'table exists');
SELECT col_type_is('og_tap_basic'::name, 'label'::name, 'text'::text, 'column type');
SELECT results_eq('SELECT id FROM og_tap_basic ORDER BY id', ARRAY[1, 2], 'ordered rows');
SELECT throws_ok('SELECT 1 / 0', '22012'::char(5), NULL, 'expected error');
SELECT * FROM finish();
ROLLBACK;
DROP EXTENSION "pgtap";
SELECT 'pgtap.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'pgtap') AS passed;
