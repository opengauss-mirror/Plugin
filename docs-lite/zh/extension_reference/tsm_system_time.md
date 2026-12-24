# tsm_system_time

## 概述

tsm_system_time 提供按毫秒预算进行的随机块采样，扩展版本为 1.0。返回行数随缓存、硬件、行宽、负载和表大小变化。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 仅支持普通持久化 Astore 堆表。
- 不支持 UStore、列存、分区、继承父表、segment/bucket、临时、UNLOGGED、压缩、加密和启用行级安全策略的表。
- 不支持 REPEATABLE、系统列及采样结果 FOR UPDATE。
- 时间预算用于生成采样结果，在块边界检查；单块处理可能导致超出预算。外层表达式、排序和客户端取数时间不在此预算内。
- 使用 Function Scan 物化结果，可能溢写临时文件；按块取样不保证逐行独立等概率。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/tsm_system_time` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/tsm_system_time all install
```

在目标数据库执行以下语句：

```sql
CREATE EXTENSION tsm_system_time;
```

## 接口参考

| 接口 | 说明 |
|---|---|
| tsm_system_time_init() | 为当前连接启用 SYSTEM_TIME 的 TABLESAMPLE 语法适配 |
| FROM table_name TABLESAMPLE SYSTEM_TIME(ms) | 按毫秒预算生成采样结果 |
| system_time(NULL::table_name, ms) | 直接调用采样函数，返回目标表行类型的集合，无需 init |

ms 为非负 double precision 毫秒数。0 返回空集合；负数、NaN、NULL 报错；正无穷允许处理全部可访问块。首参的 NULL 仅用于指定表行类型。

每个新连接使用 TABLESAMPLE 前都需调用 init。CTE 与物理表同名时，用 schema.table 限定目标。调用者需有扩展 schema、函数权限及整表 SELECT 权限。

## 使用示例

```sql
CREATE TABLE sample_time_example(id integer, payload text)
WITH (storage_type=astore);
INSERT INTO sample_time_example
SELECT i, repeat('x', 100) FROM generate_series(1, 10000) AS i;

SELECT tsm_system_time_init();
SELECT count(*) FROM sample_time_example TABLESAMPLE SYSTEM_TIME(5);
SELECT * FROM system_time(NULL::sample_time_example, 1);
SELECT count(*) FROM sample_time_example TABLESAMPLE SYSTEM_TIME(0);
-- 最后一条返回 0；其他结果行数不固定。
```

需要限制整条 SQL 耗时时，另行使用数据库的 statement_timeout；采样预算不能替代语句超时。

### 直接函数的零预算与无穷预算

```sql
SELECT count(*) FROM system_time(NULL::sample_time_example, 0);
-- 0
SELECT count(*) FROM system_time(NULL::sample_time_example, 'Infinity'::float8);
-- 10000：无穷预算允许处理全部可访问块。
EXPLAIN SELECT * FROM sample_time_example TABLESAMPLE SYSTEM_TIME(5);
```

## 删除扩展

```sql
DROP EXTENSION tsm_system_time;
```
