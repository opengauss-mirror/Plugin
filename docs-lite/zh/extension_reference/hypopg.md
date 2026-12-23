# hypopg

## 概述

hypopg 在当前会话中登记假想索引，使 EXPLAIN 可以评估索引存在时的执行计划和估算成本。扩展版本为 1.4.1，不创建物理索引文件，也不直接加速真实查询。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 要求 enable_global_plancache=off，否则模块初始化报不支持。
- 支持普通非分区、非分桶 Astore 表上的 btree 假想索引，包括多列、唯一、表达式、部分索引、排序和 fillfactor。当前不支持 UStore、列存、分区、INCLUDE 和非 btree 假想索引。
- 仅普通 EXPLAIN 使用假想索引；实际 SELECT、EXECUTE 和 EXPLAIN ANALYZE 使用真实可执行计划。
- 唯一假想索引不会为真实写入提供唯一性约束。
- openGauss 有同名内置函数，必须通过扩展 schema 限定名称。本页统一使用 hypo。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/hypopg` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/hypopg all install
```

在目标数据库执行以下语句：

```sql
SHOW enable_global_plancache;
CREATE SCHEMA hypo;
CREATE EXTENSION hypopg WITH SCHEMA hypo;
```

## 接口参考

下表中的函数和视图均位于 hypo schema。

| 接口 | 返回与功能 |
|---|---|
| hypopg_create_index(sql text) | 解析 CREATE INDEX，返回 indexrelid、indexname |
| hypopg() | 列出本会话假想索引的名称、OID、表、列及定义元数据；indexprs/indpred 为序列化 text |
| hypopg_list_indexes 视图 | 列出假想索引及 schema、表、访问方法等信息 |
| hypopg_get_indexdef(oid) | 返回索引 DDL 文本 |
| hypopg_relation_size(oid) | 返回估算的索引字节数，不分配文件 |
| hypopg_drop_index(oid) | 删除一个假想索引，返回 boolean |
| hypopg_reset()、hypopg_reset_index() | 清理当前会话的假想索引 |
| hypopg_hide_index(oid) | 在本会话 EXPLAIN 中隐藏真实或假想索引 |
| hypopg_unhide_index(oid)、hypopg_unhide_all_indexes() | 恢复指定索引或清空隐藏状态 |
| hypopg_hidden_indexes()、hypopg_hidden_indexes 视图 | 查询隐藏索引 |
| hypopg_check_query(text) | 解析并校验供 index_advisor 使用的单条查询 |

假想与隐藏状态按会话隔离。存在这些状态时，EXPLAIN 前后会使会话缓存计划失效，保留预备语句定义，使其后续执行重新规划。

## GUC 参数

### hypopg.enabled

**参数说明**：控制 `EXPLAIN` 生成执行计划时是否考虑当前会话的假想索引和隐藏索引设置。

该参数属于USERSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示规划器考虑当前会话的假想索引和隐藏索引设置。
- off表示规划器忽略这两类设置。

**默认值**：on

### hypopg.use_real_oids

**参数说明**：控制是否使用系统分配的 OID 标识假想索引。启用后仍只创建假想索引，不分配物理索引存储。

该参数属于USERSET类型参数，请参考[表1](dolphin_resetting_parameters.md#zh-cn_topic_0283137176_zh-cn_topic_0237121562_zh-cn_topic_0059777490_t91a6f212010f4503b24d7943aed6d837)中对应设置方法进行设置。

**取值范围**：布尔型

- on表示使用系统分配的 OID。
- off表示使用插件生成的模拟 OID。

**默认值**：off

## 使用示例

### 创建和检查假想索引

以下示例在同一个 gsql 连接中依次执行，使用 `\gset` 保存函数返回的索引编号。

```sql
CREATE TABLE hypo_example(id integer, payload text)
WITH (storage_type=astore);
INSERT INTO hypo_example
SELECT i, repeat('x', 100) FROM generate_series(1, 100000) AS i;
ANALYZE hypo_example;

SELECT hypo.hypopg_check_query(
    'SELECT * FROM public.hypo_example WHERE id = 42');
EXPLAIN SELECT * FROM hypo_example WHERE id = 42;
SELECT indexrelid AS hypo_id FROM hypo.hypopg_create_index(
    'CREATE INDEX ON public.hypo_example(id)') \gset
SELECT * FROM hypo.hypopg();
SELECT * FROM hypo.hypopg_list_indexes;
SELECT hypo.hypopg_get_indexdef(:hypo_id::oid);
SELECT hypo.hypopg_relation_size(:hypo_id::oid);
EXPLAIN SELECT * FROM hypo_example WHERE id = 42;
```

对比两次计划及估算成本；索引大小是估算值，没有创建物理文件。

### 开关与真实执行

```sql
SET hypopg.enabled = off;
EXPLAIN SELECT * FROM hypo_example WHERE id = 42;
SET hypopg.enabled = on;
EXPLAIN SELECT * FROM hypo_example WHERE id = 42;
EXPLAIN ANALYZE SELECT * FROM hypo_example WHERE id = 42;
SELECT count(*) FROM hypo_example WHERE id = 42;
SHOW hypopg.use_real_oids;
```

EXPLAIN ANALYZE 和真实查询不使用假想索引。use_real_oids 控制后续假想索引的编号分配方式。

### 隐藏和恢复索引

```sql
SELECT hypo.hypopg_hide_index(:hypo_id::oid);
SELECT * FROM hypo.hypopg_hidden_indexes();
SELECT * FROM hypo.hypopg_hidden_indexes;
EXPLAIN SELECT * FROM hypo_example WHERE id = 42;
SELECT hypo.hypopg_unhide_index(:hypo_id::oid);

CREATE INDEX hypo_example_real_idx ON hypo_example(id);
SELECT hypo.hypopg_hide_index('hypo_example_real_idx'::regclass::oid);
EXPLAIN SELECT * FROM hypo_example WHERE id = 42;
SELECT hypo.hypopg_unhide_all_indexes();
```

隐藏仅影响当前会话的 EXPLAIN，不删除真实索引，也不改变真实查询的执行能力。

### 索引定义与编号分配

```sql
SET hypopg.use_real_oids = on;
SELECT * FROM hypo.hypopg_create_index(
    'CREATE UNIQUE INDEX ON public.hypo_example(id, payload) WITH (fillfactor=80)');
SELECT * FROM hypo.hypopg_create_index(
    'CREATE INDEX ON public.hypo_example((lower(payload))) WHERE id > 100');
SELECT * FROM hypo.hypopg_create_index(
    'CREATE INDEX ON public.hypo_example(id DESC NULLS LAST)');
SELECT * FROM hypo.hypopg_list_indexes;
RESET hypopg.use_real_oids;
```

依次演示多列唯一索引与存储参数、表达式与部分索引、排序选项。唯一假想索引不约束实际写入。

### 删除与清理

```sql
SELECT hypo.hypopg_drop_index(:hypo_id::oid);
SELECT * FROM hypo.hypopg_create_index(
    'CREATE INDEX ON public.hypo_example(payload)');
SELECT hypo.hypopg_reset_index();
SELECT * FROM hypo.hypopg_create_index(
    'CREATE INDEX ON public.hypo_example(id)');
SELECT hypo.hypopg_reset();
SELECT * FROM hypo.hypopg_list_indexes;
```

最后一次查询应无假想索引记录。

## 删除扩展

```sql
DROP EXTENSION hypopg;
```
