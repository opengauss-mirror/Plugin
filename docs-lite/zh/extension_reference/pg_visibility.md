# pg_visibility

## 概述

pg_visibility 查询和核对可见性映射（VM）与堆页头标记，帮助诊断页可见性，扩展版本为 1.2。本次支持原生 all_visible 能力。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 原生 VM 没有 all_frozen 位；查询中的 all_frozen 列全部返回 NULL，pg_check_frozen 报 0A000。NULL 表示无此能力。
- 支持非分区 Astore 堆表、符合条件的 TOAST、物化视图、本会话临时表和 UNLOGGED 表。
- 不支持 UStore、列存、segment/bucket、分区寻址、其他会话临时表，以及无堆 VM 的索引、普通视图、序列、外表。
- pg_check_visible 仅支持主节点，不是通用数据损坏检查器。
- 清空 VM 是非事务物理操作，不随 SQL 回滚恢复；它不删除堆数据。
- 全部函数默认撤销 PUBLIC 执行权限，管理员可按需授权，不自动创建预定义监控角色。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/pg_visibility` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/pg_visibility all install
```

在目标数据库执行以下语句：

```sql
CREATE EXTENSION pg_visibility;
```

## 接口参考

| 函数 | 返回内容 |
|---|---|
| pg_visibility_map(regclass, blkno bigint) | 单页 all_visible、all_frozen |
| pg_visibility_map(regclass) | 全关系 blkno、all_visible、all_frozen 集合 |
| pg_visibility(regclass, blkno bigint) | 单页 VM 标志及页头 pd_all_visible |
| pg_visibility(regclass) | 全关系 blkno、VM 标志及 pd_all_visible 集合 |
| pg_visibility_map_summary(regclass) | all_visible 页数和 all_frozen；后者为 NULL |
| pg_check_visible(regclass) | 标为 all_visible 但发现可见性问题的 t_ctid 集合，健康关系返回空集合 |
| pg_check_frozen(regclass) | 本次不支持，报 0A000 |
| pg_truncate_visibility_map(regclass) | 清空 VM，返回 void，持 AccessExclusiveLock |

regclass 为目标关系，blkno 为从 0 开始的块号。检查函数和修改映射的权限应分别授予合适角色，避免把维护能力开放给一般查询用户。

## 使用示例

### 准备示例关系

在独立示例表上执行以下操作：

```sql
CREATE TABLE visibility_example(id integer) WITH (storage_type=astore);
INSERT INTO visibility_example SELECT generate_series(1, 1000);
VACUUM visibility_example;
```

### 查询单页与整表 VM

```sql
SELECT * FROM pg_visibility_map('visibility_example'::regclass, 0);
SELECT * FROM pg_visibility_map('visibility_example'::regclass);
```

### 同时检查堆页头标记

```sql
SELECT * FROM pg_visibility('visibility_example'::regclass, 0);
SELECT * FROM pg_visibility('visibility_example'::regclass);
```

对比 VM 的 all_visible 和页头的 pd_all_visible。all_frozen 始终为 NULL。

### 汇总与一致性检查

```sql
SELECT * FROM pg_visibility_map_summary('visibility_example'::regclass);
SELECT * FROM pg_check_visible('visibility_example'::regclass);
```

健康关系的 pg_check_visible 返回空集合。all_visible 受长事务、defer_csn_cleanup_time 和清理规则影响，VACUUM 后也不保证立即全部置位。

### 清空并重建映射

```sql
SELECT pg_truncate_visibility_map('visibility_example'::regclass);
SELECT * FROM pg_visibility_map_summary('visibility_example'::regclass);
VACUUM visibility_example;
SELECT * FROM pg_visibility_map_summary('visibility_example'::regclass);
```

清空 VM 不删除堆数据，但它是非事务物理操作，不能通过 ROLLBACK 恢复原映射。

### 冻结检查的当前限制

```sql
SELECT * FROM pg_check_frozen('visibility_example'::regclass);
-- 报 0A000：当前不支持 all_frozen。
```

此语句用于展示不支持的接口边界。

## 删除扩展

```sql
DROP EXTENSION pg_visibility;
```
