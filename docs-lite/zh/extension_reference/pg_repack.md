# pg_repack

## 概述

pg_repack 通过重写表和索引回收膨胀空间，版本为 1.5.2。它由数据库扩展和独立命令行客户端组成，可在业务继续读写时复制存量数据、记录并回放增量，最后交换物理文件。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 以管理员身份执行重组。
- 整表重组要求普通持久化 Astore 堆表具有主键，或满足要求的非空唯一键；支持普通 btree 索引，包括复合键、表达式和部分索引。
- 不支持 UStore、分区、列存、segment/bucket、临时、UNLOGGED、加密、账本、压缩、继承父表、OIDs/UIDs、物化视图日志及非 btree/INCLUDE 索引。
- 初始化及最终交换阶段仍需短时排他锁；重组不是完全无锁操作。
- 需为影子表、索引和增量日志准备额外磁盘空间。高写入负载可能延长追赶时间。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/pg_repack` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/pg_repack all install
```

客户端与服务端插件版本须一致，运行时需配套 libpq。

在目标数据库执行以下语句：

```sql
CREATE EXTENSION pg_repack;
SELECT repack.version();
```

## 使用参考

### 常用客户端参数

在操作系统终端运行 pg_repack；连接参数与目标数据库一致。

| 参数 | 说明 |
|---|---|
| -h、-p、-U、-d | 主机或 socket 目录、端口、角色、数据库 |
| -t、--table | 选择目标表，可重复指定 |
| -c、--schema | 选择 schema 中的表 |
| -n、--no-order | 不按索引顺序重排，仅去除膨胀 |
| -o、--order-by | 按给定列或表达式排序重写 |
| -x、--only-indexes | 仅重建目标表的索引 |
| -i、--index | 选择指定索引 |
| -j、--jobs | 并行处理适用索引工作的连接数 |
| -s、--tablespace | 为重组结果指定表空间 |
| -S、--moveidx | 配合表空间选择移动索引 |
| -T、--wait-timeout | 锁等待超时，单位秒 |
| -D、--no-kill-backend | 不取消或终止阻塞重组的其他会话 |
| --dry-run | 显示计划处理对象，不执行重组 |

其他参数可通过 `pg_repack --help` 查看。不带 -n/-o 时按工具所选索引规则重排；未指定 ORDER BY 的 SQL 查询仍不保证结果顺序。

## 使用示例

### 版本与示例数据

在 gsql 中执行：

```sql
SELECT repack.version();
SELECT repack.version_sql();
CREATE TABLE repack_example(id integer PRIMARY KEY, payload text)
WITH (storage_type=astore);
INSERT INTO repack_example
SELECT i, repeat('x', 100) FROM generate_series(1, 10000) AS i;
CREATE INDEX repack_payload_idx ON repack_example(payload);
CREATE INDEX repack_expr_idx ON repack_example((lower(payload)));
CREATE INDEX repack_partial_idx ON repack_example(id) WHERE id > 5000;
DELETE FROM repack_example WHERE id % 2 = 0;
```

### 预览与整表重组

以下在终端执行，连接信息按实际环境替换：

```bash
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -t public.repack_example --dry-run
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -t public.repack_example -n -j 2 -D -T 10
```

第一条只预览；第二条不按索引排序重写，等待锁超过 10 秒时不取消其他会话。

### 按列排序重写

```bash
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -t public.repack_example -o 'id DESC' -D
```

物理布局按指定表达式重排，普通 SELECT 的返回顺序仍由查询自身的 ORDER BY 决定。

### 重建全部索引或指定索引

```bash
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -t public.repack_example -x -j 2 -D
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -i public.repack_payload_idx -D
```

前者处理目标表的索引，后者仅处理指定索引，不整表重写。

### 按 schema 选择对象

```bash
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -c public --dry-run
```

确认对象范围后去掉 --dry-run 才会执行。

### 移动表和索引到表空间

以下要求已创建 example_ts，并具备对应表空间权限：

```bash
pg_repack -h 127.0.0.1 -p 5432 -U dbadmin -d exampledb \
  -t public.repack_example -s example_ts -S -D
```

-s 指定表空间，-S 同时移动索引；省略 -S 时按工具默认规则处理索引表空间。

### 核对重组结果

```sql
SELECT count(*) FROM repack_example;
-- 5000
SELECT indexname, indexdef FROM pg_indexes WHERE tablename = 'repack_example';
```

业务数据和原表 OID 保持，物理文件布局变化。遇锁超时跳过对象时，客户端仍可能成功退出，应同时检查日志。

重组流程会自动调用 repack schema 的建表、增量回放、交换和清理等内部函数；这些函数依赖客户端持锁及临时对象，不单独调用。整表、仅索引和排序示例覆盖其对应流程。

### 权限与并发

repack schema 中的函数用于客户端内部协调，默认不向 PUBLIC 开放。重组期间避免对目标表执行冲突 DDL。取消操作后先检查客户端日志及临时对象状态，再决定是否重试。

## 删除扩展

```sql
DROP EXTENSION pg_repack;
```
