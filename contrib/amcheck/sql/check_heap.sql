CREATE TABLE heaptest (a integer, b text);
REVOKE ALL ON heaptest FROM PUBLIC;

-- Check that invalid skip option is rejected
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'rope');

-- Check specifying invalid block ranges when verifying an empty table
SELECT * FROM verify_heapam(relation := 'heaptest', startblock := 0, endblock := 0);
SELECT * FROM verify_heapam(relation := 'heaptest', startblock := 5, endblock := 8);

-- Check that valid options are not rejected nor corruption reported
-- for an empty table, and that skip enum-like parameter is case-insensitive
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'none');
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'all-frozen');
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'all-visible');
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'None');
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'All-Frozen');
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'All-Visible');
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'NONE');
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'ALL-FROZEN');
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'ALL-VISIBLE');

-- Add some data so subsequent tests are not entirely trivial
INSERT INTO heaptest (a, b)
	(SELECT gs, repeat('x', gs)
		FROM generate_series(1,50) gs);

-- Check that valid options are not rejected nor corruption reported
-- for a non-empty table
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'none');
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'all-frozen');
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'all-visible');
SELECT * FROM verify_heapam(relation := 'heaptest', startblock := 0, endblock := 0);

CREATE ROLE regress_heaptest_role PASSWORD 'Gauss@123';

-- verify permissions are checked (error due to function not callable)
SET ROLE regress_heaptest_role PASSWORD 'Gauss@123';
SELECT * FROM verify_heapam(relation := 'heaptest');
RESET ROLE;

GRANT EXECUTE ON FUNCTION verify_heapam(regclass, boolean, boolean, text, bigint, bigint) TO regress_heaptest_role;

-- verify permissions are now sufficient
SET ROLE regress_heaptest_role PASSWORD 'Gauss@123';
SELECT * FROM verify_heapam(relation := 'heaptest');
RESET ROLE;

-- Check specifying invalid block ranges when verifying a non-empty table.
SELECT * FROM verify_heapam(relation := 'heaptest', startblock := 0, endblock := 10000);
SELECT * FROM verify_heapam(relation := 'heaptest', startblock := 10000, endblock := 11000);

-- Updated, deleted and HOT-updated tuples, TOAST values
UPDATE heaptest SET b = b || 'y' WHERE a % 3 = 0;
DELETE FROM heaptest WHERE a % 7 = 0;
INSERT INTO heaptest SELECT 1000 + gs, repeat(md5(gs::text), 300) FROM generate_series(1, 5) gs;
SELECT * FROM verify_heapam(relation := 'heaptest', check_toast := true);
VACUUM heaptest;
SELECT * FROM verify_heapam(relation := 'heaptest', check_toast := true);

-- Vacuum freeze to change the xids encountered in subsequent tests
VACUUM FREEZE heaptest;

-- Check that valid options are not rejected nor corruption reported
-- for a non-empty frozen table
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'none');
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'all-frozen');
SELECT * FROM verify_heapam(relation := 'heaptest', skip := 'all-visible');
SELECT * FROM verify_heapam(relation := 'heaptest', startblock := 0, endblock := 0);
SELECT * FROM verify_heapam(relation := 'heaptest', check_toast := true);

-- HOT updates whose xmax is a multixact (row locked, then updated by a
-- subtransaction or vice versa) must not be reported as broken chains
CREATE TABLE heaptest_mxact (id int PRIMARY KEY, v int) WITH (fillfactor = 50);
INSERT INTO heaptest_mxact VALUES (1, 0), (2, 0), (3, 0);
BEGIN;
SELECT id FROM heaptest_mxact WHERE id = 1 FOR KEY SHARE;
SAVEPOINT s1;
UPDATE heaptest_mxact SET v = v + 1 WHERE id = 1;
RELEASE SAVEPOINT s1;
COMMIT;
BEGIN;
SAVEPOINT s1;
SELECT id FROM heaptest_mxact WHERE id = 2 FOR SHARE;
RELEASE SAVEPOINT s1;
UPDATE heaptest_mxact SET v = v + 1 WHERE id = 2;
COMMIT;
BEGIN;
SELECT id FROM heaptest_mxact WHERE id = 3 FOR SHARE;
SAVEPOINT s1;
UPDATE heaptest_mxact SET v = v + 1 WHERE id = 3;
COMMIT;
SELECT * FROM verify_heapam('heaptest_mxact');
DROP TABLE heaptest_mxact;

-- System catalogs and their TOAST tables can be checked
SELECT * FROM verify_heapam('pg_class', check_toast := true);
SELECT * FROM verify_heapam('pg_proc', check_toast := true);

-- Check that partitioned tables are rejected
CREATE TABLE test_partitioned (a int, b text default repeat('x', 5000))
	PARTITION BY RANGE (a) (PARTITION p1 VALUES LESS THAN (100));
SELECT * FROM verify_heapam('test_partitioned',
							startblock := NULL,
							endblock := NULL);

-- Check that UStore and column store tables are rejected
CREATE TABLE test_ustore (a int) WITH (storage_type = ustore);
SELECT * FROM verify_heapam('test_ustore');
CREATE TABLE test_cstore (a int) WITH (orientation = column);
SELECT * FROM verify_heapam('test_cstore');

-- Check that indexes are rejected
CREATE INDEX test_index ON heaptest (a);
SELECT * FROM verify_heapam('test_index',
							startblock := NULL,
							endblock := NULL);

-- Check that views are rejected
CREATE VIEW test_view AS SELECT 1;
SELECT * FROM verify_heapam('test_view',
							startblock := NULL,
							endblock := NULL);

-- Check that sequences are rejected
CREATE SEQUENCE test_sequence;
SELECT * FROM verify_heapam('test_sequence',
							startblock := NULL,
							endblock := NULL);

-- cleanup
DROP TABLE heaptest;
DROP TABLE test_partitioned;
DROP TABLE test_ustore;
DROP TABLE test_cstore;
DROP VIEW test_view;
DROP SEQUENCE test_sequence;
DROP OWNED BY regress_heaptest_role; -- permissions
DROP ROLE regress_heaptest_role;
