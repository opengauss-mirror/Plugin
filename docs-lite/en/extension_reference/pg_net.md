# pg_net

## Overview

pg_net queues HTTP requests in the database and sends them asynchronously through a background worker after transaction commit. Version 0.19.5 first returns a request identifier, then exposes results in a response table, for uses such as webhooks.

## Limitations

- An administrator must manually add `pg_net` to `shared_preload_libraries` and restart the instance. The kernel must include the matching background interfaces. Uses the fixed net schema; an instance's worker processes only pg_net.database_name.
- Queues and responses use UNLOGGED Astore tables; complete request/result retention after crash recovery is not guaranteed.
- Sending an external request and storing its response cannot form a cross-system atomic transaction. Worker interruption or retries may duplicate requests; applications must ensure idempotency.
- Do not wait for a response inside the uncommitted transaction registering its request: the worker cannot see that row yet.
- HTTP/HTTPS capabilities depend on libcurl, TLS, certificates, and outbound network configuration.
- To preserve empty strings in A mode, add accept_empty_str to behavior_compat_options while retaining existing options.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/pg_net` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/pg_net all install
```

The kernel must include the background lifecycle interfaces. Uses the kernel's third-party libcurl and is compatible with 7.78.

An administrator must manually add `pg_net` to the `shared_preload_libraries` list in `postgresql.conf` and configure the request-processing database. Preserve existing library names. The following shows only this extension's settings:

```conf
shared_preload_libraries = 'pg_net'
pg_net.database_name = 'exampledb'
# Specify explicitly if the initial administrator role differs from the operating-system account:
# pg_net.username = 'dbadmin'
```

exampledb must already exist. pg_net.username requires a superuser. Restart the instance.

Run the following statements in the target database:

```sql
CREATE EXTENSION pg_net;
SELECT net.wait_until_running();
SELECT net.check_worker_is_up();
```

## Interface Reference

### Request Functions

All three request functions return a bigint request identifier.

```sql
net.http_get(url text, params jsonb DEFAULT '{}', headers jsonb DEFAULT '{}',
             timeout_milliseconds integer DEFAULT 5000)
net.http_post(url text, body jsonb DEFAULT '{}', params jsonb DEFAULT '{}',
              headers jsonb DEFAULT '{"Content-Type":"application/json"}',
              timeout_milliseconds integer DEFAULT 5000)
net.http_delete(url text, params jsonb DEFAULT '{}', headers jsonb DEFAULT '{}',
                timeout_milliseconds integer DEFAULT 5000, body jsonb DEFAULT NULL)
```

| Option | Description |
|---|---|
| url | Target HTTP/HTTPS address |
| params | JSONB object of URL query parameters |
| headers | JSONB object of request headers |
| body | JSONB body for POST/DELETE |
| timeout_milliseconds | Request timeout in milliseconds |

### Status and Responses

| Object/Interface | Description |
|---|---|
| net.http_request_queue | Pending requests, including id, method, url, headers, body, and timeout |
| net._http_response | Responses, including id, status_code, content_type, headers, content, timed_out, error_msg, and created |
| net.check_worker_is_up() | Checks the worker; returns void when available, otherwise raises an error |
| net.wait_until_running() | Waits for worker startup |
| net.wake() | Wakes the worker |
| net.worker_restart() | Restarts this extension's worker under administrative privilege checks |
| net.http_collect_response(id bigint, async boolean DEFAULT true) | Retained legacy collection interface returning a compatible response structure; querying the response table directly is recommended |

Network errors and timeouts are recorded in the response table rather than returned as SQL errors when registering a request. Distinguish HTTP 404/500 from connection failures. After redirects, body and status use the final response; headers retain the first final non-1xx response segment selected by upstream and can differ from the final segment.

### Privileges

Administrators should control schema, function, queue-table, and response-table privileges, especially for network-access and worker-management interfaces.

## GUC Parameters

### pg_net.database_name

