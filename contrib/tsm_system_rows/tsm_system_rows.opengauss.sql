-- openGauss plugin-only API: the first argument supplies the table row type.
-- It is normally NULL; this function must not be declared STRICT.
CREATE FUNCTION system_rows(anyelement, bigint)
RETURNS SETOF anyelement
AS 'MODULE_PATHNAME', 'opengauss_system_rows'
LANGUAGE C VOLATILE;
COMMENT ON FUNCTION system_rows(anyelement, bigint) IS
'openGauss sampling adapter; SELECT tsm_system_rows_init() per session for TABLESAMPLE syntax; ordinary Astore tables only';

CREATE FUNCTION tsm_system_rows_init()
RETURNS void
AS 'MODULE_PATHNAME', 'opengauss_tsm_system_rows_init'
LANGUAGE C VOLATILE;
