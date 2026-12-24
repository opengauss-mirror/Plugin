# pgaudit

## 概述

pgaudit 将会话和对象访问行为输出为结构化审计日志，扩展版本为 17.1。支持按命令类别、对象及角色选择审计内容，记录写入数据库服务端日志。

## 限制

- 轻量版默认将 `disable_memory_stats` 设为 `on`。预加载 `pgaudit` 前，必须在 `postgresql.conf` 中将该参数设为 `off`，否则客户端连接可能挂起。
- 需要管理员手动将 `pgaudit` 加入 `shared_preload_libraries`，并重启实例；内核须包含配套的函数访问通知和审计执行路径支持。
- 存在权限审计 hook 时，相关 OpFusion 快速路径回退常规执行器。即使 pgaudit.log=none，预加载后仍可能发生该回退，应按业务评估性能。
- 一次请求包含多条 SQL 时，审计文本可能包含整个请求字符串，不保证只截取当前子语句。
- 插件不增加数据库本身不支持的 SQL 语法，也不提供内建审计结果表。
- SQL 和参数日志可能包含敏感数据，需控制输出范围、查阅权限及保留时间。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/pgaudit` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/pgaudit all install
```

内核须包含函数访问通知及权限审计执行路径支持。

需要管理员手动将 `pgaudit` 加入 `postgresql.conf` 的 `shared_preload_libraries` 列表，保留已有库名。同时将 `disable_memory_stats` 设为 `off`，保存配置后重启实例。

```conf
disable_memory_stats = off
shared_preload_libraries = 'pgaudit'
```

创建扩展前保持 pgaudit.log=none。

在目标数据库执行以下语句：

```sql
CREATE EXTENSION pgaudit;
```

## 配置参考

### 审计类别

| 类别 | 说明 |
|---|---|
| READ | SELECT、适用的读取及 COPY 操作 |
| WRITE | INSERT、UPDATE、DELETE 等写入 |
| FUNCTION | 函数调用，包括表达式中的函数执行 |
| ROLE | 角色、权限管理 |
| DDL | 对象定义操作 |
| MISC、MISC_SET | 其他适用操作及 SET 类语句 |

### 日志格式

审计记录带 AUDIT 前缀，字段包括 SESSION/OBJECT、语句/子语句编号、类别、命令、对象类型与名称、SQL、参数以及可选行数。CSV 字段可能包含引号和逗号，分析程序应按 CSV 规则解析。

## GUC 参数

管理员可以按会话或角色配置以下审计参数。

### pgaudit.log

**参数说明**：指定会话审计记录的语句类别。`none` 关闭会话审计，`all` 选择全部类别。对象审计的范围由 `pgaudit.role` 决定。

该参数属于SUSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：字符串，可使用 `none`、`all` 或用逗号分隔的类别列表。类别包括 `read`、`write`、`function`、`role`、`ddl`、`misc` 和 `misc_set`。在类别名前加 `-` 可排除该类别。

**默认值**：`none`

### pgaudit.role

**参数说明**：指定对象审计使用的角色。插件根据该角色拥有的表级和列级权限确定审计对象。

该参数属于SUSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：字符串，数据库角色名或空字符串。空字符串表示未指定审计角色。

**默认值**：空字符串（`''`）。

### pgaudit.log_catalog

**参数说明**：控制会话审计是否记录仅访问系统目录的语句。

该参数属于SUSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示记录符合审计条件且仅访问系统目录的语句。
- off表示忽略仅访问系统目录的语句，同时访问用户表的语句仍按审计类别处理。

**默认值**：on

### pgaudit.log_client

**参数说明**：控制是否在写入服务器日志的同时向客户端发送审计消息。

该参数属于SUSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示同时向客户端发送审计消息。
- off表示不向客户端发送审计消息。

**默认值**：off

### pgaudit.log_level

**参数说明**：指定 `pgaudit.log_client` 开启时审计消息的级别。关闭客户端输出时，消息级别固定为 `LOG`。`debug` 等同于 `debug2`。

该参数属于SUSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：字符串，`debug5`、`debug4`、`debug3`、`debug2`、`debug1`、`debug`、`info`、`notice`、`warning`、`log`。

**默认值**：`log`

### pgaudit.log_parameter

**参数说明**：控制是否在审计日志中记录 SQL 语句的绑定参数值。

该参数属于SUSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示在 `pgaudit.log_statement` 开启时记录绑定参数值。
- off表示不记录绑定参数值。

**默认值**：off

### pgaudit.log_parameter_max_size

**参数说明**：限制审计日志中单个变长绑定参数的长度，按字节计。`0` 表示不限制长度。超过上限时，插件用占位符代替整个参数值。

