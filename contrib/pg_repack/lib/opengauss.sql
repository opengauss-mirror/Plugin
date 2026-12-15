-- openGauss storage validation; the client checks before installing triggers.
CREATE FUNCTION repack.check_table(oid) RETURNS void AS
'MODULE_PATHNAME', 'repack_check_table'
LANGUAGE C VOLATILE STRICT;

-- Administrative operations must not be callable directly by application roles.
REVOKE ALL ON ALL FUNCTIONS IN SCHEMA repack FROM PUBLIC;
