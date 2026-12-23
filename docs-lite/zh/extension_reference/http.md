# http

## 概述

http 使 SQL 能够同步发起 HTTP/HTTPS 请求，返回状态码、响应头和正文。源码版本为 1.6.0，SQL 扩展版本为 1.6，底层使用 libcurl。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 请求同步阻塞当前 SQL，远端响应慢会延长会话占用时间。
- 外部请求在函数执行时已经发送，数据库事务回滚不能撤销外部副作用。
- 支持创建时指定 schema，安装后不支持整体 SET SCHEMA。
- HTTPS 依赖匹配的 libcurl/TLS 运行环境及受信证书；管理员需控制执行权限和网络出口。
- A 模式需要保留空字符串语义时，在 behavior_compat_options 中加入 accept_empty_str，并保留已有其他选项。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/http` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/http all install
```

使用内核三方依赖中的 libcurl，运行时需配套 libcurl 及其 TLS 依赖。

在目标数据库执行以下语句：

```sql
CREATE EXTENSION http;
```

## 接口参考

### 类型

| 类型 | 字段 |
|---|---|
| http_header | field varchar、value varchar |
| http_request | method http_method、uri varchar、headers http_header[]、content_type content_type、content varchar |
| http_response | status integer、content_type varchar、headers http_header[]、content varchar |

http_method 是文本域，content_type 是内容类型域。通用请求通过 http_request 指定方法、地址、请求头及正文。

### 函数

下表请求函数返回 http_response，除非另有说明。

| 接口 | 说明 |
|---|---|
| http(http_request) | 通用请求入口 |
| http_get(uri varchar) | GET |
| http_get(uri varchar, data jsonb) | JSONB 键值编码到 URL 参数 |
| http_post(uri varchar, content varchar, content_type varchar) | 发送指定正文和内容类型 |
| http_post(uri varchar, data jsonb) | 发送表单编码正文 |
| http_put(uri, content, content_type)、http_patch(uri, content, content_type) | PUT/PATCH，参数为 varchar |
| http_delete(uri varchar) | DELETE |
| http_delete(uri, content, content_type) | 带正文 DELETE，参数为 varchar |
| http_head(uri varchar) | HEAD |
| http_header(field varchar, value varchar) | 构造请求头 |
| urlencode(varchar)、urlencode(bytea)、urlencode(jsonb) | URL/表单参数编码，返回 text |
| text_to_bytea(text)、bytea_to_text(bytea) | 文本载体与二进制转换 |
| http_set_curlopt(name varchar, value varchar) | 设置允许的会话级 curl 选项，返回 boolean |
| http_list_curlopt() | 列出已设置 curlopt 和 value |
| http_reset_curlopt() | 重置会话选项，返回 boolean |

### 配置与错误处理

可通过允许的 curl 选项配置 CA 证书、代理和连接超时等。以下语句设置 CA 证书路径并列出已配置的选项。

```sql
SELECT http_set_curlopt('CURLOPT_CAINFO', '/path/to/ca.pem');
SELECT * FROM http_list_curlopt();
```

保持证书与主机名校验。远端 HTTP 404/500 是返回状态，网络连接失败或超时则可能抛出 SQL 错误；调用方应分别处理。

## GUC 参数

### http.keepalive

**参数说明**：控制是否保留 HTTP 连接，供当前会话的后续请求复用。

该参数属于USERSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示保留连接，供当前会话的后续请求复用。
- off表示请求完成后关闭连接。

**默认值**：off

### http.timeout_msec

**参数说明**：指定整个 HTTP 请求的完成超时时间。正值会覆盖 libcurl 的请求超时设置。`0` 表示沿用 libcurl 选项，插件为请求设置的初始超时时间为 5000 毫秒。

该参数属于USERSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：整型，`0`～`2147483647` 毫秒。

**默认值**：`0`

## 使用示例

### 准备本地演示服务

在数据库服务器的终端运行以下脚本，提供支持各请求方法的回显接口：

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

以下在 gsql 中执行；完成示例后可在服务终端按 Ctrl+C 停止。

### GET 与带参数的 GET

```sql
SELECT status, content FROM http_get('http://127.0.0.1:58080/');
SELECT status, content FROM http_get('http://127.0.0.1:58080/search',
    '{"q":"hello world","page":1}'::jsonb);
```

### POST 的正文与表单重载

```sql
SELECT status, content FROM http_post('http://127.0.0.1:58080/orders',
    '{"order_id":1001}', 'application/json');
SELECT status, content FROM http_post('http://127.0.0.1:58080/form',
    '{"name":"Alice","city":"New York"}'::jsonb);
```

### PUT、PATCH、DELETE 和 HEAD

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

回显服务均返回 200；HEAD 返回响应头，不返回正文。实际业务接口可返回其他状态码。

### 通用请求与自定义请求头

```sql
SELECT http_header('X-Request-ID', 'example-001');
SELECT status, content FROM http(ROW(
    'POST', 'http://127.0.0.1:58080/custom',
    ARRAY[http_header('X-Request-ID', 'example-001')],
    'application/json', '{"message":"hello"}')::http_request);
```

ROW 中依次为方法、URL、请求头数组、内容类型和正文。

### URL 编码与二进制转换

```sql
SELECT urlencode('hello world'::varchar);
SELECT urlencode(convert_to('hello world', 'UTF8'));
SELECT urlencode('{"q":"hello world","page":1}'::jsonb);
SELECT encode(text_to_bytea('hello'), 'hex');
SELECT bytea_to_text(decode('68656c6c6f', 'hex'));
```

前三条展示文本、bytea 和 JSONB 重载；最后两条在文本载体和 bytea 之间转换。

### 会话选项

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

HTTPS 使用相同请求接口，将 URL 替换为实际 HTTPS 服务，并按配置参考设置受信 CA。

## 删除扩展

```sql
DROP EXTENSION http;
```
