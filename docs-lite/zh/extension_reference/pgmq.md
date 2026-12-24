# pgmq

## 概述

pgmq 提供 SQL 消息队列，扩展版本为 1.5.1。消息与业务数据可在同一事务中提交；消费者领取消息时设置可见性超时，完成处理后删除或归档。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 使用固定 pgmq schema；队列与归档表显式使用 Astore，数据库默认 UStore 时也可安装。
- create_partitioned、convert_archive_partitioned 依赖未适配的 pg_partman，本次不支持分区队列。
- 可见性超时后未确认的消息可再次领取，不保证外部业务恰好处理一次。
- UNLOGGED 队列不保证异常恢复后消息仍完整保留。
- 函数按调用者权限执行，普通用户需获得相应 schema、函数、队列表、归档表和序列权限。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/pgmq` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/pgmq all install
```

本插件为纯 SQL 扩展，上述命令用于准备并安装扩展文件，不生成独立共享库。

在目标数据库执行以下语句：

```sql
CREATE EXTENSION pgmq;
```

## 接口参考

接口统一位于 pgmq schema，name/queue_name 为 text 队列名。

| 函数 | 功能与返回 |
|---|---|
| create(name)、create_non_partitioned(name) | 创建普通持久化队列，返回 void |
| create_unlogged(name) | 创建 UNLOGGED 队列 |
| send(name, msg[, headers][, delay]) | 发送 JSONB 消息，返回 bigint 消息 ID 集合；保留省略 headers、delay 的重载 |
| send_batch(name, msgs[, headers][, delay]) | 批量发送 JSONB 数组，返回消息 ID 集合 |
| read(name, vt integer, qty integer[, conditional jsonb]) | 原子领取至多 qty 条可见消息，vt 为本次隐藏秒数；conditional 默认空对象，非空时按消息 JSONB 包含关系过滤 |
| read_with_poll(name, vt, qty[, max_poll_seconds, poll_interval_ms, conditional]) | 无消息时轮询，达到等待时限或获得消息后返回 |
| set_vt(name, msg_id bigint, vt integer) | 修改指定消息的可见性超时，返回更新后的消息记录 |
| pop(name) | 领取并删除一条消息，返回消息记录集合 |
| delete(name, msg_id bigint) | 永久删除消息，返回 boolean |
| delete(name, msg_ids bigint[]) | 批量删除，返回实际删除的 ID 集合 |
| archive(name, msg_id bigint)、archive(name, msg_ids bigint[]) | 将消息移入归档，返回 boolean 或 ID 集合 |
| list_queues() | 返回队列清单 |
| metrics(name)、metrics_all() | 查询单队列或所有队列的指标 |
| purge_queue(name) | 清空活动队列，返回删除条数 |
| detach_archive(name) | 从扩展内部依赖中分离归档表，以便独立保留 |
| drop_queue(name[, partitioned boolean]) | 删除队列及所属对象；本期仅使用非分区队列 |

send 的 msg 为 JSONB；send_batch 的 msgs 为 JSONB[]，带 headers 的批量接口使用 JSONB[]。delay 可为 integer 秒数或 timestamptz 绝对时间，控制消息何时开始可见。

### 结果结构

| pgmq.message_record 字段 | 说明 |
|---|---|
| msg_id bigint | 消息编号 |
| read_ct integer | 累计领取次数 |
| enqueued_at timestamptz | 入队时间 |
| vt timestamptz | 下次可领取时间 |
| message jsonb、headers jsonb | 消息正文及可选元数据 |

metrics 返回 queue_name、queue_length、queue_visible_length、newest_msg_age_sec、oldest_msg_age_sec、total_messages、scrape_time。消息年龄以秒计。

并发消费者通过 FOR UPDATE SKIP LOCKED 避免同时领取同一锁定行。领取会更新 read_ct 和 vt；事务回滚撤销该次领取。业务处理时间超过 vt 时，应及时延长窗口或允许幂等重试。

## 使用示例

以下示例在同一个 gsql 连接中按顺序执行。`\gset` 保存实际返回编号，不能假定消息编号从 1 开始。

### 创建队列与名称检查

```sql
SELECT pgmq.validate_queue_name('orders');
SELECT pgmq.format_table_name('orders', 'q');
SELECT pgmq.create('orders');
SELECT pgmq.create_non_partitioned('orders_batch');
SELECT pgmq.create_unlogged('orders_cache');
SELECT * FROM pgmq.list_queues();
```

### 发送消息、消息头与延迟

