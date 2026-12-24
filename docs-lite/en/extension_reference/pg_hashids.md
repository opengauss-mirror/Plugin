# pg_hashids

## Overview

pg_hashids encodes nonnegative integers or integer arrays as short strings and decodes them back. Version 1.3 can expose order or resource identifiers with configurable salt, minimum length, and alphabet.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Inputs are nonnegative bigint values; integer arrays cannot contain NULL elements.
- Decoding requires the same salt, minimum length, and alphabet used for encoding.
- A custom alphabet must contain at least 16 distinct characters and no whitespace.
- id_decode_once is for a single encoded number. Use id_decode to recover multiple numbers as an array.
- The legacy hash_decode interface returns integer and cannot represent the full bigint range.
- Encoding is reversible and provides neither cryptographic encryption nor access control.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/pg_hashids` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/pg_hashids all install
```

Run the following statements in the target database:

```sql
CREATE EXTENSION pg_hashids;
```

## Function Reference

| Function | Return Type | Description |
|---|---|---|
| `id_encode(number bigint[, salt text, min_length integer, alphabet text])` | text | Encodes one integer as a string |
| `id_encode(numbers bigint[][, salt text, min_length integer, alphabet text])` | text | Encodes multiple integers together as one string |
| `id_decode(code text[, salt text, min_length integer, alphabet text])` | bigint[] | Decodes an integer array in its original order |
| `id_decode_once(code text[, salt text, min_length integer, alphabet text])` | bigint | Decodes an encoding containing one integer |
| `hash_encode(number bigint[, salt text, min_length integer])` | text | Retained legacy encoding name |
| `hash_decode(code text, salt text, min_length integer)` | integer | Retained legacy decoding name; all three arguments are required |

Square brackets indicate trailing arguments that overloads allow you to omit. salt changes the encoding and defaults to no salt. min_length is a nonnegative lower bound on output length and defaults to 0. alphabet selects the character set and defaults to letters and digits. Minimum length does not truncate encodings; results can grow with input values.

## Examples

### Encoding One Identifier

```sql
SELECT id_encode(1001::bigint);
-- Expected: jNl

SELECT id_encode(1234567::bigint, 'This is my salt');
-- Expected: Pdzxp

SELECT id_encode(1234567::bigint, 'This is my salt', 10);
-- Expected: PlRPdzxpR7

SELECT id_encode(1234567::bigint, 'This is my salt', 10,
                 'abcdefghijABCDxFGHIJ1234567890');
-- Expected: 3GJ956J9B9
```

### Decoding to an Array

id_decode returns bigint[] even when the original input contains only one identifier.

```sql
SELECT id_decode('jNl');
-- Expected: {1001}

SELECT id_decode('Pdzxp', 'This is my salt');
-- Expected: {1234567}

SELECT id_decode('PlRPdzxpR7', 'This is my salt', 10);
-- Expected: {1234567}

SELECT id_decode('3GJ956J9B9', 'This is my salt', 10,
                 'abcdefghijABCDxFGHIJ1234567890');
-- Expected: {1234567}
```

### Decoding One Identifier

```sql
SELECT id_decode_once('jNl');
-- Expected: 1001

SELECT id_decode_once('Pdzxp', 'This is my salt');
-- Expected: 1234567

SELECT id_decode_once('PlRPdzxpR7', 'This is my salt', 10);
-- Expected: 1234567

SELECT id_decode_once('3GJ956J9B9', 'This is my salt', 10,
                      'abcdefghijABCDxFGHIJ1234567890');
-- Expected: 1234567
```

### Encoding and Recovering Multiple Identifiers

```sql
SELECT id_decode(id_encode(ARRAY[1001, 1002, 1003]::bigint[]));
-- Expected: {1001,1002,1003}

SELECT id_decode(
    id_encode(ARRAY[1001, 1002, 1003]::bigint[], 'order-salt'),
    'order-salt');
-- Expected: {1001,1002,1003}

SELECT id_decode(
    id_encode(ARRAY[1001, 1002, 1003]::bigint[], 'order-salt', 16),
    'order-salt', 16);
-- Expected: {1001,1002,1003}

SELECT id_decode(
    id_encode(ARRAY[1001, 1002, 1003]::bigint[], 'order-salt', 16,
              'abcdefghijABCDxFGHIJ1234567890'),
    'order-salt', 16, 'abcdefghijABCDxFGHIJ1234567890');
-- Expected: {1001,1002,1003}
```

### Legacy Interface Names

```sql
SELECT hash_encode(1001::bigint);
-- Expected: jNl

SELECT hash_encode(1234567::bigint, 'This is my salt');
-- Expected: Pdzxp

SELECT hash_encode(1234567::bigint, 'This is my salt', 10);
-- Expected: PlRPdzxpR7

SELECT hash_decode('PlRPdzxpR7', 'This is my salt', 10);
-- Expected: 1234567
```

## Removing the Extension

```sql
DROP EXTENSION pg_hashids;
```
