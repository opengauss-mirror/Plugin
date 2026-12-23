# uuid-ossp

## Overview

uuid-ossp provides UUID generators and standard namespace constants, extension version 1.1. Results use the native openGauss uuid type and can serve as primary keys or column defaults.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- v1 uses time and node information and may reveal node-related details. Use v1mc to avoid using a real network-interface address.
- v3/v5 use the original encoded name bytes without case or Unicode normalization. They do not protect secrets.
- Random UUIDs do not replace database uniqueness constraints.
- A compatibility mode converts empty strings to NULL by default; strict functions therefore return NULL.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

Before building `uuid-ossp` on openEuler, run the following command as root to install the `libuuid` development files.

```bash
yum install -y util-linux-devel
```

The server running the extension requires the `libuuid` runtime library (`libuuid.so.1`) with support for the MD5 and SHA-1 UUID functions. Most openEuler installations already include this library.

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/uuid-ossp` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/uuid-ossp all install
```

Run the following statements in the target database:

```sql
CREATE EXTENSION "uuid-ossp";
```

## Function Reference

| Function | Return Type | Description |
|---|---|---|
| uuid_generate_v1() | uuid | Generates a version 1 UUID from time and node information |
| uuid_generate_v1mc() | uuid | Generates a version 1 UUID with a random multicast node identifier |
| uuid_generate_v3(namespace uuid, name text) | uuid | Uses MD5 for namespace/name generation; identical input gives identical output |
| uuid_generate_v4() | uuid | Generates a random version 4 UUID |
| uuid_generate_v5(namespace uuid, name text) | uuid | Uses SHA-1 for namespace/name generation; identical input gives identical output |
| uuid_nil() | uuid | Returns the all-zero UUID |
| uuid_ns_dns() | uuid | DNS namespace |
| uuid_ns_url() | uuid | URL namespace |
| uuid_ns_oid() | uuid | ISO OID namespace |
| uuid_ns_x500() | uuid | X.500 namespace |

namespace distinguishes naming spaces; name identifies an object within that space. v3 and v5 use different hash algorithms, so the same name produces different results across those versions.

## Examples

### Generating Different UUID Versions

```sql
SELECT uuid_generate_v1();
SELECT uuid_generate_v1mc();
SELECT uuid_generate_v3(uuid_ns_dns(), 'www.widgets.com');
-- 3d813cbb-47fb-32ba-91df-831e1593ac29
SELECT uuid_generate_v4();
SELECT uuid_generate_v5(uuid_ns_dns(), 'www.widgets.com');
-- 21f7f8de-8051-5b89-8680-0195ef798b6a
```

v1, v1mc, and v4 produce different values on each call; v3 and v5 return the same value for identical inputs.

### Nil UUID and Namespaces

```sql
SELECT uuid_nil();
-- 00000000-0000-0000-0000-000000000000
SELECT uuid_ns_dns();
SELECT uuid_ns_url();
SELECT uuid_ns_oid();
SELECT uuid_ns_x500();
SELECT uuid_generate_v5(uuid_ns_url(), 'https://example.com/orders/1001');
SELECT uuid_generate_v3(uuid_ns_oid(), '1.3.6.1');
SELECT uuid_generate_v5(uuid_ns_x500(), 'CN=Alice,O=Example');
```

### Column Defaults

```sql
CREATE TABLE uuid_example (
    id uuid PRIMARY KEY DEFAULT uuid_generate_v4(), name text
);
INSERT INTO uuid_example(name) VALUES ('example');
SELECT * FROM uuid_example;
```

Omitting id during insertion generates a random UUID.

## Removing the Extension

```sql
DROP EXTENSION "uuid-ossp";
```