该参数属于SUSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：整型，`0`～`1073741823` 字节。

**默认值**：`0`

### pgaudit.log_relation

**参数说明**：控制会话审计是否为读写语句涉及的每个关系分别生成一条审计记录。

该参数属于SUSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示为语句涉及的每个关系分别生成一条会话审计记录。
- off表示按语句生成会话审计记录。

**默认值**：off

### pgaudit.log_rows

**参数说明**：控制审计记录是否包含语句返回或影响的行数。

该参数属于SUSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示记录语句返回或影响的行数。
- off表示不记录行数。

**默认值**：off

### pgaudit.log_statement

**参数说明**：控制审计记录是否包含 SQL 文本和绑定参数值。

该参数属于SUSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示记录 SQL 文本，是否记录绑定参数值由 `pgaudit.log_parameter` 决定。
- off表示不记录 SQL 文本和绑定参数值。

**默认值**：on

### pgaudit.log_statement_once

**参数说明**：控制同一语句编号和子语句编号对应的多条审计记录是否只输出一次 SQL 文本和参数。此参数仅影响已启用的日志内容。

该参数属于SUSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示仅在第一条审计记录中输出 SQL 文本和参数。
- off表示在每条审计记录中重复输出 SQL 文本和参数。

**默认值**：off

## 使用示例

### 会话审计与日志字段

在演示连接中临时开启客户端输出，日常使用通常从服务端日志读取：

```sql
SET pgaudit.log = 'all, -misc';
SET pgaudit.log_client = on;
SET pgaudit.log_level = notice;
SET pgaudit.log_relation = on;
SET pgaudit.log_statement = on;
SET pgaudit.log_statement_once = on;
SET pgaudit.log_rows = on;
SET pgaudit.log_catalog = off;
CREATE TABLE audit_example(id integer, payload text);
INSERT INTO audit_example VALUES (1, 'first');
SELECT * FROM audit_example;
UPDATE audit_example SET payload = 'updated' WHERE id = 1;
DELETE FROM audit_example WHERE id = 1;
```

查看 DDL、READ、WRITE 类记录、关系名、SQL 和处理行数。关闭 log_catalog 可减少系统目录查询日志。

### 函数与设置审计

```sql
SET pgaudit.log = 'function,misc_set';
CREATE FUNCTION audit_example_fn(integer) RETURNS integer
AS $$ BEGIN RETURN $1 + 1; END; $$ LANGUAGE plpgsql;
SELECT audit_example_fn(1);
SET application_name = 'audit-example';
DROP FUNCTION audit_example_fn(integer);
RESET application_name;
```

### 参数审计

```sql
SET pgaudit.log = 'read';
SET pgaudit.log_parameter = on;
SET pgaudit.log_parameter_max_size = 128;
PREPARE audit_lookup(integer) AS SELECT * FROM audit_example WHERE id = $1;
EXECUTE audit_lookup(1);
DEALLOCATE audit_lookup;
RESET pgaudit.log_parameter;
RESET pgaudit.log_parameter_max_size;
```

参数字段是否可见还取决于调用协议；应用通过扩展查询协议绑定参数时可检查绑定值和长度限制。不要用该选项记录实际秘密。

### 角色与对象审计

使用已存在的审计范围角色 audit_reader：

```sql
SET pgaudit.log = 'role';
GRANT SELECT ON audit_example TO audit_reader;
SET pgaudit.role = 'audit_reader';
SET pgaudit.log = 'none';
SELECT * FROM audit_example;
-- 产生 OBJECT 类 READ 记录。
RESET pgaudit.role;
SET pgaudit.log = 'role';
REVOKE SELECT ON audit_example FROM audit_reader;
```

授予 audit_reader 的权限用于选择对象审计范围，实际访问者仍需自身具备访问权限。

### DDL 与删除对象审计

```sql
SET pgaudit.log = 'ddl';
CREATE TABLE audit_ddl_example(id integer);
ALTER TABLE audit_ddl_example ADD COLUMN note text;
DROP TABLE audit_ddl_example;
SET pgaudit.log = 'none';
RESET pgaudit.log_relation;
RESET pgaudit.log_statement;
RESET pgaudit.log_statement_once;
RESET pgaudit.log_rows;
RESET pgaudit.log_catalog;
RESET pgaudit.log_client;
RESET pgaudit.log_level;
```

pgaudit_ddl_command_end 和 pgaudit_sql_drop 为事件触发器函数，由上述 DDL 和 DROP 操作自动调用，不直接作为普通 SQL 函数执行。

## 删除扩展

```sql
DROP EXTENSION pgaudit;
```
