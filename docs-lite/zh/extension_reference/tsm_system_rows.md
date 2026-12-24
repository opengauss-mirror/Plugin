# tsm_system_rows

## 概述

tsm_system_rows 提供按目标行数进行的随机块采样，扩展版本为 1.0。数据充足时生成指定数量的可见行，不需要对全表执行随机排序。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 仅支持普通持久化 Astore 堆表。不支持 UStore、列存、分区、继承父表、segment/bucket、临时、UNLOGGED、压缩、加密及启用行级安全策略的表。
- 不支持 REPEATABLE、ctid/tableoid 等系统列及对采样结果执行 FOR UPDATE。
- 按块取样，同块行可能相关，不保证逐行独立等概率。
- 结果经 Function Scan 物化，受 work_mem 约束，必要时写入临时文件。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/tsm_system_rows` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/tsm_system_rows all install
```

在目标数据库执行以下语句：

```sql
CREATE EXTENSION tsm_system_rows;
```

## 接口参考

| 接口 | 说明 |
|---|---|
| tsm_system_rows_init() | 为当前连接启用 SYSTEM_ROWS 的 TABLESAMPLE 语法适配 |
| FROM table_name TABLESAMPLE SYSTEM_ROWS(n) | 从目标表生成至多 n 行 |
| system_rows(NULL::table_name, n) | 不经语法适配直接采样，返回目标表行类型的集合 |

n 为非负 bigint。0 返回空集合；负数或 NULL 报错；目标行数超过可见行数时返回全部可采样行。直接函数的首参用于指定目标表行类型，应传 `NULL::schema.table`，不能传普通标量类型。

每个新连接使用 TABLESAMPLE 前都需调用 init；无需 init 的直接函数适合自行管理初始化不便的连接。若查询中存在同名 CTE，请用 schema.table 限定物理表。调用者需有扩展 schema、函数权限及整表 SELECT 权限。

## 使用示例

```sql
CREATE TABLE sample_rows_example(id integer, payload text)
WITH (storage_type=astore);
INSERT INTO sample_rows_example
SELECT i, 'value-' || i FROM generate_series(1, 1000) AS i;

SELECT tsm_system_rows_init();
SELECT count(*) FROM sample_rows_example TABLESAMPLE SYSTEM_ROWS(10);
-- 10

SELECT * FROM system_rows(NULL::sample_rows_example, 5);
SELECT count(*) FROM sample_rows_example TABLESAMPLE SYSTEM_ROWS(10)
WHERE id > 500;
-- WHERE 在采样后执行，最后一条结果可能少于 10。
```

EXPLAIN 显示 Function Scan；保存到视图后，反解析结果显示函数调用形式。

### 零行、全表上限与执行计划

```sql
SELECT count(*) FROM system_rows(NULL::sample_rows_example, 0);
-- 0
SELECT count(*) FROM system_rows(NULL::sample_rows_example, 2000);
-- 1000：目标行数超过示例表行数时返回全部可采样行。
EXPLAIN SELECT * FROM sample_rows_example TABLESAMPLE SYSTEM_ROWS(10);
```

## 删除扩展

```sql
DROP EXTENSION tsm_system_rows;
```
