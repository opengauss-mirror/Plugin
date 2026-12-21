CREATE TABLE bttest_a(id int8);
CREATE TABLE bttest_b(id int8);
CREATE TABLE bttest_multi(id int8, data int8);
CREATE TABLE delete_test_table (a bigint, b bigint, c bigint, d bigint);

INSERT INTO bttest_a SELECT * FROM generate_series(1, 100000);
INSERT INTO bttest_b SELECT * FROM generate_series(100000, 1, -1);
INSERT INTO bttest_multi SELECT i, i%2  FROM generate_series(1, 100000) as i;

CREATE INDEX bttest_a_idx ON bttest_a USING btree (id) WITH (deduplication = on);
CREATE INDEX bttest_b_idx ON bttest_b USING btree (id);
CREATE UNIQUE INDEX bttest_multi_idx ON bttest_multi
USING btree (id, data);

CREATE ROLE regress_bttest_role PASSWORD 'Gauss@123';

-- verify permissions are checked (error due to function not callable)
SET ROLE regress_bttest_role PASSWORD 'Gauss@123';
SELECT bt_index_check('bttest_a_idx'::regclass);
SELECT bt_index_parent_check('bttest_a_idx'::regclass);
RESET ROLE;

-- we, intentionally, don't check relation permissions - it's useful
-- to run this cluster-wide with a restricted account, and as tested
-- above explicit permission has to be granted for that.
GRANT EXECUTE ON FUNCTION bt_index_check(regclass) TO regress_bttest_role;
GRANT EXECUTE ON FUNCTION bt_index_parent_check(regclass) TO regress_bttest_role;
GRANT EXECUTE ON FUNCTION bt_index_check(regclass, boolean) TO regress_bttest_role;
GRANT EXECUTE ON FUNCTION bt_index_parent_check(regclass, boolean) TO regress_bttest_role;
SET ROLE regress_bttest_role PASSWORD 'Gauss@123';
SELECT bt_index_check('bttest_a_idx');
SELECT bt_index_parent_check('bttest_a_idx');
RESET ROLE;

-- verify plain tables are rejected (error)
SELECT bt_index_check('bttest_a');
SELECT bt_index_parent_check('bttest_a');

-- verify non-existing indexes are rejected (error)
SELECT bt_index_check(17);
SELECT bt_index_parent_check(17);

-- verify wrong index types are rejected (error)
BEGIN;
CREATE INDEX bttest_a_hash_idx ON bttest_a USING hash(id);
SELECT bt_index_parent_check('bttest_a_hash_idx');
ROLLBACK;

-- verify UStore indexes are rejected with a hint (error)
CREATE TABLE bttest_ustore(id int8) WITH (storage_type = ustore);
CREATE INDEX bttest_ustore_idx ON bttest_ustore(id);
SELECT bt_index_check('bttest_ustore_idx');
DROP TABLE bttest_ustore;

-- verify indexes of partitioned tables are rejected (error)
CREATE TABLE bttest_part(id int8) PARTITION BY RANGE (id)
  (PARTITION p1 VALUES LESS THAN (100), PARTITION p2 VALUES LESS THAN (MAXVALUE));
CREATE INDEX bttest_part_idx ON bttest_part(id) LOCAL;
SELECT bt_index_check('bttest_part_idx');
DROP TABLE bttest_part;

-- normal check outside of xact
SELECT bt_index_check('bttest_a_idx');
-- more expansive tests
SELECT bt_index_check('bttest_a_idx', true);
SELECT bt_index_parent_check('bttest_b_idx', true);

BEGIN;
SELECT bt_index_check('bttest_a_idx');
SELECT bt_index_parent_check('bttest_b_idx');
-- make sure we don't have any leftover locks
SELECT * FROM pg_locks
WHERE relation = ANY(ARRAY['bttest_a', 'bttest_a_idx', 'bttest_b', 'bttest_b_idx']::regclass[])
    AND pid = pg_backend_pid();
COMMIT;

-- Deduplication
TRUNCATE bttest_a;
INSERT INTO bttest_a SELECT 42 FROM generate_series(1, 2000);
SELECT bt_index_check('bttest_a_idx', true);
SELECT bt_index_parent_check('bttest_a_idx', true, true);

-- normal check outside of xact for multi-column index
SELECT bt_index_check('bttest_multi_idx');
-- more expansive tests for multi-column index
SELECT bt_index_parent_check('bttest_multi_idx', true, true);

-- repeat expansive tests for index built using insertions
TRUNCATE bttest_multi;
INSERT INTO bttest_multi SELECT i, i%2  FROM generate_series(1, 100000) as i;
SELECT bt_index_parent_check('bttest_multi_idx', true, true);

--
-- Test for multilevel page deletion/downlink present checks, and rootdescend
-- checks
--
INSERT INTO delete_test_table SELECT i, 1, 2, 3 FROM generate_series(1,80000) i;
ALTER TABLE delete_test_table ADD PRIMARY KEY (a,b,c,d);
-- Delete most entries, and vacuum, deleting internal pages and creating "fast
-- root"
DELETE FROM delete_test_table WHERE a < 79990;
VACUUM delete_test_table;
SELECT bt_index_parent_check('delete_test_table_pkey', true);
SELECT bt_index_parent_check('delete_test_table_pkey', true, true);

