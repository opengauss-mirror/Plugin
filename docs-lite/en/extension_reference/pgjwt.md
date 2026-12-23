# pgjwt

## Overview

pgjwt creates and verifies JSON Web Tokens in SQL, extension version 0.2.0. It supports HS256, HS384, and HS512 and depends on pgcrypto HMAC functions.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- JWT payloads can be decoded and read; signatures do not encrypt the body. Asymmetric algorithms such as RSA/ECDSA are unsupported.
- pgcrypto and pgjwt must be in the same schema. A schema can be selected at creation, but SET SCHEMA afterward is unsupported.
- VERIFY is an openGauss keyword; qualify the function with its schema or use double quotes.
- verify checks signatures and applicable nbf/exp claims, not application issuer, audience, or business authorization rules.
- Missing or nonnumeric nbf/exp values are treated as unbounded. Applications requiring strict formats must validate them separately.
- A mode has native differences for empty strings and protocol-bound parameters. To preserve empty strings, add accept_empty_str to behavior_compat_options without removing existing options. A bound empty string may still become NULL before function entry.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/pgjwt` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/pgcrypto all install
make -C contrib/pgjwt all install
```

This is a SQL-only extension. The commands prepare and install extension files without producing a separate shared library for this extension.

Depends on pgcrypto. The first command builds and installs that dependency and can be omitted if a usable version is already available.

The following installs both extensions in public. If pgcrypto already exists, use its actual schema.

Run the following statements in the target database:

```sql
CREATE EXTENSION pgcrypto WITH SCHEMA public;
CREATE EXTENSION pgjwt WITH SCHEMA public;
```

## Interface Reference

| Function | Return Type and Description |
|---|---|
| sign(payload json, secret text, algorithm text DEFAULT 'HS256') | text; creates a three-part header.payload.signature token |
| verify(token text, secret text, algorithm text) | Table result with header json, payload json, and valid boolean |
| algorithm_sign(signables text, secret text, algorithm text) | text; computes the specified HMAC signature representation |
| url_encode(data bytea) | text; Base64URL encoding using -/_ without padding |
| url_decode(data text) | bytea; Base64URL decoding |
| try_cast_double(inp text) | double precision; NULL if conversion fails |

payload is json, and signing uses its original JSON text. secret is the shared key. The caller selects the verification algorithm; it is not automatically trusted from the token header. valid requires `nbf <= current time < exp`, with absent bounds treated as unbounded.

## Examples

These examples use demonstration keys. Use controlled keys in actual applications.

### Signing and Verification

```sql
SELECT public.sign('{"name":"Alice","role":"reader"}'::json, 'example-secret');
SELECT header, payload, valid FROM public.verify(
    public.sign('{"name":"Alice","role":"reader"}'::json, 'example-secret'),
    'example-secret');
-- valid is t.
SELECT valid FROM public.verify(
    public.sign('{"name":"Alice"}'::json, 'example-secret'), 'wrong-secret');
-- f: signature mismatch.
```

### Three HMAC Algorithms

```sql
SELECT algorithm, (public.verify(
    public.sign('{"name":"Alice"}'::json, 'example-secret', algorithm),
    'example-secret', algorithm)).valid
FROM (VALUES ('HS256'::text), ('HS384'::text), ('HS512'::text)) AS a(algorithm);
```

### Time Claims

```sql
SELECT valid FROM public.verify(
    public.sign('{"exp":1}'::json, 'example-secret'), 'example-secret');
-- f: expired.
SELECT valid FROM public.verify(
    public.sign('{"nbf":4102444800}'::json, 'example-secret'), 'example-secret');
-- f before the year 2100: not yet valid.
```

### Low-Level Signing

```sql
SELECT public.algorithm_sign('header.payload', 'example-secret', 'HS256');
```

Returns a Base64URL HMAC signature without assembling a token automatically.

### Base64URL Encoding and Decoding

```sql
SELECT public.url_encode(convert_to('hello', 'UTF8'));
-- aGVsbG8
SELECT convert_from(public.url_decode('aGVsbG8'), 'UTF8');
-- hello
```

### Tolerant Numeric Conversion

```sql
SELECT public.try_cast_double('123.5');
SELECT public.try_cast_double('not-a-number');
-- The second call returns NULL.
```

## Removing the Extension

```sql
DROP EXTENSION pgjwt;
```
