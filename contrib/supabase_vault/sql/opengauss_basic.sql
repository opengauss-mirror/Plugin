\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION supabase_vault;
SELECT 'vault.create' AS test, vault.create_secret('original secret', 'og_basic_secret', 'regression') IS NOT NULL AS passed;
SELECT 'vault.encrypted' AS test,
       count(*) = 1 AND bool_and(secret <> 'original secret') AS passed FROM vault.secrets WHERE name = 'og_basic_secret';
SELECT 'vault.decrypt' AS test,
       count(*) = 1 AND bool_and(decrypted_secret = 'original secret') AS passed
FROM vault.decrypted_secrets WHERE name = 'og_basic_secret';
SELECT vault.update_secret(id, new_secret := 'updated secret') FROM vault.secrets WHERE name = 'og_basic_secret';
SELECT 'vault.update' AS test,
       count(*) = 1 AND bool_and(decrypted_secret = 'updated secret') AS passed
FROM vault.decrypted_secrets WHERE name = 'og_basic_secret';
DELETE FROM vault.secrets WHERE name = 'og_basic_secret';
SELECT 'vault.delete' AS test, count(*) = 0 AS passed FROM vault.decrypted_secrets;
DROP EXTENSION "supabase_vault";
SELECT 'supabase_vault.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'supabase_vault') AS passed;
