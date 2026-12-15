\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION pgcrypto;
CREATE EXTENSION pgjwt;
SELECT 'jwt.base64url' AS test, url_encode(convert_to('hello', 'UTF8')) = 'aGVsbG8' AS passed;
SELECT 'jwt.decode' AS test, convert_from(url_decode('aGVsbG8'), 'UTF8') = 'hello' AS passed;
SELECT 'jwt.verify' AS test, valid AND payload->>'sub' = '42' AS passed
FROM public.verify(sign('{"sub":"42"}'::json, 'regression-secret'), 'regression-secret');
SELECT 'jwt.wrong_secret' AS test, NOT valid AS passed
FROM public.verify(sign('{"sub":"42"}'::json, 'regression-secret'), 'wrong-secret');
SELECT 'jwt.expired' AS test, NOT valid AS passed
FROM public.verify(sign('{"exp":1}'::json, 'regression-secret'), 'regression-secret');
SELECT 'jwt.hs384' AS test, valid AS passed
FROM public.verify(sign('{"sub":"42"}'::json, 'regression-secret', 'HS384'), 'regression-secret', 'HS384');
SELECT 'jwt.hs512' AS test, valid AS passed
FROM public.verify(sign('{"sub":"42"}'::json, 'regression-secret', 'HS512'), 'regression-secret', 'HS512');
DROP EXTENSION "pgjwt";
SELECT 'pgjwt.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'pgjwt') AS passed;
DROP EXTENSION pgcrypto;
