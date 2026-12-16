\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION address_standardizer;
-- These sample addresses are also represented in the upstream parseaddress tests.
SELECT 'address.parse' AS test,
       num = '123' AND city = 'Kansas City' AND state = 'MO' AND zip = '45678' AS passed
FROM parse_address('123 Main Street, Kansas City, MO 45678');
SELECT 'address.zipplus' AS test,
       num = '123' AND zip = '45678' AND zipplus = '1234' AS passed
FROM parse_address('123 Main Street, Kansas City, MO 45678-1234');
SELECT 'address.strict' AS test, parse_address(NULL::text) IS NULL AS passed;
DROP EXTENSION "address_standardizer";
SELECT 'address_standardizer.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'address_standardizer') AS passed;
