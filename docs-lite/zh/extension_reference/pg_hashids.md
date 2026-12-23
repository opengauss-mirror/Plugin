# pg_hashids

## 概述

pg_hashids 将非负整数或整数数组编码为短字符串，并支持解码还原，可用于对外展示订单号、资源编号等标识。扩展版本为 1.3，支持设置 salt、最短输出长度和自定义字符表。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 编码输入使用非负 bigint；数字数组不允许包含 NULL 元素。
- 解码时应使用与编码相同的 salt、最短长度和字符表。
- 自定义字符表至少包含 16 个不同字符，且不能包含空白字符。
- id_decode_once 用于只编码一个数字的场景；多个数字应使用 id_decode 还原为数组。
- 旧接口 hash_decode 返回 integer，不能用于 bigint 全范围的结果。
- 编码可以还原，不提供密码学加密或访问授权能力。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/pg_hashids` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/pg_hashids all install
```

在目标数据库执行以下语句：

```sql
CREATE EXTENSION pg_hashids;
```

## 函数参考

| 函数 | 返回类型 | 说明 |
|---|---|---|
| `id_encode(number bigint[, salt text, min_length integer, alphabet text])` | text | 将单个整数编码为字符串 |
| `id_encode(numbers bigint[][, salt text, min_length integer, alphabet text])` | text | 将多个整数整体编码为一个字符串 |
| `id_decode(code text[, salt text, min_length integer, alphabet text])` | bigint[] | 解码为整数数组，保留原数字顺序 |
| `id_decode_once(code text[, salt text, min_length integer, alphabet text])` | bigint | 将只包含一个数字的编码还原为整数 |
| `hash_encode(number bigint[, salt text, min_length integer])` | text | 保留的旧名称编码接口 |
| `hash_decode(code text, salt text, min_length integer)` | integer | 保留的旧名称解码接口，三个参数均需提供 |

方括号表示可通过函数重载逐项省略后续参数。salt 用于调整编码结果，省略时不使用 salt；min_length 为非负整数，指定输出长度下限，省略时为 0；alphabet 为输出使用的字符集合，省略时使用默认字母和数字字符表。最短长度不会截断编码，结果长度可随输入增长。

## 使用示例

### 单个编号编码

```sql
SELECT id_encode(1001::bigint);
-- 预期：jNl

SELECT id_encode(1234567::bigint, 'This is my salt');
-- 预期：Pdzxp

SELECT id_encode(1234567::bigint, 'This is my salt', 10);
-- 预期：PlRPdzxpR7

SELECT id_encode(1234567::bigint, 'This is my salt', 10,
                 'abcdefghijABCDxFGHIJ1234567890');
-- 预期：3GJ956J9B9
```

### 解码为数组

即使原始编号只有一个，id_decode 也返回 bigint[]。

```sql
SELECT id_decode('jNl');
-- 预期：{1001}

SELECT id_decode('Pdzxp', 'This is my salt');
-- 预期：{1234567}

SELECT id_decode('PlRPdzxpR7', 'This is my salt', 10);
-- 预期：{1234567}

SELECT id_decode('3GJ956J9B9', 'This is my salt', 10,
                 'abcdefghijABCDxFGHIJ1234567890');
-- 预期：{1234567}
```

### 解码为单个编号

```sql
SELECT id_decode_once('jNl');
-- 预期：1001

SELECT id_decode_once('Pdzxp', 'This is my salt');
-- 预期：1234567

SELECT id_decode_once('PlRPdzxpR7', 'This is my salt', 10);
-- 预期：1234567

SELECT id_decode_once('3GJ956J9B9', 'This is my salt', 10,
                      'abcdefghijABCDxFGHIJ1234567890');
-- 预期：1234567
```

### 编码和还原多个编号

```sql
SELECT id_decode(id_encode(ARRAY[1001, 1002, 1003]::bigint[]));
-- 预期：{1001,1002,1003}

SELECT id_decode(
    id_encode(ARRAY[1001, 1002, 1003]::bigint[], 'order-salt'),
    'order-salt');
-- 预期：{1001,1002,1003}

SELECT id_decode(
    id_encode(ARRAY[1001, 1002, 1003]::bigint[], 'order-salt', 16),
    'order-salt', 16);
-- 预期：{1001,1002,1003}

SELECT id_decode(
    id_encode(ARRAY[1001, 1002, 1003]::bigint[], 'order-salt', 16,
              'abcdefghijABCDxFGHIJ1234567890'),
    'order-salt', 16, 'abcdefghijABCDxFGHIJ1234567890');
-- 预期：{1001,1002,1003}
```

### 使用旧名称接口

```sql
SELECT hash_encode(1001::bigint);
-- 预期：jNl

SELECT hash_encode(1234567::bigint, 'This is my salt');
-- 预期：Pdzxp

SELECT hash_encode(1234567::bigint, 'This is my salt', 10);
-- 预期：PlRPdzxpR7

SELECT hash_decode('PlRPdzxpR7', 'This is my salt', 10);
-- 预期：1234567
```

## 删除扩展

```sql
DROP EXTENSION pg_hashids;
```
