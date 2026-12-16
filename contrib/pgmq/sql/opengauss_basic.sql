\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION pgmq;
SELECT pgmq.create('og_basic_queue');
SELECT 'pgmq.send' AS test, msg_id = 1 AS passed
FROM pgmq.send('og_basic_queue', '{"id":42}'::jsonb, '{"source":"regression"}'::jsonb) msg_id;
SELECT 'pgmq.read' AS test,
       msg_id = 1 AND read_ct = 1 AND message = '{"id":42}'::jsonb AND
       headers = '{"source":"regression"}'::jsonb AS passed FROM pgmq.read('og_basic_queue', 30, 1);
SELECT 'pgmq.invisible' AS test, count(*) = 0 AS passed FROM pgmq.read('og_basic_queue', 30, 1);
SELECT 'pgmq.archive' AS test, pgmq.archive('og_basic_queue', 1::bigint) AS passed;
SELECT 'pgmq.archived' AS test, count(*) = 1 AND bool_and(message = '{"id":42}'::jsonb) AS passed
FROM pgmq.a_og_basic_queue;
SELECT 'pgmq.metrics' AS test,
       queue_length = 0 AND total_messages = 1 AS passed FROM pgmq.metrics('og_basic_queue');
SELECT 'pgmq.send_again' AS test, msg_id = 2 AS passed
FROM pgmq.send('og_basic_queue', '{"id":43}'::jsonb) msg_id;
SELECT 'pgmq.delete' AS test, pgmq.delete('og_basic_queue', 2::bigint) AS passed;
SELECT 'pgmq.drop_queue' AS test, pgmq.drop_queue('og_basic_queue') AS passed;
DROP EXTENSION "pgmq";
SELECT 'pgmq.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'pgmq') AS passed;
