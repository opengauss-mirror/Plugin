# index_advisor

## 概述

index_advisor 为单条查询尝试候选假想索引，对比规划成本并返回建议 DDL，扩展版本为 0.2.0。它依赖 hypopg，不创建真实索引。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 继承 hypopg 的条件：enable_global_plancache=off。
- 候选范围为有 SELECT 权限的普通持久化 Astore 表上、受支持类型的单列 btree 索引；跳过系统和扩展对象、已有对应单列索引及不支持存储。
- 接收单条待评估 SELECT，可含参数占位符；不接受拼接的多条 SQL。
- 建议来自当前统计信息和优化器估算，不穷举全部多列索引，也不保证实际查询耗时下降。
- 调用者已有的假想/隐藏索引会影响基线；需要纯真实索引基线时，先自行 reset/unhide。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/hypopg` 和 `contrib/index_advisor` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下分别编译安装：

```bash
make -C contrib/hypopg all install
make -C contrib/index_advisor all install
```

本插件为纯 SQL 扩展，上述命令用于准备并安装扩展文件，不生成独立共享库。

依赖 hypopg；上述第一条命令用于编译安装该依赖，已有匹配版本时可省略。

在目标数据库执行以下语句：

```sql
CREATE SCHEMA hypo;
CREATE EXTENSION hypopg WITH SCHEMA hypo;
CREATE EXTENSION index_advisor;
```

已创建 hypopg 时直接复用；顾问会查找其实际安装 schema。

## 接口参考

```sql
index_advisor(query text)
```

| 返回列 | 类型 | 说明 |
|---|---|---|
| startup_cost_before、startup_cost_after | jsonb | 候选索引前后的启动成本 |
| total_cost_before、total_cost_after | jsonb | 候选索引前后的总成本 |
| index_statements | text[] | 最终计划采用的候选索引 DDL |
| errors | text[] | 评估错误；成功时为空数组，失败时成本可为 NULL |

对参数化查询采用通用计划比较。调用完成或发生错误后，清理本次新建的候选索引、预备语句和参数改动，保留调用者此前的状态。

## 使用示例

```sql
CREATE TABLE advisor_example(id integer, payload text)
WITH (storage_type=astore);
INSERT INTO advisor_example
SELECT i, repeat('x', 100) FROM generate_series(1, 100000) AS i;
ANALYZE advisor_example;

SELECT * FROM public.index_advisor(
    'SELECT * FROM public.advisor_example WHERE id = 42');
SELECT * FROM public.index_advisor(
    'SELECT * FROM public.advisor_example WHERE id = $1');
```

检查 errors、前后成本和 index_statements。评估磁盘、写入维护成本及真实业务计划后，再由有权限的用户执行建议 DDL。

### 检查错误与调用后的会话状态

```sql
SELECT errors FROM public.index_advisor(
    'SELECT * FROM public.advisor_example WHERE missing_column = 1');
SELECT * FROM hypo.hypopg_list_indexes;
```

第一条的 errors 说明查询为何无法评估；第二条核对本次评估未遗留候选索引。调用前已有的假想索引仍会保留。

## 删除扩展

```sql
DROP EXTENSION index_advisor;
```
