# pg_prewarm

## 概述

pg_prewarm 主动读取关系文件页，预热操作系统缓存或数据库共享缓存。本次扩展版本为 1.2，提供手动预热功能。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 支持普通持久化 Astore 行存表和普通 btree 索引。
- 不支持 UStore、分区、列存、segment/bucket、临时、UNLOGGED、压缩、加密及 TOAST 表直接访问；不支持 init/bcm fork。
- 不提供 autoprewarm 后台保存缓存清单、重启恢复、相关函数和参数。
- 预热页面可能被后续负载淘汰；关系大小超过缓存容量时，不保证全部页面同时驻留。
- 调用者需有目标关系的 SELECT 权限。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/pg_prewarm` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/pg_prewarm all install
```

在目标数据库执行以下语句：

```sql
CREATE EXTENSION pg_prewarm;
```

## 函数参考

```sql
pg_prewarm(regclass, mode text DEFAULT 'buffer', fork text DEFAULT 'main',
           first_block bigint DEFAULT 0, last_block bigint DEFAULT NULL)
RETURNS bigint
```

| 参数 | 说明 |
|---|---|
| regclass | 目标表或索引，可用 `'schema.table'::regclass` 指定 |
| mode | buffer、read 或 prefetch |
| fork | 存在的 main、fsm 或 vm 文件分支，默认 main |
| first_block | 起始块号，从 0 开始，包含该块 |
| last_block | 结束块号，包含该块；NULL 表示关系分支的末块 |

返回处理的块数。空表和有效的反向范围返回 0；无效模式、缺失分支和越界块号报错。

| 模式 | 行为与返回值含义 |
|---|---|
| buffer | 同步访问数据库共享缓存；已缓存页面也计入处理块数 |
| read | 同步读取文件，预热操作系统缓存，不主动装入共享缓存 |
| prefetch | 发出操作系统异步预读提示；返回提示块数，不保证请求已完成或页面驻留 |

## 使用示例

```sql
CREATE TABLE prewarm_example(id integer, payload text)
WITH (storage_type=astore);
INSERT INTO prewarm_example
SELECT i, repeat('x', 100) FROM generate_series(1, 10000) AS i;

SELECT pg_prewarm('prewarm_example'::regclass);
SELECT pg_prewarm('prewarm_example'::regclass, 'read');
SELECT pg_prewarm('prewarm_example'::regclass, 'prefetch');
SELECT pg_prewarm('prewarm_example'::regclass, 'buffer', 'main', 0, 1);
-- 最后一条访问第 0、1 块，返回 2；实际关系须至少有两块。
```

预热不修改表内业务数据，也不承诺固定的查询加速比例。

### 预热索引与其他文件分支

```sql
CREATE INDEX prewarm_example_id_idx ON prewarm_example(id);
SELECT pg_prewarm('prewarm_example_id_idx'::regclass, 'buffer');
VACUUM prewarm_example;
SELECT pg_prewarm('prewarm_example'::regclass, 'read', 'fsm');
SELECT pg_prewarm('prewarm_example'::regclass, 'buffer', 'vm');
```

fsm、vm 分支须已存在；返回各分支处理的块数。

## 删除扩展

```sql
DROP EXTENSION pg_prewarm;
```
