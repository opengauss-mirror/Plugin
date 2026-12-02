--
-- Segment-page storage and page compression
--
CREATE TABLE storage_segment (id int, v text) WITH (segment = on);
INSERT INTO storage_segment SELECT g, repeat(md5(g::text), g % 20 + 1) FROM generate_series(1, 2000) g;
CREATE UNIQUE INDEX storage_segment_idx ON storage_segment (id);
UPDATE storage_segment SET v = v || 'x' WHERE id % 5 = 0;
DELETE FROM storage_segment WHERE id % 7 = 0;
SELECT bt_index_check('storage_segment_idx', true, true);
SELECT bt_index_parent_check('storage_segment_idx', true, true, true);
SELECT * FROM verify_heapam('storage_segment', check_toast := true);

CREATE TABLE storage_compress (id int, v text) WITH (compresstype = 2, compress_chunk_size = 512);
INSERT INTO storage_compress SELECT g, repeat(md5(g::text), g % 20 + 1) FROM generate_series(1, 2000) g;
CREATE UNIQUE INDEX storage_compress_idx ON storage_compress (id) WITH (compresstype = 2);
UPDATE storage_compress SET v = v || 'x' WHERE id % 5 = 0;
DELETE FROM storage_compress WHERE id % 7 = 0;
VACUUM storage_compress;
SELECT bt_index_check('storage_compress_idx', true, true);
SELECT bt_index_parent_check('storage_compress_idx', true, true, true);
SELECT * FROM verify_heapam('storage_compress', check_toast := true);

DROP TABLE storage_segment;
DROP TABLE storage_compress;