```sql
SELECT msg_id AS order_id FROM pgmq.send(
    'orders', '{"order_id":1001}'::jsonb) AS t(msg_id) \gset
SELECT * FROM pgmq.send('orders', '{"order_id":1002}'::jsonb,
    '{"source":"web"}'::jsonb);
SELECT * FROM pgmq.send('orders', '{"order_id":1003}'::jsonb, 10);
SELECT * FROM pgmq.send('orders', '{"order_id":1004}'::jsonb,
    clock_timestamp() + interval '1 minute');
SELECT * FROM pgmq.send('orders', '{"order_id":1005}'::jsonb,
    '{"source":"web"}'::jsonb, 10);
SELECT * FROM pgmq.send('orders', '{"order_id":1006}'::jsonb,
    '{"source":"web"}'::jsonb, clock_timestamp() + interval '1 minute');
```

带整数的重载按秒延迟；timestamptz 重载指定绝对可见时间。

### 批量发送

```sql
SELECT * FROM pgmq.send_batch('orders_batch',
    ARRAY['{"id":1}'::jsonb, '{"id":2}'::jsonb]);
SELECT * FROM pgmq.send_batch('orders_batch',
    ARRAY['{"id":3}'::jsonb], ARRAY['{"source":"batch"}'::jsonb]);
SELECT * FROM pgmq.send_batch('orders_batch',
    ARRAY['{"id":4}'::jsonb], 10);
SELECT * FROM pgmq.send_batch('orders_batch',
    ARRAY['{"id":5}'::jsonb], clock_timestamp() + interval '1 minute');
SELECT * FROM pgmq.send_batch('orders_batch',
    ARRAY['{"id":6}'::jsonb], ARRAY['{"source":"batch"}'::jsonb], 10);
SELECT * FROM pgmq.send_batch('orders_batch',
    ARRAY['{"id":7}'::jsonb], ARRAY['{"source":"batch"}'::jsonb],
    clock_timestamp() + interval '1 minute');
```

消息数组与消息头数组按位置对应，返回每条消息的编号。

### 领取、轮询与调整可见性

```sql
SELECT * FROM pgmq.read('orders', 30, 1, '{"order_id":1001}'::jsonb);
SELECT * FROM pgmq.set_vt('orders', :order_id::bigint, 60);
SELECT * FROM pgmq.read_with_poll('orders', 30, 1, 2, 100,
    '{"order_id":1002}'::jsonb);
SELECT * FROM pgmq.pop('orders_batch');
```

read 隐藏消息但不删除；set_vt 延长处理窗口；read_with_poll 最多等待示例中的 2 秒。pop 领取后立即删除，适用于允许该确认方式的业务。

### 删除与归档

```sql
SELECT pgmq.archive('orders', :order_id::bigint);
SELECT id AS delete_id FROM pgmq.send(
    'orders', '{"action":"delete"}'::jsonb) AS t(id) \gset
SELECT pgmq.delete('orders', :delete_id::bigint);

CREATE TEMP TABLE queue_example_ids(id bigint) WITH (storage_type=astore);
INSERT INTO queue_example_ids
SELECT * FROM pgmq.send_batch('orders_batch',
    ARRAY['{"action":"archive-a"}'::jsonb, '{"action":"archive-b"}'::jsonb]);
SELECT * FROM pgmq.archive('orders_batch',
    (SELECT array_agg(id) FROM queue_example_ids));
TRUNCATE queue_example_ids;
INSERT INTO queue_example_ids
SELECT * FROM pgmq.send_batch('orders_batch',
    ARRAY['{"action":"delete-a"}'::jsonb, '{"action":"delete-b"}'::jsonb]);
SELECT * FROM pgmq.delete('orders_batch',
    (SELECT array_agg(id) FROM queue_example_ids));
DROP TABLE queue_example_ids;
```

### 指标与清空队列

```sql
SELECT * FROM pgmq.metrics('orders');
SELECT * FROM pgmq.metrics_all();
SELECT pgmq.purge_queue('orders_batch');
```

purge_queue 清空活动消息，不删除队列定义或归档。

### 分离归档与删除队列

```sql
SELECT pgmq.detach_archive('orders');
SELECT * FROM pgmq.a_orders;
SELECT pgmq.drop_queue('orders_cache', false);
SELECT pgmq.drop_queue('orders_batch');
```

detach_archive 将归档表从扩展依赖中分离，卸载扩展时归档表会保留。分离后不再对该队列调用 drop_queue。双参数 drop_queue 为保留的旧接口，新代码使用单参数形式。

### 分区接口的当前限制

以下两条用于说明接口边界，当前环境缺少配套的 pg_partman，均会报错，不能用于创建分区队列：

```sql
SELECT pgmq.create_partitioned('orders_partitioned', '10000', '100000');
SELECT pgmq.convert_archive_partitioned('orders', '10000', '100000', 10);
```

## 删除扩展

```sql
DROP EXTENSION pgmq;
```