**Parameter description**: Specifies the database the background worker connects to when processing the HTTP request queue.

This parameter is a POSTMASTER parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: String. The name of an existing database in the instance where the `pg_net` extension is installed.

**Default value**: `postgres`

### pg_net.username

**Parameter description**: Specifies the role the background worker uses to connect to the database. If the setting is unset or empty, the worker uses the operating system user name of the database service account.

This parameter is a POSTMASTER parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: String. A database role name with administrator privileges or an empty string.

**Default value**: Unset (`NULL`).

### pg_net.batch_size

**Parameter description**: Limits both the number of requests the worker processes and the number of expired responses it removes per iteration. `0` pauses both operations.

This parameter is a SIGHUP parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Integer from `0` to `32767`, inclusive.

**Default value**: `200`

### pg_net.ttl

**Parameter description**: Sets how long response records are retained. The worker parses the interval during cleanup. The database does not validate the interval when the parameter is set.

This parameter is a SIGHUP parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: String. A string that the database can convert to the `interval` type.

**Default value**: `6 hours`

## Examples

### Preparing the Service and Checking the Worker

Use the local echo service from the [http documentation](http.md#preparing-a-local-demonstration-service), which supports GET, POST, and DELETE.

```sql
SELECT net.wait_until_running();
SELECT net.check_worker_is_up();
SELECT net.wake();
```

### Sending GET, POST, and DELETE Requests

Save request identifiers in the same gsql connection and explicitly commit:

```sql
BEGIN;
SELECT net.http_get('http://127.0.0.1:58080/search',
    params := '{"q":"hello world"}'::jsonb,
    headers := '{"X-Request-ID":"get-example"}'::jsonb,
    timeout_milliseconds := 5000) AS get_id \gset
SELECT net.http_post('http://127.0.0.1:58080/orders',
    body := '{"order_id":1001}'::jsonb,
    params := '{"source":"example"}'::jsonb,
    headers := '{"Content-Type":"application/json"}'::jsonb,
    timeout_milliseconds := 5000) AS post_id \gset
SELECT net.http_delete('http://127.0.0.1:58080/orders/1001',
    params := '{"confirm":true}'::jsonb,
    headers := '{"Content-Type":"application/json"}'::jsonb,
    timeout_milliseconds := 5000,
    body := '{"reason":"example"}'::jsonb) AS delete_id \gset
SELECT id, method, url FROM net.http_request_queue
WHERE id IN (:get_id, :post_id, :delete_id);
COMMIT;
```

The worker cannot see these requests before commit. Processed queue rows are removed.

### Reading Responses and the Compatibility Collection Interface

```sql
SELECT id, status_code, content, timed_out, error_msg
FROM net._http_response WHERE id IN (:get_id, :post_id, :delete_id);
SELECT * FROM net.http_collect_response(:get_id::bigint, false);
SELECT * FROM net.http_collect_response(:post_id::bigint, true);
```

The echo service returns 200. An absent response row means processing is not finished; query again later. false in the compatibility interface means wait, and must be used in a new statement after commit.

### Rollback Does Not Send Requests

```sql
BEGIN;
SELECT net.http_get('http://127.0.0.1:58080/rollback') AS rolled_back_id \gset
ROLLBACK;
SELECT * FROM net.http_request_queue WHERE id = :rolled_back_id;
SELECT * FROM net._http_response WHERE id = :rolled_back_id;
```

Both queries return no rows.

### Parameters and Worker Restart

```sql
SHOW pg_net.batch_size;
SHOW pg_net.ttl;
SELECT net.worker_restart();
SELECT net.wait_until_running();
SELECT net.check_worker_is_up();
```

worker_restart requires an administrative role. `_await_response`, `_http_collect_response`, `_urlencode_string`, and `_encode_url_with_params_array` are internal helpers used by the request and collection interfaces above.

## Removing the Extension

```sql
DROP EXTENSION pg_net;
```
