\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION pg_net;
SELECT net.wait_until_running();
SELECT net.check_worker_is_up();
CREATE TEMP TABLE og_net_ids(kind text, id bigint);
INSERT INTO og_net_ids VALUES ('get', net.http_get('http://127.0.0.1:18088/echo'));
INSERT INTO og_net_ids VALUES ('post', net.http_post('http://127.0.0.1:18088/echo', body := '{"id":42}'::jsonb));
INSERT INTO og_net_ids VALUES ('delete', net.http_delete('http://127.0.0.1:18088/echo'));
CREATE FUNCTION og_net_wait() RETURNS boolean LANGUAGE plpgsql AS $$
BEGIN
    FOR i IN 1..150 LOOP
        IF (SELECT count(*) FROM net._http_response WHERE id IN (SELECT id FROM og_net_ids)) = 3 THEN
            RETURN true;
        END IF;
        PERFORM pg_sleep(0.1);
    END LOOP;
    RETURN false;
END;
$$;
SELECT 'net.completed' AS test, og_net_wait() AS passed;
SELECT 'net.methods' AS test,
       count(*) = 3 AND bool_and(r.status_code = 200 AND r.error_msg IS NULL AND
                                r.content::jsonb->>'method' = upper(i.kind)) AS passed
FROM og_net_ids i JOIN net._http_response r ON r.id = i.id;
SELECT 'net.post_body' AS test, (r.content::jsonb->>'body')::jsonb = '{"id":42}'::jsonb AS passed
FROM og_net_ids i JOIN net._http_response r ON r.id = i.id WHERE i.kind = 'post';
SELECT 'net.collect' AS test, (net.http_collect_response(id)).status::text = 'SUCCESS' AS passed
FROM og_net_ids WHERE kind = 'get';
SELECT 'net.urlencode' AS test, net._urlencode_string('a b+') = 'a%20b%2B' AS passed;
DROP FUNCTION og_net_wait();
DROP TABLE og_net_ids;
DROP EXTENSION "pg_net";
SELECT 'pg_net.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'pg_net') AS passed;
