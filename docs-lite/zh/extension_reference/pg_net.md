# pg_net

## 概述

pg_net 将 HTTP 请求写入数据库队列，在事务提交后由后台 worker 异步发送，扩展版本为 0.19.5。调用 SQL 先返回请求编号，再通过响应表查看结果，适用于 Webhook 等场景。

## 限制

- 需要管理员手动将 `pg_net` 加入 `shared_preload_libraries`，并重启实例；内核须包含配套的后台接口。使用固定 net schema，一个实例的 worker 仅处理 pg_net.database_name 指定数据库。
- 队列和响应为 UNLOGGED Astore 表，不保证异常恢复后保留所有请求与结果。
- 外部发送和响应落库不能构成跨系统原子事务，worker 中断或重试可能导致重复发送，应用需自行保证幂等。
- 不能在登记请求的未提交事务中等待该请求响应，worker 尚不可见该行。
- HTTP/HTTPS 能力受 libcurl、TLS、证书及网络出口配置约束。
- A 模式需保留空字符串语义时，在 behavior_compat_options 中加入 accept_empty_str，并保留已有其他选项。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/pg_net` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/pg_net all install
```

内核须包含后台生命周期接口；使用内核三方 libcurl，兼容 7.78。

需要管理员手动将 `pg_net` 加入 `postgresql.conf` 的 `shared_preload_libraries` 列表，并配置处理请求的数据库。保留已有库名，以下仅展示本插件的配置项：

```conf
shared_preload_libraries = 'pg_net'
pg_net.database_name = 'exampledb'
# 初始化管理员角色与操作系统账号名不同时，显式指定：
# pg_net.username = 'dbadmin'
```

exampledb 须已存在，pg_net.username 要求超级用户。重启实例。

在目标数据库执行以下语句：

```sql
CREATE EXTENSION pg_net;
SELECT net.wait_until_running();
SELECT net.check_worker_is_up();
```

## 接口参考

### 请求函数

三个请求函数均返回 bigint 请求编号。

```sql
net.http_get(url text, params jsonb DEFAULT '{}', headers jsonb DEFAULT '{}',
             timeout_milliseconds integer DEFAULT 5000)
net.http_post(url text, body jsonb DEFAULT '{}', params jsonb DEFAULT '{}',
              headers jsonb DEFAULT '{"Content-Type":"application/json"}',
              timeout_milliseconds integer DEFAULT 5000)
net.http_delete(url text, params jsonb DEFAULT '{}', headers jsonb DEFAULT '{}',
                timeout_milliseconds integer DEFAULT 5000, body jsonb DEFAULT NULL)
```

| 参数 | 说明 |
|---|---|
| url | 目标 HTTP/HTTPS 地址 |
| params | URL 查询参数 JSONB 对象 |
| headers | 请求头 JSONB 对象 |
| body | POST/DELETE 的 JSONB 正文 |
| timeout_milliseconds | 请求超时，单位毫秒 |

### 状态与响应

| 对象/接口 | 说明 |
|---|---|
| net.http_request_queue | 待发送请求，含 id、method、url、headers、body 和超时 |
| net._http_response | 响应，含 id、status_code、content_type、headers、content、timed_out、error_msg、created |
| net.check_worker_is_up() | 检查 worker，正常返回 void，不可用时报错 |
| net.wait_until_running() | 等待 worker 启动 |
| net.wake() | 唤醒 worker |
| net.worker_restart() | 受控重启本插件 worker，要求相应管理权限 |
| net.http_collect_response(id bigint, async boolean DEFAULT true) | 保留的旧收集接口，返回兼容响应结构；建议直接查询响应表 |

网络错误和超时记录在响应表中，不会作为登记请求时的 SQL 错误返回。HTTP 404/500 与连接失败应分别判断。重定向时正文及状态码采用最终响应；响应头保留上游所选第一个最终非 1xx 响应段，可能与最终段不同。

### 权限

管理员应控制 schema、函数、队列和响应表权限，特别是网络访问及 worker 管理接口。

## GUC 参数

### pg_net.database_name

**参数说明**：指定后台线程连接并处理 HTTP 请求队列的数据库。

该参数属于POSTMASTER类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：字符串，实例中已存在且已安装 `pg_net` 扩展的数据库名称。

**默认值**：`postgres`

### pg_net.username

**参数说明**：指定后台线程连接数据库时使用的角色。未设置或设为空字符串时，后台线程使用运行数据库服务的操作系统用户名。

该参数属于POSTMASTER类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：字符串，具有管理员权限的数据库角色名或空字符串。

**默认值**：未设置（`NULL`）。

### pg_net.batch_size

**参数说明**：指定后台线程每轮处理的请求数上限和清理的过期响应数上限。设为 `0` 时，后台线程暂停处理请求和清理过期响应。

该参数属于SIGHUP类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：整型，`0`～`32767`（含边界）。

**默认值**：`200`

### pg_net.ttl

**参数说明**：指定响应记录的保留时长。后台线程在清理过期响应时解析该值，设置参数时不校验时间间隔。

该参数属于SIGHUP类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：字符串，可转换为数据库 `interval` 类型的字符串。

**默认值**：`6 hours`

## 使用示例

### 准备服务与检查 worker

使用 [http 文档](http.md#准备本地演示服务)中的本地回显服务，支持 GET、POST、DELETE。

```sql
SELECT net.wait_until_running();
SELECT net.check_worker_is_up();
SELECT net.wake();
```

### 发送 GET、POST 和 DELETE

在同一个 gsql 连接中保存请求编号，并显式提交：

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

事务提交前，worker 看不到这些请求。队列行处理后会被移除。

### 查看响应和兼容收集接口

```sql
SELECT id, status_code, content, timed_out, error_msg
FROM net._http_response WHERE id IN (:get_id, :post_id, :delete_id);
SELECT * FROM net.http_collect_response(:get_id::bigint, false);
SELECT * FROM net.http_collect_response(:post_id::bigint, true);
```

回显服务返回 200。响应表暂无记录表示尚未完成，可稍后重查。兼容接口的 false 表示等待，须在提交后的新语句中执行。

### 回滚不发送请求

```sql
BEGIN;
SELECT net.http_get('http://127.0.0.1:58080/rollback') AS rolled_back_id \gset
ROLLBACK;
SELECT * FROM net.http_request_queue WHERE id = :rolled_back_id;
SELECT * FROM net._http_response WHERE id = :rolled_back_id;
```

两次查询均无记录。

### 查看参数与重启 worker

```sql
SHOW pg_net.batch_size;
SHOW pg_net.ttl;
SELECT net.worker_restart();
SELECT net.wait_until_running();
SELECT net.check_worker_is_up();
```

worker_restart 由具备管理权限的角色执行。`_await_response`、`_http_collect_response`、`_urlencode_string` 和 `_encode_url_with_params_array` 是上述请求及收集接口调用的内部辅助函数。

## 删除扩展

```sql
DROP EXTENSION pg_net;
```
