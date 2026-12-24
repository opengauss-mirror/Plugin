# address_standardizer_data_us

## Overview

address_standardizer_data_us supplies US lexicons, place names, and rules for address standardization, extension version 3.3.7. It adds no functions and is normally used with [address_standardizer](address_standardizer.md).

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Supplies US address rules only, without Chinese lexicons or Chinese address standardization.
- A schema can be selected at creation, but moving the entire extension with ALTER EXTENSION SET SCHEMA is unsupported because of native sequence-migration limitations.
- Removing the extension deletes its lexicon tables and user-added rows; back up first.
- In A mode, preserve empty strings before creation/use by adding accept_empty_str to behavior_compat_options while retaining existing options.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

This SQL data extension shares its source directory with [address_standardizer](address_standardizer.md). If you have already built and installed the extensions from this directory, skip to the `CREATE EXTENSION` statement below.

Before building `address_standardizer` on openEuler, run the following command as root to install the PCRE2 development files for the 8-bit library.

```bash
yum install -y pcre2-devel
```

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/address_standardizer` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/address_standardizer all install
```

This command installs the files for both extensions. Create each required extension separately.

Run the following statements in the target database:

```sql
CREATE EXTENSION address_standardizer_data_us;
```

The control file does not force a dependency on the main extension, so the data extension can exist independently. Create address_standardizer separately when standardization is required.

## Data Objects

| Object | Description |
|---|---|
| us_lex | Vocabulary, abbreviations, standard forms, and token classes |
| us_gaz | Place names, standard forms, and token classes |
| us_rules | Token-sequence to address-field rules and priorities |
| Supporting sequences | Allocates data-row identifiers |
| is_custom | Distinguishes built-in and custom rows; built-ins are false and custom rows default to true |

Lexicons can be queried directly and extended according to existing rules. A standardization role needs SELECT on the relevant tables; rule changes also need write privileges. Extension configuration dumps include only custom rows; restoration supplies built-in rows through installation SQL to avoid duplicates.

## Examples

### Querying the Three Data Tables

```sql
SELECT seq, word, stdword, token, is_custom FROM us_lex ORDER BY id LIMIT 5;
SELECT seq, word, stdword, token, is_custom FROM us_gaz ORDER BY id LIMIT 5;
SELECT rule, is_custom FROM us_rules ORDER BY id LIMIT 5;
```

### Adding and Removing Custom Vocabulary

```sql
INSERT INTO us_lex(seq, word, stdword, token)
SELECT 1, 'EXAMPLERD', 'ROAD', token
FROM us_lex WHERE word = 'RD' ORDER BY seq LIMIT 1;
SELECT word, stdword, is_custom FROM us_lex WHERE word = 'EXAMPLERD';
DELETE FROM us_lex WHERE word = 'EXAMPLERD' AND is_custom;
```

If id is omitted, its sequence supplies a value. Omitted is_custom defaults to true. Custom place names and rules use the same is_custom marker.

### Custom Place-Name and Rule Templates

```sql
BEGIN;
INSERT INTO us_gaz(seq, word, stdword, token)
SELECT 1, 'EXAMPLETOWN', 'EXAMPLE CITY', token FROM us_gaz ORDER BY id LIMIT 1;
INSERT INTO us_rules(rule) SELECT rule FROM us_rules ORDER BY id LIMIT 1;
SELECT word, stdword, is_custom FROM us_gaz WHERE word = 'EXAMPLETOWN';
SELECT rule, is_custom FROM us_rules WHERE is_custom;
ROLLBACK;
```

Existing rules are copied here as editing templates; rollback removes these demonstration changes. Actual rules must follow token sequences and priorities.

### Standardization with the Main Extension

```sql
CREATE EXTENSION address_standardizer;
SELECT house_num, name, city, state
FROM standardize_address('us_lex', 'us_gaz', 'us_rules',
    '123 Main Street', 'Kansas City, MO 45678');
```

### Selecting an Installation Schema

Run the following in a database where this data extension has not yet been created, as an alternative to default-schema installation:

```sql
CREATE SCHEMA address_data;
CREATE EXTENSION address_standardizer_data_us WITH SCHEMA address_data;
SELECT * FROM standardize_address('address_data.us_lex', 'address_data.us_gaz',
    'address_data.us_rules', '123 Main Street', 'Kansas City, MO 45678');
```

### Exporting Custom Data

```bash
gs_dump -h 127.0.0.1 -p 5432 -U dbadmin \
  --include-extensions -F c -f address-example.dump exampledb
```

Replace connection details as appropriate. Installation scripts supply built-in data; configuration dumps contain only custom rows with is_custom=true.

## Removing the Extension

```sql
DROP EXTENSION address_standardizer_data_us;
```
