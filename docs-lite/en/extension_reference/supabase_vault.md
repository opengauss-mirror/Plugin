# supabase_vault

## Overview

supabase_vault stores passwords, tokens, and other secrets using authenticated encryption and provides authorized decryption views and create/update interfaces. Version 0.3.1 uses the fixed vault schema and does not require pgsodium.

## Limitations

- An administrator must manually add `supabase_vault` to `shared_preload_libraries` and restart the instance. Startup requires a valid, persistent 32-byte root key. Without preloading, encryption is unavailable; invalid root-key output prevents startup.
- Store and back up the root key separately from database data under controlled access. Losing it makes secrets unrecoverable from ciphertext. Changing it does not automatically re-encrypt existing data.
- The decrypted view uses object-level grants, not per-row key isolation. Users with full decryption privileges can read secrets through the view.
- key_id retains upstream compatibility behavior, without providing complete pgsodium key management.
- In A mode, preserve empty strings before creating or calling the extension: add accept_empty_str to behavior_compat_options while retaining existing options.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

### Preparing libsodium

Prepare libsodium 1.0.20 development files before building. Download the [official source](https://download.libsodium.org/libsodium/releases/libsodium-1.0.20.tar.gz) and build it as a position-independent (PIC) static library using a compiler and architecture matching the target database.

libsodium is this extension's external build dependency, not part of the openGauss third-party bundle, and is not downloaded automatically. Its installation must contain `include/sodium.h` and `lib/libsodium.a`; specify the directory with the `SODIUM_ROOT` Make argument below. libsodium is statically linked into supabase_vault.so, so deployment needs no separate libsodium shared library. Rebuild the extension after updating the dependency.

### Building the Extension

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/supabase_vault` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/supabase_vault all install SODIUM_ROOT=/path/to/libsodium-install
```

### Preparing the Root Key

As the database operating-system account, generate a 32-byte random key once in a private directory and store it as 64 hexadecimal characters. The directory below must be newly created; do not overwrite an existing key:

```bash
(set -eu
umask 077
mkdir /path/to/vault-key
openssl rand -hex 32 > /path/to/vault-key/root.key
cat > /path/to/vault-key/getkey.sh <<'EOF'
#!/bin/sh
exec cat /path/to/vault-key/root.key
EOF
chmod 700 /path/to/vault-key/getkey.sh
)
```

getkey.sh must exit successfully and write exactly 64 hexadecimal characters to standard output, optionally followed by one newline. Only the database operating-system account should access the directory and key.

### Configuration and Extension Creation

An administrator must manually add `supabase_vault` to the `shared_preload_libraries` list in `postgresql.conf` and configure the key program. Preserve existing library names. The following shows only this extension's settings:

```conf
shared_preload_libraries = 'supabase_vault'
vault.getkey_script = '/path/to/vault-key/getkey.sh'
```

Restart the instance.

Run the following statements in the target database:

```sql
CREATE EXTENSION supabase_vault;
```

## GUC Parameters

### vault.getkey_script

**Parameter description**: Specifies the program that retrieves the 32-byte root key. At instance startup, the extension checks the execute permission, exit status, and output of the program.

This parameter is a POSTMASTER parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: String. The path to a program executable by the database service account. The program must exit successfully and write exactly 64 hexadecimal characters to standard output, optionally followed by a single newline.

**Default value**: `extension/pgsodium_getkey` under the database shared files directory.

## Interface Reference

| Interface | Description |
|---|---|
| vault.create_secret(new_secret text, new_name text DEFAULT NULL, new_description text DEFAULT '', new_key_id uuid DEFAULT NULL) | Encrypts and stores a secret; returns uuid |
| vault.update_secret(secret_id uuid, new_secret text DEFAULT NULL, new_name text DEFAULT NULL, new_description text DEFAULT NULL, new_key_id uuid DEFAULT NULL) | Updates specified properties while preserving omitted ones |
| vault.secrets | Stores metadata including id, name, description, encrypted secret, nonce, key_id, and timestamps |
| vault.decrypted_secrets | Decrypts at query time and additionally exposes decrypted_secret |
| vault._crypto_aead_det_encrypt(bytea, bytea, bigint, bytea, bytea) | Low-level authenticated encryption; arguments are message, additional authenticated data, key_id, context, and nonce |
| vault._crypto_aead_det_decrypt(bytea, bytea, bigint, bytea, bytea) | Low-level authenticated decryption; rejects ciphertext or authenticated-data mismatches |
| vault._crypto_aead_det_noncegen() | Generates a random nonce |

### Privileges

Functions revoke PUBLIC execution by default. Writers need schema usage and the relevant create/update function privileges. Readers of the decrypted view also need the underlying decryption privilege. For example, grant access to an existing reader role:

```sql
GRANT USAGE ON SCHEMA vault TO reader;
GRANT SELECT ON vault.decrypted_secrets TO reader;
GRANT EXECUTE ON FUNCTION vault._crypto_aead_det_decrypt(
    bytea, bytea, bigint, bytea, bytea) TO reader;
```

## Examples

### Creating, Reading, and Updating Secrets

The following uses demonstration secrets in a database with root-key and preload configuration already completed:

```sql
SELECT vault.create_secret('example-api-key', 'api_key', 'example');
SELECT id, name, secret FROM vault.secrets;
SELECT name, decrypted_secret FROM vault.decrypted_secrets;
SELECT vault.update_secret(
    (SELECT id FROM vault.secrets WHERE name = 'api_key'),
    new_secret := 'updated-example-key',
    new_name := 'api_key_v2', new_description := 'updated example');
SELECT name, description, decrypted_secret
FROM vault.decrypted_secrets WHERE name = 'api_key_v2';
```

secret contains ciphertext and decrypted_secret contains the decrypted text. Updates preserve omitted properties.

### Generating a Nonce

```sql
SELECT octet_length(vault._crypto_aead_det_noncegen()) AS nonce_bytes;
```

### Low-Level Authenticated Encryption and Decryption

Run the following in the same gsql connection. A temporary table preserves the same nonce, additional authenticated data, and ciphertext:

```sql
CREATE TEMP TABLE vault_crypto_example (
    nonce bytea, additional bytea, ciphertext bytea
) WITH (storage_type=astore);
INSERT INTO vault_crypto_example(nonce, additional)
VALUES (vault._crypto_aead_det_noncegen(), convert_to('example-record', 'UTF8'));
UPDATE vault_crypto_example SET ciphertext = vault._crypto_aead_det_encrypt(
    convert_to('example plaintext', 'UTF8'), additional, 0,
    convert_to('pgsodium', 'UTF8'), nonce);
SELECT encode(ciphertext, 'hex') FROM vault_crypto_example;
SELECT convert_from(vault._crypto_aead_det_decrypt(
    ciphertext, additional, 0, convert_to('pgsodium', 'UTF8'), nonce), 'UTF8')
FROM vault_crypto_example;
-- example plaintext
DROP TABLE vault_crypto_example;
```

Decryption must use the same additional authenticated data, context, and nonce as encryption. For routine secret management, use create_secret, update_secret, and the decrypted view directly.

### Backup and Restore

Database backups must include extension configuration data, and the external root key must be protected separately. Restore requires the same extension version and root key. Include extensions when using gs_dump:

```bash
gs_dump -h 127.0.0.1 -p 5432 -U dbadmin \
  --include-extensions -F c -f exampledb.dump exampledb
```

Replace connection details and output filenames as needed. Back up the external root key separately under controlled access.

## Removing the Extension

```sql
DROP EXTENSION supabase_vault;
```
