# pgaudit

## 概述

pgaudit 将会话和对象访问行为输出为结构化审计日志，扩展版本为 17.1。支持按命令类别、对象及角色选择审计内容，记录写入数据库服务端日志。

## 限制

- 需要管理员手动将 `pgaudit` 加入 `shared_preload_libraries`，并重启实例；内核须包含配套的函数访问通知和审计执行路径支持。
- 存在权限审计 hook 时，相关 OpFusion 快速路径回退常规执行器。即使 pgaudit.log=none，预加载后仍可能发生该回退，应按业务评估性能。
- 一次请求包含多条 SQL 时，审计文本可能包含整个请求字符串，不保证只截取当前子语句。
- 插件不增加数据库本身不支持的 SQL 语法，也不提供内建审计结果表。
- SQL 和参数日志可能包含敏感数据，需控制输出范围、查阅权限及保留时间。

## 安装

参考 [openGauss 编译指南](https://atomgit.com/opengauss/openGauss-server#编译)，准备已使用 configure/Make 方式完成编译的 openGauss 源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/pgaudit` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/pgaudit all install
```

内核须包含函数访问通知及权限审计执行路径支持。

需要管理员手动将 `pgaudit` 加入 `postgresql.conf` 的 `shared_preload_libraries` 列表，保留已有库名。以下仅展示本插件的配置项，修改后须重启实例：

```conf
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

pgaudit.log 可设为 none、all 或逗号分隔的类别，支持排除类别。SESSION 审计由类别选择，OBJECT 审计根据 pgaudit.role 所指定角色持有的表/列权限选择对象。

### 参数

以下参数由有权限的管理员设置，也可按角色配置。

| 参数 | 说明 |
|---|---|
| pgaudit.log | 会话审计类别，默认 none |
| pgaudit.role | 用于选择对象审计范围的角色 |
| pgaudit.log_catalog | 是否包含相关系统目录访问 |
| pgaudit.log_relation | 是否按关系展开日志 |
| pgaudit.log_statement | 是否输出 SQL 文本 |
| pgaudit.log_statement_once | 相同语句是否只输出一次文本 |
| pgaudit.log_parameter | 是否输出绑定参数 |
| pgaudit.log_parameter_max_size | 参数输出大小上限 |
| pgaudit.log_rows | 是否记录处理行数 |
| pgaudit.log_client | 是否同时向客户端输出，通常保持 off |
| pgaudit.log_level | 客户端输出启用时使用的消息级别 |

审计记录带 AUDIT 前缀，字段包括 SESSION/OBJECT、语句/子语句编号、类别、命令、对象类型与名称、SQL、参数以及可选行数。CSV 字段可能包含引号和逗号，分析程序应按 CSV 规则解析。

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
