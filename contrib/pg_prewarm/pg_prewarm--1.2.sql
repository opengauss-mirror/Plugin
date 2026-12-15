-- openGauss manual-prewarm subset of PostgreSQL pg_prewarm 1.2.
-- autoprewarm workers and their SQL functions are not installed by this port.
CREATE FUNCTION pg_prewarm(regclass,
                          mode text DEFAULT 'buffer',
                          fork text DEFAULT 'main',
                          first_block int8 DEFAULT NULL,
                          last_block int8 DEFAULT NULL)
RETURNS int8
AS 'MODULE_PATHNAME', 'pg_prewarm'
LANGUAGE C VOLATILE;
