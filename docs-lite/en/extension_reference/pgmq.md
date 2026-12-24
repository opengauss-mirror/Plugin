# pgmq

## Overview

pgmq provides SQL message queues, extension version 1.5.1. Messages and business data can commit in the same transaction. Consumers set a visibility timeout when claiming messages, then delete or archive them after processing.

## Limitations

- No manual configuration of `shared_preload_libraries` is required.
- Uses the fixed pgmq schema. Queue and archive tables explicitly use Astore, so installation also works when the database defaults to UStore.
- create_partitioned and convert_archive_partitioned depend on the unported pg_partman extension. Partitioned queues are unsupported in this port.
- Unacknowledged messages can be claimed again after their visibility timeout; exactly-once external processing is not guaranteed.
- UNLOGGED queues do not guarantee complete message retention after crash recovery.
- Functions execute with caller privileges. Ordinary users need the relevant schema, function, queue-table, archive-table, and sequence privileges.
- Dropping this extension is disabled by default. After you set `support_extended_features` to `on` and restart the instance, you can run `DROP EXTENSION` if no other objects depend on this extension.

## Installation

For build prerequisites, see [Setting up the Build Environment for openGauss Lite](https://docs.opengauss.org/en/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html). The following commands require an openGauss Lite source tree built with configure/Make.

Place `contrib/pgmq` from the [Plugin repository](https://atomgit.com/opengauss/Plugin) under `contrib` in that source tree. From the openGauss source root, build and install the extension separately:

```bash
make -C contrib/pgmq all install
```

This is a SQL-only extension. The commands prepare and install extension files without producing a separate shared library for this extension.

Run the following statements in the target database:

```sql
CREATE EXTENSION pgmq;
```

## Interface Reference

Interfaces are in the pgmq schema; name/queue_name is a text queue name.

| Function | Behavior and Result |
|---|---|
| create(name), create_non_partitioned(name) | Creates an ordinary persistent queue and returns void |
| create_unlogged(name) | Creates an UNLOGGED queue |
| send(name, msg[, headers][, delay]) | Sends a JSONB message and returns a set of bigint message IDs; overloads omitting headers/delay are retained |
| send_batch(name, msgs[, headers][, delay]) | Sends a JSONB array in bulk and returns a set of message IDs |
| read(name, vt integer, qty integer[, conditional jsonb]) | Atomically claims up to qty visible messages, hiding them for vt seconds. conditional defaults to an empty object; nonempty values filter by JSONB containment |
| read_with_poll(name, vt, qty[, max_poll_seconds, poll_interval_ms, conditional]) | Polls an empty queue until messages arrive or the wait limit is reached |
| set_vt(name, msg_id bigint, vt integer) | Changes a message's visibility timeout and returns its updated record |
| pop(name) | Claims and deletes one message, returning a set of message records |
| delete(name, msg_id bigint) | Permanently deletes a message and returns boolean |
| delete(name, msg_ids bigint[]) | Deletes messages in bulk and returns the IDs actually deleted |
| archive(name, msg_id bigint), archive(name, msg_ids bigint[]) | Moves messages to the archive and returns boolean or a set of IDs |
| list_queues() | Returns the queue list |
| metrics(name), metrics_all() | Returns metrics for one queue or all queues |
| purge_queue(name) | Clears the active queue and returns the number deleted |
| detach_archive(name) | Detaches the archive table from extension dependencies so it can be retained independently |
| drop_queue(name[, partitioned boolean]) | Removes the queue and its objects; only nonpartitioned queues are supported here |

send accepts a JSONB msg; send_batch accepts JSONB[] msgs, with JSONB[] headers for the corresponding batch interfaces. delay can be an integer number of seconds or an absolute timestamptz, controlling when messages become visible.

### Result Structure

| pgmq.message_record Field | Description |
|---|---|
| msg_id bigint | Message identifier |
| read_ct integer | Cumulative claim count |
| enqueued_at timestamptz | Enqueue time |
| vt timestamptz | Next time the message can be claimed |
| message jsonb, headers jsonb | Message body and optional metadata |

metrics returns queue_name, queue_length, queue_visible_length, newest_msg_age_sec, oldest_msg_age_sec, total_messages, and scrape_time. Message ages are in seconds.

Concurrent consumers use FOR UPDATE SKIP LOCKED to avoid claiming the same locked row. Claiming updates read_ct and vt; rolling back the transaction undoes the claim. If processing can exceed vt, extend the window promptly or allow idempotent retries.

## Examples

Run the examples sequentially in the same gsql connection. `\gset` saves actual returned identifiers; do not assume IDs start at 1.

### Queue Creation and Name Validation

```sql
SELECT pgmq.validate_queue_name('orders');
SELECT pgmq.format_table_name('orders', 'q');
SELECT pgmq.create('orders');
SELECT pgmq.create_non_partitioned('orders_batch');
SELECT pgmq.create_unlogged('orders_cache');
SELECT * FROM pgmq.list_queues();
```

### Sending Messages, Headers, and Delays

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

Integer overloads delay by seconds; timestamptz overloads specify an absolute visibility time.

### Batch Sending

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

The message and header arrays correspond by position. The call returns an identifier for each message.

### Claiming, Polling, and Visibility Changes

```sql
SELECT * FROM pgmq.read('orders', 30, 1, '{"order_id":1001}'::jsonb);
SELECT * FROM pgmq.set_vt('orders', :order_id::bigint, 60);
SELECT * FROM pgmq.read_with_poll('orders', 30, 1, 2, 100,
    '{"order_id":1002}'::jsonb);
SELECT * FROM pgmq.pop('orders_batch');
```

read hides messages without deleting them; set_vt extends the processing window. In this example, read_with_poll waits at most 2 seconds. pop deletes immediately after claiming and suits applications that accept this acknowledgment model.

### Deletion and Archiving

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

### Metrics and Queue Purging

```sql
SELECT * FROM pgmq.metrics('orders');
SELECT * FROM pgmq.metrics_all();
SELECT pgmq.purge_queue('orders_batch');
```

purge_queue removes active messages without removing queue definitions or archives.

### Detaching Archives and Dropping Queues

```sql
SELECT pgmq.detach_archive('orders');
SELECT * FROM pgmq.a_orders;
SELECT pgmq.drop_queue('orders_cache', false);
SELECT pgmq.drop_queue('orders_batch');
```

detach_archive removes the archive table from extension dependencies, preserving it when the extension is removed. Do not subsequently call drop_queue on that queue. The two-argument drop_queue is a retained legacy interface; new code should use the single-argument form.

### Current Limitations of Partitioning Interfaces

The following two statements illustrate interface boundaries. Without the required pg_partman extension, both raise errors and cannot create partitioned queues:

```sql
SELECT pgmq.create_partitioned('orders_partitioned', '10000', '100000');
SELECT pgmq.convert_archive_partitioned('orders', '10000', '100000', 10);
```

## Removing the Extension

```sql
DROP EXTENSION pgmq;
```
