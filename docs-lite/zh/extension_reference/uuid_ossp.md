# uuid-ossp

## 概述

uuid-ossp 提供 UUID 生成函数和标准命名空间常量，扩展版本为 1.1。返回值使用 openGauss 原生 uuid 类型，可用于主键或列默认值。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- v1 使用时间和节点信息，可能暴露节点相关信息；需要避免采用真实网卡地址时可使用 v1mc。
- v3/v5 按名称的原始编码字节生成，不进行大小写或 Unicode 归一化，也不用于秘密保护。
- 随机 UUID 不替代数据库唯一约束。
- A 兼容模式默认将空字符串转换为 NULL，严格函数相应返回 NULL。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

在 openEuler 上编译 `uuid-ossp` 前，请以 root 用户执行以下命令，安装 `libuuid` 开发文件。

```bash
yum install -y util-linux-devel
```

部署插件的服务器需具备支持 MD5 和 SHA-1 UUID 接口的 `libuuid` 运行库（`libuuid.so.1`）。openEuler 通常已预装该运行库。

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/uuid-ossp` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/uuid-ossp all install
```

在目标数据库执行以下语句：

```sql
CREATE EXTENSION "uuid-ossp";
```

## 函数参考

| 函数 | 返回类型 | 说明 |
|---|---|---|
| uuid_generate_v1() | uuid | 基于时间和节点生成版本 1 UUID |
| uuid_generate_v1mc() | uuid | 生成版本 1 UUID，使用随机 multicast 节点标识 |
| uuid_generate_v3(namespace uuid, name text) | uuid | 对命名空间和名称做 MD5 命名生成，同一输入结果相同 |
| uuid_generate_v4() | uuid | 生成随机的版本 4 UUID |
| uuid_generate_v5(namespace uuid, name text) | uuid | 对命名空间和名称做 SHA-1 命名生成，同一输入结果相同 |
| uuid_nil() | uuid | 返回全零 UUID |
| uuid_ns_dns() | uuid | DNS 命名空间 |
| uuid_ns_url() | uuid | URL 命名空间 |
| uuid_ns_oid() | uuid | ISO OID 命名空间 |
| uuid_ns_x500() | uuid | X.500 命名空间 |

namespace 用于区分不同名称空间；name 是在该空间内需要映射的名称。v3 和 v5 使用不同散列算法，相同名称在两种算法下得到不同结果。

## 使用示例

### 生成不同版本的 UUID

```sql
SELECT uuid_generate_v1();
SELECT uuid_generate_v1mc();
SELECT uuid_generate_v3(uuid_ns_dns(), 'www.widgets.com');
-- 3d813cbb-47fb-32ba-91df-831e1593ac29
SELECT uuid_generate_v4();
SELECT uuid_generate_v5(uuid_ns_dns(), 'www.widgets.com');
-- 21f7f8de-8051-5b89-8680-0195ef798b6a
```

v1、v1mc 和 v4 的结果每次不同；v3、v5 在输入相同时返回相同结果。

### 空值常量与命名空间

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

### 用作列默认值

```sql
CREATE TABLE uuid_example (
    id uuid PRIMARY KEY DEFAULT uuid_generate_v4(), name text
);
INSERT INTO uuid_example(name) VALUES ('example');
SELECT * FROM uuid_example;
```

插入时省略 id 列会生成随机 UUID。

## 删除扩展

```sql
DROP EXTENSION "uuid-ossp";
```
