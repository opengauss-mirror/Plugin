\set ON_ERROR_STOP on
\set QUIET 1
\pset format unaligned
\pset tuples_only on
SET client_min_messages = warning;
CREATE EXTENSION pg_cron;
CREATE TABLE og_cron_basic(id integer) WITH (storage_type=astore);
SELECT 'cron.schedule' AS test,
       cron.schedule('og_basic_job', '1 second', 'INSERT INTO public.og_cron_basic VALUES (1)') > 0 AS passed;
SELECT 'cron.metadata' AS test,
       count(*) = 1 AND bool_and(active) AS passed FROM cron.job WHERE jobname = 'og_basic_job';
SELECT cron.alter_job(jobid, active := false) FROM cron.job WHERE jobname = 'og_basic_job';
SELECT 'cron.pause' AS test, NOT active AS passed FROM cron.job WHERE jobname = 'og_basic_job';
SELECT cron.alter_job(jobid, active := true) FROM cron.job WHERE jobname = 'og_basic_job';
CREATE FUNCTION og_cron_wait() RETURNS boolean LANGUAGE plpgsql AS $$
BEGIN
    FOR i IN 1..150 LOOP
        IF EXISTS (SELECT 1 FROM og_cron_basic) THEN RETURN true; END IF;
        PERFORM pg_sleep(0.1);
    END LOOP;
    RETURN false;
END;
$$;
SELECT 'cron.executed' AS test, og_cron_wait() AS passed;
SELECT 'cron.unschedule' AS test, cron.unschedule('og_basic_job') AS passed;
SELECT 'cron.removed' AS test, count(*) = 0 AS passed FROM cron.job WHERE jobname = 'og_basic_job';
DROP FUNCTION og_cron_wait();
DROP TABLE og_cron_basic;
DROP EXTENSION "pg_cron";
SELECT 'pg_cron.drop' AS test,
       NOT EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'pg_cron') AS passed;
