\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION http;
SELECT 'http.urlencode' AS test, urlencode('a b+中'::varchar) = 'a+b%2B%E4%B8%AD' AS passed;
SELECT 'http.binary' AS test,
       encode(text_to_bytea(bytea_to_text(decode('0001ff', 'hex'))), 'hex') = '0001ff' AS passed;
-- The test runner starts a loopback HTTP fixture on port 18088.
SELECT 'http.get' AS test,
       status = 200 AND content::jsonb->>'method' = 'GET' AS passed FROM http_get('http://127.0.0.1:18088/echo');
SELECT 'http.post' AS test,
       status = 200 AND content::jsonb->>'body' = 'hello' AS passed
FROM http_post('http://127.0.0.1:18088/echo', 'hello', 'text/plain');
SELECT 'http.headers' AS test,
       status = 200 AND content::jsonb->'headers'->>'X-Test' = 'regression' AS passed
FROM http(('GET', 'http://127.0.0.1:18088/echo', ARRAY[http_header('X-Test', 'regression')], NULL, NULL)::http_request);
SELECT 'http.curlopt' AS test, http_set_curlopt('CURLOPT_TIMEOUT_MS', '2000') AS passed;
SELECT 'http.curlopt_list' AS test,
       count(*) = 1 AS passed FROM http_list_curlopt() WHERE curlopt = 'CURLOPT_TIMEOUT_MS' AND value = '2000';
SELECT http_reset_curlopt();
SELECT 'http.curlopt_reset' AS test, count(*) = 0 AS passed FROM http_list_curlopt();
DROP EXTENSION "http";
SELECT 'http.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'http') AS passed;
