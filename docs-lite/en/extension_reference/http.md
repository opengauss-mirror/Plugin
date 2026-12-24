# http

## Overview

http enables synchronous HTTP/HTTPS requests from SQL, returning status codes, response headers, and bodies. The source version is 1.6.0 and SQL extension version is 1.6; libcurl provides the underlying implementation.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Requests synchronously block the current SQL statement; slow remote responses extend session occupancy.
- External requests are sent during function execution. Rolling back the database transaction cannot undo external side effects.
- A schema can be selected at creation, but moving the entire extension with SET SCHEMA afterward is unsupported.
- HTTPS requires matching libcurl/TLS runtime components and trusted certificates. Administrators must control execution privileges and outbound network access.
- To preserve empty strings in A mode, add accept_empty_str to behavior_compat_options while retaining existing options.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/http` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/http all install
```

Uses libcurl from the kernel's third-party dependencies; matching libcurl and TLS dependencies are required at runtime.

Run the following statements in the target database:

```sql
CREATE EXTENSION http;
```

## Interface Reference

### Types

| Type | Fields |
|---|---|
| http_header | field varchar、value varchar |
| http_request | method http_method、uri varchar、headers http_header[]、content_type content_type、content varchar |
| http_response | status integer、content_type varchar、headers http_header[]、content varchar |

http_method is a text domain; content_type is a content-type domain. General requests use http_request to specify method, URI, headers, and body.

### Functions

Request functions below return http_response unless otherwise specified.

| Interface | Description |
|---|---|
| http(http_request) | General request interface |
| http_get(uri varchar) | GET |
| http_get(uri varchar, data jsonb) | Encodes JSONB key/value pairs as URL parameters |
| http_post(uri varchar, content varchar, content_type varchar) | Sends the specified body and content type |
| http_post(uri varchar, data jsonb) | Sends a form-encoded body |
| http_put(uri, content, content_type), http_patch(uri, content, content_type) | PUT/PATCH with varchar arguments |
| http_delete(uri varchar) | DELETE |
| http_delete(uri, content, content_type) | DELETE with a body and varchar arguments |
| http_head(uri varchar) | HEAD |
| http_header(field varchar, value varchar) | Constructs a request header |
| urlencode(varchar), urlencode(bytea), urlencode(jsonb) | Encodes URL/form parameters and returns text |
| text_to_bytea(text), bytea_to_text(bytea) | Converts between text carriers and binary data |
| http_set_curlopt(name varchar, value varchar) | Sets an allowed session curl option and returns boolean |
| http_list_curlopt() | Lists configured curlopt/value pairs |
| http_reset_curlopt() | Resets session options and returns boolean |

### Configuration and Error Handling

Use the permitted curl options to configure CA certificates, proxies, and connection timeouts. The following statements set the CA certificate path and list the configured options.

```sql
SELECT http_set_curlopt('CURLOPT_CAINFO', '/path/to/ca.pem');
SELECT * FROM http_list_curlopt();
```

Keep certificate and hostname verification enabled. Remote HTTP 404/500 responses are returned as statuses, while connection failures or timeouts may raise SQL errors. Handle them separately.

## GUC Parameters

### http.keepalive

**Parameter description**: Controls whether the current session keeps HTTP connections open for reuse by subsequent requests.

This parameter is a USERSET parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Boolean

- **on** keeps the connection open for subsequent requests in the current session.
- **off** closes the connection after the request completes.

**Default value**: **off**

### http.timeout_msec

**Parameter description**: Sets the timeout for the entire HTTP request. A positive value overrides the libcurl request timeout. `0` leaves the libcurl setting in effect. The extension initially sets the request timeout to 5000 milliseconds.

This parameter is a USERSET parameter. Set it based on instructions provided in [Table 1](dolphin_resetting_parameters.md#en-us_topic_0283137176_en-us_topic_0237121562_en-us_topic_0059777490_t91a6f212010f4503b24d7943aed6d837).

**Value range**: Integer from `0` to `2147483647` milliseconds.

**Default value**: `0`

## Examples

### Preparing a Local Demonstration Service

Run the following on the database server in a terminal to provide an echo endpoint supporting the request methods:

```bash
python3 - <<'PY'
from http.server import BaseHTTPRequestHandler, HTTPServer
import json

class Handler(BaseHTTPRequestHandler):
    def respond(self):
        body = self.rfile.read(int(self.headers.get('Content-Length', '0')))
        result = json.dumps({'method': self.command, 'path': self.path,
                             'body': body.decode('utf-8')}).encode('utf-8')
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(result)))
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(result)
    do_GET = do_POST = do_PUT = do_PATCH = do_DELETE = do_HEAD = respond

HTTPServer(('127.0.0.1', 58080), Handler).serve_forever()
PY
```

Run the following in gsql. After the examples, stop the service with Ctrl+C in its terminal.

### GET and GET with Parameters

```sql
SELECT status, content FROM http_get('http://127.0.0.1:58080/');
SELECT status, content FROM http_get('http://127.0.0.1:58080/search',
    '{"q":"hello world","page":1}'::jsonb);
```

### POST Body and Form Overloads

```sql
SELECT status, content FROM http_post('http://127.0.0.1:58080/orders',
    '{"order_id":1001}', 'application/json');
SELECT status, content FROM http_post('http://127.0.0.1:58080/form',
    '{"name":"Alice","city":"New York"}'::jsonb);
```

### PUT, PATCH, DELETE, and HEAD

```sql
SELECT status, content FROM http_put('http://127.0.0.1:58080/orders/1001',
    '{"state":"paid"}', 'application/json');
SELECT status, content FROM http_patch('http://127.0.0.1:58080/orders/1001',
    '{"state":"sent"}', 'application/json');
SELECT status, content FROM http_delete('http://127.0.0.1:58080/orders/1001');
SELECT status, content FROM http_delete('http://127.0.0.1:58080/orders',
    '{"order_id":1002}', 'application/json');
SELECT status, headers FROM http_head('http://127.0.0.1:58080/');
```

The echo service returns 200. HEAD returns response headers without a body. Actual application endpoints can return other status codes.

### General Requests and Custom Headers

```sql
SELECT http_header('X-Request-ID', 'example-001');
SELECT status, content FROM http(ROW(
    'POST', 'http://127.0.0.1:58080/custom',
    ARRAY[http_header('X-Request-ID', 'example-001')],
    'application/json', '{"message":"hello"}')::http_request);
```

ROW specifies method, URL, header array, content type, and body, in that order.

### URL Encoding and Binary Conversion

```sql
SELECT urlencode('hello world'::varchar);
SELECT urlencode(convert_to('hello world', 'UTF8'));
SELECT urlencode('{"q":"hello world","page":1}'::jsonb);
SELECT encode(text_to_bytea('hello'), 'hex');
SELECT bytea_to_text(decode('68656c6c6f', 'hex'));
```

The first three statements demonstrate text, bytea, and JSONB overloads. The last two convert between a text carrier and bytea.

### Session Options

```sql
SET http.timeout_msec = 5000;
SET http.keepalive = on;
SELECT http_set_curlopt('CURLOPT_CONNECTTIMEOUT', '1');
SELECT * FROM http_list_curlopt();
SELECT status FROM http_get('http://127.0.0.1:58080/');
SELECT http_reset_curlopt();
RESET http.timeout_msec;
RESET http.keepalive;
```

HTTPS uses the same interfaces. Replace the URL with an actual HTTPS service and configure a trusted CA as described above.

## Removing the Extension

```sql
DROP EXTENSION http;
```
