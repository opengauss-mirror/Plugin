#!/usr/bin/env python3
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# Plugin is licensed under Mulan PSL v2.
# You can use this software according to the terms and conditions of the Mulan PSL v2.
# You may obtain a copy of Mulan PSL v2 at:
#          http://license.coscl.org.cn/MulanPSL2
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
# EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
# MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
# See the Mulan PSL v2 for more details.

"""Integration checks against a dedicated, disposable openGauss database.

Uses the installed libpq through ctypes; no Python database driver is required.
Use the target openGauss installation's tools and GAUSSHOME. Set
REPACK_TEST_SOCKET, REPACK_TEST_PORT and REPACK_TEST_LOGDIR explicitly.
Never point this at a database containing user data.
"""
import ctypes as c
import json
import os
import re
from pathlib import Path
import subprocess
import threading
import time

for setting in ("REPACK_TEST_SOCKET", "REPACK_TEST_PORT", "REPACK_TEST_LOGDIR"):
    if not os.environ.get(setting, "").strip():
        raise SystemExit("Set %s for the dedicated test instance" % setting)

SOCKET = os.environ["REPACK_TEST_SOCKET"]
PORT = os.environ["REPACK_TEST_PORT"]
DATABASE = os.environ.get("REPACK_TEST_DB", "repack_verify")
LOGDIR = Path(os.environ["REPACK_TEST_LOGDIR"])
LOGDIR.mkdir(parents=True, exist_ok=True)
pq = c.CDLL(str(Path(os.environ["GAUSSHOME"]) / "lib/libpq.so"))
for name, args, result in [
    ("PQconnectdb", [c.c_char_p], c.c_void_p),
    ("PQstatus", [c.c_void_p], c.c_int),
    ("PQexec", [c.c_void_p, c.c_char_p], c.c_void_p),
    ("PQresultStatus", [c.c_void_p], c.c_int),
    ("PQntuples", [c.c_void_p], c.c_int),
    ("PQnfields", [c.c_void_p], c.c_int),
    ("PQgetvalue", [c.c_void_p, c.c_int, c.c_int], c.c_char_p),
    ("PQerrorMessage", [c.c_void_p], c.c_char_p),
    ("PQresultErrorMessage", [c.c_void_p], c.c_char_p),
    ("PQclear", [c.c_void_p], None),
    ("PQfinish", [c.c_void_p], None),
]:
    fn = getattr(pq, name)
    fn.argtypes, fn.restype = args, result


class Connection:
    def __init__(self, app="repack_test"):
        self.ptr = pq.PQconnectdb(("host=%s port=%s dbname=%s application_name=%s" %
                                  (SOCKET, PORT, DATABASE, app)).encode())
        if pq.PQstatus(self.ptr) != 0:
            raise RuntimeError(pq.PQerrorMessage(self.ptr).decode())

    def sql(self, sql):
        result = pq.PQexec(self.ptr, sql.encode())
        try:
            if pq.PQresultStatus(result) not in (1, 2):
                raise RuntimeError(pq.PQresultErrorMessage(result).decode() + "\nSQL: " + sql)
            return [[pq.PQgetvalue(result, i, j).decode()
                     for j in range(pq.PQnfields(result))]
                    for i in range(pq.PQntuples(result))]
        finally:
            pq.PQclear(result)

    def scalar(self, sql):
        return self.sql(sql)[0][0]

    def close(self):
        pq.PQfinish(self.ptr)


def repack(table, label, extra=(), success=True):
    with (LOGDIR / (label + ".log")).open("w") as log:
        result = subprocess.run(["pg_repack", "-h", SOCKET, "-p", PORT, "-d", DATABASE,
                                 "-t", table, "-e"] + ([] if "-o" in extra else ["-n"]) + list(extra),
                                stdout=log, stderr=subprocess.STDOUT, timeout=120)
    if success and result.returncode:
        raise AssertionError("%s failed: see %s" % (label, LOGDIR / (label + ".log")))
    if not success and not result.returncode:
        raise AssertionError(label + " unexpectedly succeeded")


def same_rows(db, left, right):
    assert db.scalar("SELECT count(*) FROM ((SELECT * FROM %s EXCEPT ALL SELECT * FROM %s) "
                     "UNION ALL (SELECT * FROM %s EXCEPT ALL SELECT * FROM %s)) differences" %
                     (left, right, right, left)) == "0", "row mismatch: " + left


def no_leftovers(db):
    assert db.scalar("SELECT count(*) FROM pg_class c JOIN pg_namespace n ON n.oid=c.relnamespace "
                     "WHERE n.nspname='repack' AND c.relkind IN ('r','i','S')") == "0"
    assert db.scalar("SELECT count(*) FROM pg_trigger WHERE tgname='repack_trigger'") == "0"


