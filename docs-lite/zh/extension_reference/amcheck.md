# amcheck

## 概述

amcheck 检查 Astore 表及其 B-tree 索引的结构和数据一致性，帮助定位潜在的数据损坏，扩展版本为 1.4。插件提供索引基础检查、父子页检查和表数据页检查，不执行数据修复。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 支持非分区 Astore 表、物化视图、TOAST 表及对应的有效 B-tree 索引，包括系统目录、本会话临时表、UNLOGGED 表、段页式和页压缩对象。
- 不支持 UStore、UBtree、列存、分区表及其索引、hash bucket 对象和其他索引方法；UBtree 可使用内置 `gs_index_verify()` 检查。
- `rootdescend` 仅支持 B-tree 版本 3，系统目录等版本 2 索引不能启用该选项。
- `bt_index_check` 和 `verify_heapam` 持 AccessShareLock，允许正常并发读写；`bt_index_parent_check` 持 ShareLock，会阻塞写入及 VACUUM，宜在维护窗口执行。
- TOAST 检查仅追踪普通磁盘 TOAST 指针，不追踪 bucket、LOB 和 huge 指针。行压缩元组仅进行页及元组头检查，不逐字段解析压缩内容。
- 恢复期间跳过 UNLOGGED 对象；父子页检查受恢复期间的 ShareLock 限制。
- 全部函数默认撤销 PUBLIC 执行权限，可按需授予指定角色 EXECUTE 权限；授权后不再额外检查目标表的 SELECT 权限。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/amcheck` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/amcheck all install
```

在目标数据库执行以下语句：

```sql
CREATE EXTENSION amcheck;
```

## 接口参考

### 索引检查

| 函数 | 功能 |
|---|---|
| `bt_index_check(index regclass)` | 检查页内排序、边界键、兄弟页链接及去重索引项等 |
| `bt_index_check(index regclass, heapallindexed boolean)` | 可增加表记录的索引覆盖检查 |
| `bt_index_check(index regclass, heapallindexed boolean, checkunique boolean)` | 可增加唯一索引的重复记录检查 |
| `bt_index_parent_check(index regclass)` | 在基础检查上增加父子页关系和下行链接检查 |
| `bt_index_parent_check(index regclass, heapallindexed boolean)` | 可增加表记录的索引覆盖检查 |
| `bt_index_parent_check(index regclass, heapallindexed boolean, rootdescend boolean)` | 可从根节点重新搜索叶页中的索引项 |
| `bt_index_parent_check(index regclass, heapallindexed boolean, rootdescend boolean, checkunique boolean)` | 可增加唯一索引的重复记录检查 |

`index` 为待检查的索引，未指定的布尔参数按 false 处理。检查通过时返回 void，发现损坏时报错。

- `heapallindexed=true`：核对表中应被索引的可见记录是否在索引中，支持表达式和部分索引。该检查使用 Bloom 过滤器，可能遗漏损坏。
- `rootdescend=true`：从根节点重新搜索索引项，进一步核对索引搜索路径。
- `checkunique=true`：检查唯一索引中是否存在可见的重复记录。

### 表数据页检查

```sql
verify_heapam(
    relation regclass,
    on_error_stop boolean DEFAULT false,
    check_toast boolean DEFAULT false,
    skip text DEFAULT 'none',
    startblock bigint DEFAULT NULL,
    endblock bigint DEFAULT NULL
)
```

检查数据页行指针、元组头、事务号范围、更新链及字段长度。

| 参数 | 说明 |
|---|---|
| `relation` | 待检查的表、物化视图或 TOAST 表 |
| `on_error_stop` | 为 true 时，在发现损坏的页面完成检查后停止扫描后续页，返回已收集的问题 |
| `check_toast` | 为 true 时，同时核对外部 TOAST 数据 |
| `skip` | `none` 检查全部指定页；`all-visible` 跳过可见性映射标记为全部可见的页；`all-frozen` 发出 NOTICE，仍检查全部指定页。取值不区分大小写 |
| `startblock`、`endblock` | 检查的起止块号，从 0 开始，包含两端；NULL 分别表示首块和末块，非空值须在对象实际块范围内 |

返回问题记录集合，包含 `blkno bigint`（块号）、`offnum integer`（页内元组位置）、`attnum integer`（字段编号）和 `msg text`（问题描述）。未发现问题时返回空集合。严重损坏可能使查询直接报错，不能保证所有问题都以记录返回。

## 使用示例

### 准备示例表

```sql
CREATE TABLE amcheck_example(id integer PRIMARY KEY, payload text)
WITH (storage_type=astore);
ALTER TABLE amcheck_example ALTER COLUMN payload SET STORAGE EXTERNAL;
INSERT INTO amcheck_example
SELECT i, repeat(md5(i::text), 300) FROM generate_series(1, 1000) AS i;
```

### 索引基础检查、索引覆盖及唯一性检查

```sql
-- 基础检查。
SELECT bt_index_check('amcheck_example_pkey');
-- 同时检查表记录的索引覆盖情况。
SELECT bt_index_check('amcheck_example_pkey', true);
-- 同时检查唯一索引中是否存在可见的重复记录。
SELECT bt_index_check('amcheck_example_pkey', true, true);
```

### 父子页及搜索路径检查

```sql
-- 检查父子页关系。
SELECT bt_index_parent_check('amcheck_example_pkey');
-- 同时检查表记录的索引覆盖情况。
SELECT bt_index_parent_check('amcheck_example_pkey', true);
-- 同时从根节点重新搜索索引项。
SELECT bt_index_parent_check('amcheck_example_pkey', true, true);
-- 同时检查唯一性。
SELECT bt_index_parent_check('amcheck_example_pkey', true, true, true);
```

以上索引检查语句正常完成且未报错，表示本次检查未发现问题。

### 表数据页及 TOAST 检查

```sql
SELECT * FROM verify_heapam('amcheck_example');
SELECT * FROM verify_heapam('amcheck_example', check_toast => true);
```

未发现问题时均返回空集合。

### 指定块范围和停止条件

```sql
-- 仅检查第 0 块；如发现损坏，完成该页检查后停止。
SELECT * FROM verify_heapam('amcheck_example',
    on_error_stop => true, startblock => 0, endblock => 0);
```

### 选择跳过的页面

```sql
VACUUM amcheck_example;
-- 跳过可见性映射标记为全部可见的页。
SELECT * FROM verify_heapam('amcheck_example', skip => 'all-visible');
-- 检查全部页面，为默认行为。
SELECT * FROM verify_heapam('amcheck_example', skip => 'none');
-- 发出 NOTICE，实际仍检查全部页面。
SELECT * FROM verify_heapam('amcheck_example', skip => 'all-frozen');
```

## 删除扩展

```sql
DROP EXTENSION amcheck;
```
