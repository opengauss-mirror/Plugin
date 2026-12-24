# address_standardizer

## Overview

address_standardizer parses addresses into structured fields and standardizes them using lexicons, place-name tables, and rule tables. Version 3.3.7 works with address_standardizer_data_us or user-maintained rules and does not require PostGIS.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Does not geocode, return coordinates, or verify that an address exists.
- The included US lexicons and rules do not model Chinese provinces, cities, districts, and streets. Chinese address standardization is not provided in this port.
- Callers need function and schema usage privileges plus SELECT on lexicon, place-name, and rule tables.
- In A mode, preserve empty strings before use by adding accept_empty_str to behavior_compat_options while retaining existing options.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

Before building `address_standardizer` on openEuler, run the following command as root to install the PCRE2 development files for the 8-bit library.

```bash
yum install -y pcre2-devel
```

The server running `address_standardizer` requires `libpcre2-8.so.0`, which the `pcre2` package provides.

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/address_standardizer` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/address_standardizer all install
```

This command installs files for both the main and US-data extensions; create each required extension separately. See [address_standardizer_data_us](address_standardizer_data_us.md) for US rules.

Run the following statements in the target database:

```sql
CREATE EXTENSION address_standardizer;
```

## Interface Reference

### Address Parsing

```sql
parse_address(address text)
```

Returns num, street, street2, address1, city, state, zip, zipplus, and country. It parses a complete address string without rewriting it according to user-supplied standardization lexicons.

### Address Standardization

```sql
standardize_address(lextab text, gaztab text, rultab text, address text)
standardize_address(lextab text, gaztab text, rultab text, micro text, macro text)
```

| Option | Description |
|---|---|
| lextab | General vocabulary/abbreviation lexicon table name; schema.table is allowed |
| gaztab | Place-name lexicon table name |
| rultab | Standardization rule table name |
| address | Complete address |
| micro | Local address, such as house number and street |
| macro | Regional address, such as city, state, and postal code |

Both overloads return stdaddr. Its 16 fields are building, house_num, predir, qual, pretype, name, suftype, sufdir, ruralroute, extra, city, state, country, postcode, box, and unit. Missing address components can be NULL.

Rules are read from database tables, with caching and custom-lexicon support. An unrecognized address must not be treated as having passed real-world validation.

## Examples

### Parsing a Complete Address

```sql
SELECT * FROM parse_address('123 Main Street, Kansas City, MO 45678');
```

Inspect the parsed num, street, city, state, zip, and other fields.

### Standardizing a Complete Address

First create the matching [US-data extension](address_standardizer_data_us.md):

```sql
CREATE EXTENSION address_standardizer_data_us;
SELECT * FROM standardize_address('us_lex', 'us_gaz', 'us_rules',
    '123 Main Street, Kansas City, MO 45678');
```

### Passing Local and Regional Address Parts Separately

```sql
SELECT house_num, name, suftype, city, state, postcode
FROM standardize_address('us_lex', 'us_gaz', 'us_rules',
    '123 Main Street', 'Kansas City, MO 45678');
-- 123 | MAIN | STREET | KANSAS CITY | MISSOURI | 45678
```

### Using Custom Lexicons

Copy the lexicons and rules into separate tables, add a demonstration abbreviation, and call the same interface:

```sql
CREATE TABLE address_example_lex AS SELECT * FROM us_lex;
CREATE TABLE address_example_gaz AS SELECT * FROM us_gaz;
CREATE TABLE address_example_rules AS SELECT * FROM us_rules;
INSERT INTO address_example_lex(seq, word, stdword, token, is_custom)
SELECT 1, 'EXAMPLERD', 'ROAD', token, true
FROM us_lex WHERE word = 'RD' ORDER BY seq LIMIT 1;
SELECT * FROM standardize_address('address_example_lex', 'address_example_gaz',
    'address_example_rules', '123 Main EXAMPLERD', 'Kansas City, MO 45678');
DROP TABLE address_example_lex, address_example_gaz, address_example_rules;
```

If data is installed in a custom schema, qualify table names as schema.table, for example address_data.us_lex.

## Removing the Extension

```sql
DROP EXTENSION address_standardizer;
```
