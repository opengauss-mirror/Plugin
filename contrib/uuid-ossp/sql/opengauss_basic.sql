\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION "uuid-ossp";
SELECT 'uuid.constants' AS test,
       uuid_nil() = '00000000-0000-0000-0000-000000000000'::uuid AND
       uuid_ns_dns() = '6ba7b810-9dad-11d1-80b4-00c04fd430c8'::uuid AND
       uuid_ns_url() = '6ba7b811-9dad-11d1-80b4-00c04fd430c8'::uuid AND
       uuid_ns_oid() = '6ba7b812-9dad-11d1-80b4-00c04fd430c8'::uuid AND
       uuid_ns_x500() = '6ba7b814-9dad-11d1-80b4-00c04fd430c8'::uuid AS passed;
SELECT 'uuid.v1' AS test, substr(uuid_generate_v1()::text, 15, 1) = '1' AS passed;
SELECT 'uuid.v1mc' AS test, substr(uuid_generate_v1mc()::text, 15, 1) = '1' AS passed;
-- RFC name-based examples also exercised by the PostgreSQL upstream tests.
SELECT 'uuid.v3' AS test,
       uuid_generate_v3(uuid_ns_dns(), 'www.widgets.com') = '3d813cbb-47fb-32ba-91df-831e1593ac29'::uuid AS passed;
SELECT 'uuid.v5' AS test,
       uuid_generate_v5(uuid_ns_dns(), 'www.widgets.com') = '21f7f8de-8051-5b89-8680-0195ef798b6a'::uuid AS passed;
SELECT 'uuid.v4' AS test,
       count(DISTINCT u) = 20 AND bool_and(substr(u::text, 15, 1) = '4') AS passed
FROM (SELECT uuid_generate_v4() AS u FROM generate_series(1, 20)) s;
CREATE TABLE og_uuid_basic(id uuid DEFAULT uuid_generate_v4()) WITH (storage_type=astore);
INSERT INTO og_uuid_basic DEFAULT VALUES;
INSERT INTO og_uuid_basic DEFAULT VALUES;
SELECT 'uuid.default' AS test, count(DISTINCT id) = 2 AS passed FROM og_uuid_basic;
DROP TABLE og_uuid_basic;
DROP EXTENSION "uuid-ossp";
SELECT 'uuid-ossp.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'uuid-ossp') AS passed;
