\pset format unaligned
-- MySQL escapes a backtick within a quoted identifier by doubling it.
SELECT 1 AS `og39``tag`, 2 AS `og39``first``last`;
SELECT 3 AS ```prefix`, 4 AS `suffix```, 5 AS ````, 6 AS `a````b`;
CREATE SCHEMA `og39``ns`;
USE `og39``ns`;
SELECT current_schema();
USE public;
DROP SCHEMA `og39``ns`;