def check_lock_timeout(db):
    locker = Connection("repack_test_locker")
    try:
        locker.sql("BEGIN; LOCK TABLE repack_test.toast_case IN ACCESS SHARE MODE")
        started = time.monotonic()
        repack("repack_test.toast_case", "lock-timeout-no-kill", ("-T", "1", "-D"))
        assert time.monotonic() - started < 15
        assert "timed out, do not cancel conflicting backends" in (LOGDIR / "lock-timeout-no-kill.log").read_text()
    finally:
        locker.sql("ROLLBACK")
        locker.close()
    same_rows(db, "repack_test.toast_case", "repack_test.toast_expected")
    no_leftovers(db)


def main():
    db = Connection()
    summary = {}
    # Dedicated test schema is the only area removed by reruns.
    db.sql("DROP SCHEMA IF EXISTS repack_test CASCADE; CREATE SCHEMA repack_test")
    db.sql("""
      CREATE TABLE repack_test.toast_case(id int PRIMARY KEY, tag text, payload text,
        obsolete int) WITH(storage_type=astore);
      INSERT INTO repack_test.toast_case
        SELECT i, 'tag-'||i, (SELECT string_agg(md5((i*1000+j)::text),'')
        FROM generate_series(1,360) j), i FROM generate_series(1,2400) i;
      ALTER TABLE repack_test.toast_case DROP COLUMN obsolete;
      CREATE INDEX toast_tag_idx ON repack_test.toast_case(lower(tag));
      CREATE INDEX toast_partial_idx ON repack_test.toast_case(id DESC) WHERE id>100;
      DELETE FROM repack_test.toast_case WHERE id%3<>0;
      CREATE TABLE repack_test.toast_expected AS SELECT * FROM repack_test.toast_case;
      CREATE VIEW repack_test.toast_view AS SELECT * FROM repack_test.toast_case;
    """)
    before_oid = db.scalar("SELECT 'repack_test.toast_case'::regclass::oid")
    before_size = int(db.scalar("SELECT pg_total_relation_size('repack_test.toast_case')"))
    repack("repack_test.toast_case", "toast-dropped-expression-partial", ("-j", "2"))
    same_rows(db, "repack_test.toast_case", "repack_test.toast_expected")
    same_rows(db, "repack_test.toast_view", "repack_test.toast_expected")
    assert before_oid == db.scalar("SELECT 'repack_test.toast_case'::regclass::oid")
    after_size = int(db.scalar("SELECT pg_total_relation_size('repack_test.toast_case')"))
    assert after_size < before_size * 0.65
    db.sql("SET enable_seqscan=off")
    assert db.scalar("SELECT count(*) FROM repack_test.toast_case WHERE lower(tag)='tag-300'") == "1"
    db.sql("RESET enable_seqscan")
    no_leftovers(db)
    summary["toast_multiple_indexes_dropped_columns_view_oid"] = {
        "passed": True, "bytes_before": before_size, "bytes_after": after_size}

    db.sql("""
      CREATE TABLE repack_test.online_case(id int PRIMARY KEY, rev int NOT NULL,
        payload text) WITH(storage_type=astore);
      INSERT INTO repack_test.online_case
        SELECT i,0,repeat(md5(i::text),10) FROM generate_series(1,300000) i;
      CREATE INDEX online_rev_idx ON repack_test.online_case(rev,id);
      CREATE TABLE repack_test.online_expected AS SELECT * FROM repack_test.online_case;
      ALTER TABLE repack_test.online_expected ADD PRIMARY KEY(id);
      DELETE FROM repack_test.online_case WHERE id%5=0;
      DELETE FROM repack_test.online_expected WHERE id%5=0;
    """)
    oid = db.scalar("SELECT 'repack_test.online_case'::regclass::oid")
    writer_errors, committed = [], []
    stop_writer = threading.Event()

    def writer():
        conn = Connection("repack_concurrent_writer")
        try:
            deadline = time.monotonic() + 30
            while conn.scalar("SELECT count(*) FROM pg_trigger WHERE tgrelid=%s AND tgname='repack_trigger'" % oid) == "0":
                if stop_writer.is_set():
                    return
                if time.monotonic() > deadline:
                    raise AssertionError("did not observe repack trigger")
                time.sleep(0.01)
            # Each pair of identical changes commits atomically to the real
            # table and the independent reference table. Repack never touches
            # the reference. Primary-key changes exercise UPDATE log replay.
            for i in range(1, 181):
                key, inserted = i * 5 + 1, 400000 + i
                commands = ["BEGIN"]
                for table in ("online_case", "online_expected"):
                    name = "repack_test." + table
                    commands.extend([
                        "UPDATE %s SET rev=rev+1,payload='updated-%d',id=id+1000000 WHERE id=%d" % (name, i, key),
                        "INSERT INTO %s VALUES(%d,1,'inserted-%d')" % (name, inserted, i),
                        "DELETE FROM %s WHERE id=%d" % (name, i * 5 + 2),
                    ])
                commands.extend(["COMMIT", "SELECT pg_sleep(0.003)"])
                conn.sql(";".join(commands))
                committed.append(i)
        except Exception as exc:
            writer_errors.append(str(exc))
        finally:
            conn.close()

    worker = threading.Thread(target=writer)
    worker.start()
    try:
        repack("repack_test.online_case", "concurrent-dml", ("-j", "2", "--apply-count", "37", "--switch-threshold", "10", "-E", "DEBUG"))
    except Exception:
        stop_writer.set()
        worker.join(timeout=40)
        raise
    worker.join(timeout=40)
    assert not worker.is_alive() and not writer_errors, writer_errors
    assert len(committed) == 180
    replayed = sum(int(n) for n in re.findall(r"applied (\d+) changes", (LOGDIR / "concurrent-dml.log").read_text()))
    assert replayed > 0, "concurrent test did not exercise change-log replay"
    same_rows(db, "repack_test.online_case", "repack_test.online_expected")
    no_leftovers(db)
    summary["concurrent_insert_delete_update_primary_key"] = {"passed": True, "writer_transactions": len(committed), "log_records_replayed": replayed}

    # Cancel an actual INSERT/copy statement, then verify the source and all
    # cleanup objects. This tests a failure after trigger setup has committed.
    db.sql("CREATE TABLE repack_test.cancel_case WITH(storage_type=astore) AS "
           "SELECT * FROM repack_test.online_case; ALTER TABLE repack_test.cancel_case ADD PRIMARY KEY(id)")
    cancel_oid = db.scalar("SELECT 'repack_test.cancel_case'::regclass::oid")
    with (LOGDIR / "cancel-copy.log").open("w") as log:
        proc = subprocess.Popen(["pg_repack", "-h", SOCKET, "-p", PORT, "-d", DATABASE,
                                 "-t", "repack_test.cancel_case", "-n", "-e"], stdout=log, stderr=subprocess.STDOUT)
        cancelled = False
        deadline = time.monotonic() + 30
        while proc.poll() is None and time.monotonic() < deadline:
            pids = db.sql("SELECT pid FROM pg_stat_activity WHERE application_name='pg_repack' "
                          "AND strpos(query,'INSERT INTO repack.table_%s ')>0 AND state='active'" % cancel_oid)
            if pids:
                assert db.scalar("SELECT pg_cancel_backend(%s)" % pids[0][0]) == "t"
                cancelled = True
                break
            time.sleep(0.005)
        code = proc.wait(timeout=40)
    assert cancelled and code != 0, "copy cancellation was not exercised"
    same_rows(db, "repack_test.cancel_case", "repack_test.online_expected")
    no_leftovers(db)
    # Retry proves that cleanup did not leave a blocking trigger or lock.
    repack("repack_test.cancel_case", "retry-after-cancel")
    same_rows(db, "repack_test.cancel_case", "repack_test.online_expected")
    no_leftovers(db)
    summary["cancel_during_copy_cleanup_and_retry"] = True

    db.sql('''
      CREATE TABLE repack_test."Quoted Table"("Key A" int, "Key B" text, value text,
        PRIMARY KEY("Key A","Key B")) WITH(storage_type=astore);
      INSERT INTO repack_test."Quoted Table" SELECT i,'key-'||i,NULL FROM generate_series(1,1000)i;
      DELETE FROM repack_test."Quoted Table" WHERE "Key A">500;
      CREATE TABLE repack_test.key_expected AS SELECT * FROM repack_test."Quoted Table";
      CREATE TABLE repack_test.child_case(a int,b text,FOREIGN KEY(a,b)
        REFERENCES repack_test."Quoted Table"("Key A","Key B")) WITH(storage_type=astore);
      INSERT INTO repack_test.child_case VALUES(1,'key-1');
    ''')
    repack('repack_test."Quoted Table"', "composite-quoted-fk-order",
           ("-o", '"Key A" DESC, "Key B"'))
    same_rows(db, 'repack_test."Quoted Table"', "repack_test.key_expected")
    db.sql("INSERT INTO repack_test.child_case VALUES(2,'key-2')")
    repack("repack_test.toast_case", "index-only", ("-x",))
    same_rows(db, "repack_test.toast_case", "repack_test.toast_expected")
    no_leftovers(db)
    summary["composite_key_quoted_names_fk_order_and_index_only"] = True

    db.sql("CREATE TABLE repack_test.ustore_case(id int PRIMARY KEY) WITH(storage_type=ustore)")
    db.sql("CREATE TABLE repack_test.partition_case(id int PRIMARY KEY) WITH(storage_type=astore) "
           "PARTITION BY RANGE(id)(PARTITION p1 VALUES LESS THAN(100), PARTITION p2 VALUES LESS THAN(MAXVALUE))")
    for table in ("ustore_case", "partition_case"):
        repack("repack_test." + table, "reject-" + table, success=False)
        no_leftovers(db)
    summary["unsupported_storage_rejected_without_side_effects"] = True
    check_lock_timeout(db)
    summary["lock_timeout_does_not_cancel_other_backends"] = True
    (LOGDIR / "integration-results.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps(summary, indent=2), flush=True)
    db.close()


if __name__ == "__main__":
    main()
