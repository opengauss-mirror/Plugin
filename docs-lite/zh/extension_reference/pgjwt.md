# pgjwt

## 概述

pgjwt 在 SQL 中生成和验证 JSON Web Token，扩展版本为 0.2.0。支持 HS256、HS384 和 HS512，依赖 pgcrypto 的 HMAC 功能。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- JWT 载荷可被解码阅读，签名不提供正文加密；不支持 RSA/ECDSA 等非对称算法。
- pgcrypto 和 pgjwt 必须位于同一 schema。支持创建时选择 schema，安装后不支持 SET SCHEMA。
- VERIFY 是 openGauss 关键字，必须使用 schema 限定或双引号调用。
- verify 校验签名及适用的 nbf/exp 时间声明，不替应用检查 issuer、audience 或业务授权。
- 缺失或不能转为数值的 nbf/exp 按无界处理，需要严格格式的应用须自行检查。
- A 模式空字符串和协议绑定参数存在原生语义差异；需要空字符串时在 behavior_compat_options 中加入 accept_empty_str，并保留已有其他选项，绑定空字符串仍可能在进入函数前变为 NULL。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/pgjwt` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/pgcrypto all install
make -C contrib/pgjwt all install
```

本插件为纯 SQL 扩展，上述命令用于准备并安装扩展文件，不生成独立共享库。

依赖 pgcrypto；上述第一条命令用于编译安装该依赖，已有可用版本时可省略。

下面示例将两个扩展安装在 public；已有 pgcrypto 时应选择它实际所在的 schema。

在目标数据库执行以下语句：

```sql
CREATE EXTENSION pgcrypto WITH SCHEMA public;
CREATE EXTENSION pgjwt WITH SCHEMA public;
```

## 接口参考

| 函数 | 返回类型与说明 |
|---|---|
| sign(payload json, secret text, algorithm text DEFAULT 'HS256') | text；生成 header.payload.signature 三段令牌 |
| verify(token text, secret text, algorithm text DEFAULT 'HS256') | 表结果 header json、payload json、valid boolean |
| algorithm_sign(signables text, secret text, algorithm text) | text；计算指定 HMAC 签名表示 |
| url_encode(data bytea) | text；Base64URL 编码，使用 -/_ 并去除 padding |
| url_decode(data text) | bytea；Base64URL 解码 |
| try_cast_double(inp text) | double precision；无法转换时返回 NULL |

payload 使用 json，原始 JSON 文本参与签名。secret 是共享密钥，验签算法由调用者指定，不自动信任令牌头中的算法。valid 的时间条件为 `nbf <= 当前时间 < exp`，未限定的一侧按无界处理。

## 使用示例

以下使用演示密钥，实际应用应使用受控密钥。

### 签名与验签

```sql
SELECT public.sign('{"name":"Alice","role":"reader"}'::json, 'example-secret');
SELECT header, payload, valid FROM public.verify(
    public.sign('{"name":"Alice","role":"reader"}'::json, 'example-secret'),
    'example-secret');
-- valid 为 t。
SELECT valid FROM public.verify(
    public.sign('{"name":"Alice"}'::json, 'example-secret'), 'wrong-secret');
-- f：签名不匹配。
```

### 三种 HMAC 算法

```sql
SELECT algorithm, (public.verify(
    public.sign('{"name":"Alice"}'::json, 'example-secret', algorithm),
    'example-secret', algorithm)).valid
FROM (VALUES ('HS256'::text), ('HS384'::text), ('HS512'::text)) AS a(algorithm);
```

### 时间声明

```sql
SELECT valid FROM public.verify(
    public.sign('{"exp":1}'::json, 'example-secret'), 'example-secret');
-- f：已过期。
SELECT valid FROM public.verify(
    public.sign('{"nbf":4102444800}'::json, 'example-secret'), 'example-secret');
-- 在 2100 年之前为 f：尚未到生效时间。
```

### 底层签名

```sql
SELECT public.algorithm_sign('header.payload', 'example-secret', 'HS256');
```

返回 Base64URL 格式的 HMAC 签名，不自动组装令牌。

### Base64URL 编解码

```sql
SELECT public.url_encode(convert_to('hello', 'UTF8'));
-- aGVsbG8
SELECT convert_from(public.url_decode('aGVsbG8'), 'UTF8');
-- hello
```

### 容错数值转换

```sql
SELECT public.try_cast_double('123.5');
SELECT public.try_cast_double('not-a-number');
-- 第二条返回 NULL。
```

## 删除扩展

```sql
DROP EXTENSION pgjwt;
```
