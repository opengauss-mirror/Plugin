\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION address_standardizer;
CREATE EXTENSION address_standardizer_data_us;
SELECT 'address_us.dictionaries' AS test,
       (SELECT count(*) > 0 FROM us_lex) AND (SELECT count(*) > 0 FROM us_gaz) AND
       (SELECT count(*) > 0 FROM us_rules) AS passed;
SELECT 'address_us.standardize' AS test,
       house_num = '123' AND name = 'MAIN' AND suftype = 'STREET' AND city = 'KANSAS CITY' AND state = 'MISSOURI' AS passed
FROM standardize_address('us_lex', 'us_gaz', 'us_rules', '123 Main Street', 'Kansas City, MO 45678');
SELECT 'address_us.single_line' AS test, house_num = '1566' AND city = 'RAYNHAM' AS passed
FROM standardize_address('us_lex', 'us_gaz', 'us_rules', '1566 NEW STATE HWY, RAYNHAM, MA');
DROP EXTENSION "address_standardizer_data_us";
SELECT 'address_standardizer_data_us.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'address_standardizer_data_us') AS passed;
DROP EXTENSION address_standardizer;