--
-- BUG #15597: must not assume consistent input toasting state when forming
-- tuple.  Bloom filter must fingerprint normalized index tuple representation.
--
CREATE TABLE toast_bug(buggy text);
ALTER TABLE toast_bug ALTER COLUMN buggy SET STORAGE extended;
CREATE INDEX toasty ON toast_bug(buggy);

-- pg_attribute entry for toasty.buggy (the index) will have plain storage:
UPDATE pg_attribute SET attstorage = 'p'
WHERE attrelid = 'toasty'::regclass AND attname = 'buggy';

-- Whereas pg_attribute entry for toast_bug.buggy (the table) still has extended storage:
SELECT attstorage FROM pg_attribute
WHERE attrelid = 'toast_bug'::regclass AND attname = 'buggy';

-- Insert compressible heap tuple (comfortably exceeds TOAST_TUPLE_THRESHOLD):
INSERT INTO toast_bug SELECT repeat('a', 2200);
-- Should not get false positive report of corruption:
SELECT bt_index_check('toasty', true);

--
-- Check that index expressions and predicates are run as the table's owner
--
TRUNCATE bttest_a;
INSERT INTO bttest_a SELECT * FROM generate_series(1, 1000);
ALTER TABLE bttest_a OWNER TO regress_bttest_role;
-- A dummy index function checking current_user
CREATE FUNCTION ifun(int8) RETURNS int8 AS $$
BEGIN
	IF current_user <> 'regress_bttest_role' THEN
		RAISE EXCEPTION 'ifun(%) called by %', $1, current_user;
	END IF;
	RETURN $1;
END;
$$ LANGUAGE plpgsql IMMUTABLE;

CREATE INDEX bttest_a_expr_idx ON bttest_a ((ifun(id) + ifun(0)))
	WHERE ifun(id + 10) > ifun(10);

SELECT bt_index_check('bttest_a_expr_idx', true);
SELECT bt_index_parent_check('bttest_a_expr_idx', true);

-- UNIQUE constraint check
SELECT bt_index_check('bttest_a_idx', heapallindexed => true, checkunique => true);
SELECT bt_index_check('bttest_b_idx', heapallindexed => false, checkunique => true);
SELECT bt_index_parent_check('bttest_a_idx', heapallindexed => true, rootdescend => true, checkunique => true);
SELECT bt_index_parent_check('bttest_b_idx', heapallindexed => true, rootdescend => false, checkunique => true);

-- Check that null values in an unique index are not treated as equal
CREATE TABLE bttest_unique_nulls (a serial, b int, c int UNIQUE);
INSERT INTO bttest_unique_nulls VALUES (generate_series(1, 10000), 2, default);
SELECT bt_index_check('bttest_unique_nulls_c_key', heapallindexed => true, checkunique => true);
CREATE INDEX on bttest_unique_nulls (b,c);
SELECT bt_index_check('bttest_unique_nulls_b_c_idx', heapallindexed => true, checkunique => true);

-- Uniqueness violation is reported, but dead duplicates are not
CREATE TABLE bttest_dups(id int);
INSERT INTO bttest_dups SELECT i % 100 FROM generate_series(1, 300) i;
CREATE INDEX bttest_dups_idx ON bttest_dups(id);
UPDATE pg_index SET indisunique = true WHERE indexrelid = 'bttest_dups_idx'::regclass;
-- DETAIL contains a page LSN, which is not stable
\set VERBOSITY terse
SELECT bt_index_check('bttest_dups_idx', true, true);
\set VERBOSITY default
DELETE FROM bttest_dups WHERE ctid NOT IN (SELECT min(ctid) FROM bttest_dups GROUP BY id);
SELECT bt_index_check('bttest_dups_idx', true, true);

-- Check support of both 1B and 4B header sizes of short varlena datum
CREATE TABLE varlena_bug (v text);
ALTER TABLE varlena_bug ALTER column v SET storage plain;
INSERT INTO varlena_bug VALUES ('x');
COPY varlena_bug from stdin;
x
\.
CREATE INDEX varlena_bug_idx on varlena_bug(v);
SELECT bt_index_check('varlena_bug_idx', true);

-- Also check that we compress varlena values, which were previously stored
-- uncompressed in index.
INSERT INTO varlena_bug VALUES (repeat('Test', 250));
ALTER TABLE varlena_bug ALTER COLUMN v SET STORAGE extended;
SELECT bt_index_check('varlena_bug_idx', true);

-- System catalog indexes use the old (!heapkeyspace) B-Tree version
SELECT bt_index_parent_check('pg_class_oid_index', true);
SELECT bt_index_parent_check('pg_class_oid_index', true, true);

