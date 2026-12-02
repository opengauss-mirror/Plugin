--
-- Corruption that can be produced from SQL, without editing pages
--

--
-- B-Tree item order: the opclass comparator is reversed after the index
-- has been built
--
CREATE FUNCTION corrupt_int4_cmp(int4, int4) RETURNS int4 AS $$
BEGIN
	RETURN btint4cmp($1, $2);
END;
$$ LANGUAGE plpgsql IMMUTABLE STRICT;
CREATE OPERATOR CLASS corrupt_int4_ops FOR TYPE int4 USING btree AS
	OPERATOR 1 <, OPERATOR 2 <=, OPERATOR 3 =, OPERATOR 4 >=, OPERATOR 5 >,
	FUNCTION 1 corrupt_int4_cmp(int4, int4);
CREATE TABLE corrupt_order (a int4);
INSERT INTO corrupt_order SELECT g FROM generate_series(1, 3000) g;
CREATE INDEX corrupt_order_idx ON corrupt_order (a corrupt_int4_ops);
SELECT bt_index_check('corrupt_order_idx');
SELECT bt_index_parent_check('corrupt_order_idx');

CREATE OR REPLACE FUNCTION corrupt_int4_cmp(int4, int4) RETURNS int4 AS $$
BEGIN
	RETURN btint4cmp($2, $1);
END;
$$ LANGUAGE plpgsql IMMUTABLE STRICT;
-- DETAIL contains block numbers and a page LSN, which are not stable
\set VERBOSITY terse
SELECT bt_index_check('corrupt_order_idx');
SELECT bt_index_parent_check('corrupt_order_idx');
\set VERBOSITY default

--
-- heapallindexed: the predicate of a partial index and the expression of
-- an expression index are changed after the index has been built, so heap
-- tuples no longer have matching index tuples
--
CREATE FUNCTION corrupt_pred(int4) RETURNS bool AS $$
BEGIN
	RETURN $1 % 2 = 0;
END;
$$ LANGUAGE plpgsql IMMUTABLE STRICT;
CREATE FUNCTION corrupt_expr(int4) RETURNS int4 AS $$
BEGIN
	RETURN $1;
END;
$$ LANGUAGE plpgsql IMMUTABLE STRICT;
CREATE TABLE corrupt_missing (a int4);
INSERT INTO corrupt_missing SELECT g FROM generate_series(1, 1000) g;
CREATE INDEX corrupt_partial_idx ON corrupt_missing (a) WHERE corrupt_pred(a);
CREATE INDEX corrupt_expr_idx ON corrupt_missing (corrupt_expr(a));
SELECT bt_index_check('corrupt_partial_idx', true);
SELECT bt_index_check('corrupt_expr_idx', true);

CREATE OR REPLACE FUNCTION corrupt_pred(int4) RETURNS bool AS $$
BEGIN
	RETURN true;
END;
$$ LANGUAGE plpgsql IMMUTABLE STRICT;
CREATE OR REPLACE FUNCTION corrupt_expr(int4) RETURNS int4 AS $$
BEGIN
	RETURN $1 + 100000;
END;
$$ LANGUAGE plpgsql IMMUTABLE STRICT;
-- the relcache entries of the indexes still hold the old expressions
\c
SELECT bt_index_check('corrupt_partial_idx', true);
SELECT bt_index_parent_check('corrupt_partial_idx', true);
SELECT bt_index_check('corrupt_expr_idx', true);
SELECT bt_index_parent_check('corrupt_expr_idx', true);

--
-- verify_heapam: relfrozenxid64 is moved past the xmin of existing tuples
--
CREATE TABLE corrupt_heap (a int);
INSERT INTO corrupt_heap SELECT g FROM generate_series(1, 5) g;
SELECT * FROM verify_heapam('corrupt_heap');
UPDATE pg_class SET relfrozenxid64 = (SELECT txid_current()::text::xid)
WHERE oid = 'corrupt_heap'::regclass;
-- transaction IDs are not stable
SELECT blkno, offnum, attnum, regexp_replace(msg, '[0-9]+', 'N', 'g') AS msg
FROM verify_heapam('corrupt_heap') ORDER BY blkno, offnum;
SELECT blkno, offnum, attnum, regexp_replace(msg, '[0-9]+', 'N', 'g') AS msg
FROM verify_heapam('corrupt_heap', on_error_stop := true) ORDER BY blkno, offnum;

-- cleanup
DROP TABLE corrupt_order;
DROP TABLE corrupt_missing;
DROP TABLE corrupt_heap;
DROP OPERATOR CLASS corrupt_int4_ops USING btree;
DROP FUNCTION corrupt_int4_cmp(int4, int4);
DROP FUNCTION corrupt_pred(int4);
DROP FUNCTION corrupt_expr(int4);