-- Repeated leading keys force comparisons on the descending and nullable keys.
CREATE TABLE bttest_order (
    id int NOT NULL,
    grp int NOT NULL,
    score int,
    active boolean NOT NULL
) WITH (storage_type = astore);
INSERT INTO bttest_order
    SELECT i, i % 17, CASE WHEN i % 5 <> 0 THEN i % 31 END, i % 2 = 0
    FROM generate_series(1, 12000) i;
CREATE INDEX bttest_desc ON bttest_order (score DESC NULLS LAST);
CREATE INDEX bttest_mixed ON bttest_order
    (grp ASC, score DESC NULLS FIRST, id ASC);
SELECT bt_index_check('bttest_desc', true);
SELECT bt_index_parent_check('bttest_desc', true, true);
SELECT bt_index_check('bttest_mixed', true);
SELECT bt_index_parent_check('bttest_mixed', true, true);

-- Move entries across both ends of the NULL sort boundary after the build.
UPDATE bttest_order SET score = -id WHERE score IS NULL;
UPDATE bttest_order SET score = NULL WHERE id % 7 = 0;
SELECT count(*), count(score) FROM bttest_order;
SELECT bt_index_parent_check('bttest_desc', true, true);
SELECT bt_index_parent_check('bttest_mixed', true, true);

-- Change predicate membership independently of the indexed values.
CREATE INDEX bttest_active ON bttest_order (id) WHERE active;
CREATE INDEX bttest_expr ON bttest_order ((abs(score)), grp);
SELECT bt_index_check('bttest_active', true);
SELECT bt_index_check('bttest_expr', true);
UPDATE bttest_order SET active = true WHERE id % 4 = 1;
SELECT count(*) FROM bttest_order WHERE active;
SELECT bt_index_parent_check('bttest_active', true, true);
UPDATE bttest_order SET active = false WHERE id % 4 = 2;
SELECT count(*) FROM bttest_order WHERE active;
SELECT bt_index_parent_check('bttest_active', true, true);

-- The expression changes for existing keys and for formerly NULL keys.
UPDATE bttest_order SET score = -id - 100 WHERE id % 3 = 0;
SELECT bt_index_check('bttest_expr', true);
SELECT bt_index_parent_check('bttest_expr', true, true);
VACUUM bttest_order;
SELECT bt_index_check('bttest_active', true);
SELECT bt_index_check('bttest_expr', true);

-- Exercise the same name with a different predicate after rebuilding.
REINDEX INDEX bttest_active;
SELECT bt_index_parent_check('bttest_active', true, true);
DROP INDEX bttest_active;
CREATE INDEX bttest_active ON bttest_order (id DESC) WHERE NOT active;
SELECT count(*) FROM bttest_order WHERE NOT active;
SELECT bt_index_parent_check('bttest_active', true, true);
DROP TABLE bttest_order;

-- Identical non-NULL prefixes are legal when the last key is NULL.
CREATE TABLE bttest_versions (grp int, seq int, suffix int)
    WITH (storage_type = astore);
INSERT INTO bttest_versions
    SELECT i % 13, i % 37, i FROM generate_series(1, 10000) i;
INSERT INTO bttest_versions
    SELECT i % 13, i % 37, NULL FROM generate_series(1, 2000) i;
CREATE UNIQUE INDEX bttest_versions_idx ON bttest_versions
    (grp, seq DESC, suffix NULLS FIRST);
SELECT bt_index_check('bttest_versions_idx', true, true);
SELECT bt_index_parent_check('bttest_versions_idx', true, true, true);

-- Reusing an aborted key must not look like a live duplicate.
BEGIN;
UPDATE bttest_versions SET suffix = -suffix WHERE suffix BETWEEN 1 AND 500;
DELETE FROM bttest_versions WHERE suffix BETWEEN 501 AND 1000;
SELECT count(*), min(suffix), sum(suffix) FROM bttest_versions;
ROLLBACK;
SELECT count(*), min(suffix), sum(suffix) FROM bttest_versions;
SELECT bt_index_check('bttest_versions_idx', true, true);
UPDATE bttest_versions SET suffix = -suffix WHERE suffix BETWEEN 1 AND 500;
DELETE FROM bttest_versions WHERE suffix BETWEEN 501 AND 1000;
SELECT count(*), min(suffix), sum(suffix) FROM bttest_versions;
SELECT bt_index_parent_check('bttest_versions_idx', true, true, true);
VACUUM bttest_versions;
SELECT bt_index_check('bttest_versions_idx', true, true);
REINDEX INDEX bttest_versions_idx;
SELECT count(*), min(suffix), sum(suffix) FROM bttest_versions;
SELECT bt_index_check('bttest_versions_idx', true, true);
SELECT bt_index_parent_check('bttest_versions_idx', true, true, true);
DROP TABLE bttest_versions;

-- cleanup
DROP TABLE bttest_a;
DROP TABLE bttest_b;
DROP TABLE bttest_multi;
DROP TABLE delete_test_table;
DROP TABLE toast_bug;
DROP FUNCTION ifun(int8);
DROP TABLE bttest_unique_nulls;
DROP TABLE bttest_dups;
DROP OWNED BY regress_bttest_role; -- permissions
DROP ROLE regress_bttest_role;
DROP TABLE varlena_bug;
