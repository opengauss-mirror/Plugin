/*
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * Plugin is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

/*
 * The preceding notice applies at the Plugin project level.
 * The following notice preserves the original copyright for this file.
 *
 * Copyright (c) 2022 China Unicom Co.,Ltd.
 * Plugin is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

/*
 * -------------------------------------------------------------------------
 *
 * server_startup.cpp
 *
 * IDENTIFICATION
 *    dolphin/plugin_protocol/server_startup.cpp
 * -------------------------------------------------------------------------
 */
#include "postgres.h"
#include "miscadmin.h"
#include "utils/guc.h"
#include "utils/builtins.h"
#include "utils/lsyscache.h"
#include "utils/dynahash.h"
#include "utils/hashutils.h"
#include "libpq/libpq.h"
#include "executor/executor.h"
#include "storage/ipc.h"

#include "plugin_protocol/proto_com.h"
#include "plugin_protocol/handler.h"
#include "plugin_protocol/printtup.h"
#include "plugin_protocol/auth.h"
#include "plugin_protocol/startup.h"
#include "plugin_protocol/dqformat.h"

#include "plugin_postgres.h"

#define DOLPHINE_DEFAULT_SERVER_NAME "Dolphin-Server"
#define PARAM_TYPE_PER_SESSION 16 /* initial table size */
#define BLOB_PARAM_PER_SESSION 16 /* initial table size */

/* Global variables */
dolphin_proto_ctx g_proto_ctx;

static inline uint32 b_typoidHashKey_hash(b_typoidHashKey v)
{
    return hash_combine(murmurhash32(v.db_oid), murmurhash32(v.type_oid));
}

static inline bool b_typoidHashKey_equal(b_typoidHashKey a, b_typoidHashKey b)
{
    return a.db_oid == b.db_oid && a.type_oid == b.type_oid;
}

#define DOUBLE_SIZE (2)
#define SH_PREFIX typeoid2dolphin
#define SH_ELEMENT_TYPE HashEntryTypoid2TypeItem
#define SH_KEY_TYPE b_typoidHashKey
#define SH_KEY key
#define SH_HASH_KEY(tb, key) b_typoidHashKey_hash(key)
#define SH_EQUAL(tb, a, b)b_typoidHashKey_equal(a, b)
#define SH_SCOPE static inline
#define SH_DEFINE
#define SH_DECLARE
#include "lib/simplehash.h"

struct typeoid2dolphin_hash* b_typoid2DolphinMarcoHash_simple;
MemoryContext b_typoid2DolphinMarcoHash_cxt;

TypeItem b_type_items[] = {
    // int type
    {"oid", DOLPHIN_TYPE_LONG, 0, UNSIGNED_FLAG, 0x2d},                          // integer unsigned
    {"int4", DOLPHIN_TYPE_LONG, INT4OID, 0, 0x2d},                                // integer
    {"uint4", DOLPHIN_TYPE_LONG, 0, UNSIGNED_FLAG, 0x2d},                         // integer unsigned
    {"int1", DOLPHIN_TYPE_TINY, INT1OID, 0, 0x2d},                                // tinyint
    {"uint1", DOLPHIN_TYPE_TINY, 0, UNSIGNED_FLAG, 0x2d},                         // tinyint unsigned
    {"int2", DOLPHIN_TYPE_SHORT, INT2OID, 0, 0x2d},                               // shortint
    {"uint2", DOLPHIN_TYPE_SHORT, 0, UNSIGNED_FLAG, 0x2d},                        // shortint unsigned
    {"int8", DOLPHIN_TYPE_LONGLONG, INT8OID, 0, 0x2d},                            // bigint
    {"uint8", DOLPHIN_TYPE_LONGLONG, 0, UNSIGNED_FLAG, 0x2d},                     // bigint unsigned
    //float type
    {"float4", DOLPHIN_TYPE_FLOAT, FLOAT4OID, 0, 0x2d},                           // float4 or real
    {"float8", DOLPHIN_TYPE_DOUBLE, FLOAT8OID, 0, 0x2d},                          // float8 or double
    // bit type
    {"bit", DOLPHIN_TYPE_BIT, BITOID, 0, 0x2d},                                   // bit
    {"varbit", DOLPHIN_TYPE_BIT, VARBITOID, 0, 0x2d},                             // bit
    // bool type
    {"bool", DOLPHIN_TYPE_TINY, BOOLOID, 0, 0x2d},                                 // bool
    //char type
    {"name", DOLPHIN_TYPE_STRING, NAMEOID, 0, 0x2d},                              // name -- one char
    {"char", DOLPHIN_TYPE_STRING, CHAROID, 0, 0x2d},                              // char -- cstring
    {"bpchar", DOLPHIN_TYPE_STRING, BPCHAROID, 0, 0x2d},                          // bpchar
    {"binary", DOLPHIN_TYPE_STRING, 0, BINARY_FLAG, COLLATE_BINARY},              // binary
    // varchar type
    {"varchar", DOLPHIN_TYPE_VAR_STRING, VARCHAROID, 0, 0x2d},                       // varchar
    {"nvarchar2", DOLPHIN_TYPE_VAR_STRING, NVARCHAR2OID, 0, 0x2d},                   // nvarchar
    {"varbinary", DOLPHIN_TYPE_VAR_STRING, 0, BINARY_FLAG, COLLATE_BINARY},       // varbinary
    {"bytea", DOLPHIN_TYPE_VAR_STRING, BYTEAOID, BINARY_FLAG, COLLATE_BINARY},    // varbinary
    // date and time
    {"year", DOLPHIN_TYPE_YEAR, 0, 0, 0x2d},                                      // year
    {"date", DOLPHIN_TYPE_DATE, DATEOID, 0, 0x2d},                                // date
    {"time", DOLPHIN_TYPE_TIME, TIMEOID, 0, 0x2d},                                // time
    {"timestamptz", DOLPHIN_TYPE_TIMESTAMP, TIMESTAMPTZOID, 0, 0x2d},             // timestamp, but not maxdb mode
    {"timestamp", DOLPHIN_TYPE_DATETIME, TIMESTAMPOID, 0, 0x2d},                  // datetime
    // blob type
    {"tinyblob", DOLPHIN_TYPE_TINY_BLOB, 0, BLOB_FLAG | BINARY_FLAG, COLLATE_BINARY}, // tinyblob
    {"blob", DOLPHIN_TYPE_BLOB, BLOBOID, BLOB_FLAG | BINARY_FLAG, COLLATE_BINARY},// blob
    {"mediumblob", DOLPHIN_TYPE_MEDIUM_BLOB, 0, BLOB_FLAG | BINARY_FLAG, COLLATE_BINARY}, // mediumblob
    {"longblob", DOLPHIN_TYPE_LONG_BLOB, 0, BLOB_FLAG | BINARY_FLAG, COLLATE_BINARY}, // longblob
    // spatial type
    {"point", DOLPHIN_TYPE_GEOMETRY, POINTOID, 0, 0x2d},                          // point
    {"line", DOLPHIN_TYPE_GEOMETRY, LINEOID, 0, 0x2d},                            // line
    {"polygon", DOLPHIN_TYPE_GEOMETRY, POLYGONOID, 0, 0x2d},                      // polygon
    // text type, og is not support tinytext, meidumtext, longtext
    {"text", DOLPHIN_TYPE_BLOB, TEXTOID, 0, 0x2d},                                // text
    // fixed type
    {"numeric", DOLPHIN_TYPE_DECIMAL, NUMERICOID, 0, 0x2d},                       // decimal
    // json
    {"json", DOLPHIN_TYPE_JSON, JSONOID, 0, 0x2d}                                 // json
};

pthread_mutex_t gMarcoHashLock;
pthread_mutex_t gUserCachedLinesHashLock;

const int b_ntype_items = sizeof(b_type_items) / sizeof(TypeItem);
static const TypeItem* TypoidHashTableAccess(HASHACTION action, Oid oid, const TypeItem* item);
static void InitSendBlobHashTable();
static void InitUserCachedLinesHashTable();

static void AssignDatabaseName(const char* newval, void* extra);
static void AssignMysqlCa(const char *newval, void *extra);
static void AssignMysqlServerCert(const char *newval, void *extra);
static void AssignMysqlServerKey(const char *newval, void *extra);

struct HTAB* b_UserCachedLinesHash;

SSL_CTX* g_tls_ctx = NULL;

static ProtocolExtensionConfig dolphin_protocol_config = {
    true,
    pq_init,
    dolphin_conn_handshake, /* fn_start */
    dolphin_client_authentication, /* fn_authenticate */
    dolphin_send_message,  /* fn_send_message */
    NULL,
    dolphin_comm_reset,  /* fn_comm_reset */
    dophin_send_ready_for_query, /* fn_send_ready_for_query */
    dophin_read_command, /* fn_read_command*/
    dolphin_end_command,               /* fn_end_command */
    dophin_printtup_create_DR, /* fn_printtup_create_DR */
    dolphin_set_DR_params,
    dolphin_process_command, /* fn_process_command */
    NULL
};

/*
 * Define various GUCs which are part of dolphin protocol
 */
void define_dolphin_server_guc()
{
    if (!u_sess->attr.attr_common.extension_session_vars_array) {
        int initExtArraySize = 10;
        u_sess->attr.attr_common.extension_session_vars_array =
        (void**)MemoryContextAllocZero(u_sess->self_mem_cxt, (Size)(initExtArraySize * sizeof(void*)));
    }
    DefineCustomStringVariable(
        "dolphin.default_database_name",
        gettext_noop("Predefined dolphin database name"),
        NULL,
        &GetSessionContext()->default_database_name,
        g_proto_ctx.database_name.data,
        PGC_SIGHUP,
        GUC_NOT_IN_SAMPLE,
        NULL, AssignDatabaseName, NULL);

    DefineCustomStringVariable(
        "dolphin.mysql_ca",
        "Initialize MySQL CA file name.",
        NULL,
        &GetSessionContext()->mysql_ca,
        g_proto_ctx.mysql_ca,
        PGC_USERSET,
        0,
        NULL, AssignMysqlCa, NULL);

    DefineCustomStringVariable(
        "dolphin.mysql_server_cert",
        "Initialize MySQL server-cert file name.",
        NULL,
        &GetSessionContext()->mysql_server_cert,
        g_proto_ctx.mysql_server_cert,
        PGC_USERSET,
        0,
        NULL, AssignMysqlServerCert, NULL);

    DefineCustomStringVariable(
        "dolphin.mysql_server_key",
        "Initialize MySQL server-key file name.",
        NULL,
        &GetSessionContext()->mysql_server_key,
        g_proto_ctx.mysql_server_key,
        PGC_USERSET,
        0,
        NULL, AssignMysqlServerKey, NULL);
}

static void AssignDatabaseName(const char *newval, void *extra)
{
    if (strcmp(newval, g_proto_ctx.database_name.data)) {
        errno_t ret = strcpy_s(g_proto_ctx.database_name.data, NAMEDATALEN, newval);
        securec_check(ret, "\0", "\0");
    }
}

static void AssignMysqlCa(const char *newval, void *extra)
{
    if (strcmp(newval, g_proto_ctx.mysql_ca)) {
        errno_t ret = strcpy_s(g_proto_ctx.mysql_ca, NAMEDATALEN, newval);
        securec_check(ret, "\0", "\0");
    }
}

static void AssignMysqlServerCert(const char *newval, void *extra)
{
    if (strcmp(newval, g_proto_ctx.mysql_server_cert)) {
        errno_t ret = strcpy_s(g_proto_ctx.mysql_server_cert, NAMEDATALEN, newval);
        securec_check(ret, "\0", "\0");
    }
}

static void AssignMysqlServerKey(const char *newval, void *extra)
{
    if (strcmp(newval, g_proto_ctx.mysql_server_key)) {
        errno_t ret = strcpy_s(g_proto_ctx.mysql_server_key, NAMEDATALEN, newval);
        securec_check(ret, "\0", "\0");
    }
}

static bool isNotWildcard(void *val1, void *val2)
{
    ListCell* cell = (ListCell*)val1;
    char* nodename = (char*)val2;
    char* curhost = (char*)lfirst(cell);

    return strcmp(curhost, nodename) != 0;
}

#ifdef HAVE_UNIX_SOCKETS
static void StreamDoUnlink(int code, Datum arg)
{
    Assert(g_proto_ctx.sock_path[0]);
    unlink(g_proto_ctx.sock_path);
}
#endif /* HAVE_UNIX_SOCKETS */

/*
 * server_listen_init - Create the TCP server socket(s)
 */
void server_listen_init(void)
{
    int status;

    g_tls_ctx = NULL;
    if (!tls_secure_initialize()) {
        ereport(WARNING, (errmsg("could not initialize SSL")));
    }

    // double check is used to solve concurrent error problems
    if (b_UserCachedLinesHash == NULL) {
        AutoMutexLock UserCachedLinesHashLock(&gUserCachedLinesHashLock);
        UserCachedLinesHashLock.lock();
        if (b_UserCachedLinesHash == NULL) {
            InitUserCachedLinesHashTable();
        }
        UserCachedLinesHashLock.unLock();
    }

    if (u_sess->attr.attr_network.ListenAddresses && !dummyStandbyMode) {
        char* rawstring = NULL;
        List* elemlist = NULL;
        ListCell* l = NULL;
        int success = 0;

        /* Need a modifiable copy of g_instance.attr.attr_network.ListenAddresses */
        rawstring = pstrdup(u_sess->attr.attr_network.ListenAddresses);

        /* Parse string into list of identifiers */
        if (!SplitIdentifierString(rawstring, ',', &elemlist)) {
            /* syntax error in list */
            ereport(FATAL,
                (errcode(ERRCODE_INVALID_PARAMETER_VALUE), errmsg("invalid list syntax for \"listen_addresses\"")));
        }

        bool haswildcard = false;
        foreach (l, elemlist) {
            char* curhost = (char*)lfirst(l);
            if (strcmp(curhost, "*") == 0) {
                haswildcard = true;
                break;
            }
        }

        if (haswildcard) {
            char *wildcard = "*";
            elemlist = list_cell_clear(elemlist, (void *)wildcard, isNotWildcard);
        }

        foreach (l, elemlist) {
            char* curhost = (char*)lfirst(l);

            if (strcmp(curhost, "*") == 0) {
                status = StreamServerPort(AF_UNSPEC,
                    NULL,
                    g_instance.attr.attr_network.dolphin_server_port,
                    g_instance.attr.attr_network.UnixSocketDir,
                    g_instance.listen_cxt.ListenSocket,
                    MAXLISTEN,
                    false,  /* listen_addresses not changed, no need to add IP to localaddr array, use 'false'  */
                    true,
                    false,
                    DOLPHIN_LISTEN_CHANEL,
                    &dolphin_protocol_config);
            } else {
                status = StreamServerPort(AF_UNSPEC,
                    curhost,
                    g_instance.attr.attr_network.dolphin_server_port,
                    g_instance.attr.attr_network.UnixSocketDir,
                    g_instance.listen_cxt.ListenSocket,
                    MAXLISTEN,
                    false,  /* listen_addresses not changed, no need to add IP to localaddr array, use 'false'  */
                    true,
                    false,
                    DOLPHIN_LISTEN_CHANEL,
                    &dolphin_protocol_config);
            }

            if (status == STATUS_OK) {
                success++;
            } else {
                ereport(FATAL,
                    (errmsg("could not create listen socket for \"%s:%d\"",
                        curhost,
                        g_instance.attr.attr_network.dolphin_server_port)));
            }
        }

        if (!success && list_length(elemlist))
            ereport(FATAL, (errmsg("could not create any TCP/IP sockets")));

        list_free_ext(elemlist);
        pfree(rawstring);
    }
#ifdef HAVE_UNIX_SOCKETS
    if (!dummyStandbyMode) {
        char gs_sock[MAXPGPATH];

        // backup gauss sock path
        int ret = strcpy_s(gs_sock, MAXPGPATH, t_thrd.libpq_cxt.libpq_cold->sock_path);
        securec_check(ret, "\0", "\0");

        /* unix socket for dolphin port */
        status = StreamServerPort(AF_UNIX,
            NULL,
            (unsigned short)g_instance.attr.attr_network.dolphin_server_port,
            g_instance.attr.attr_network.UnixSocketDir,
            g_instance.listen_cxt.ListenSocket,
            MAXLISTEN,
            false,
            true,
            false,
            DOLPHIN_LISTEN_CHANEL,
            &dolphin_protocol_config);
        if (status != STATUS_OK)
            ereport(FATAL,
                (errmsg("could not create Unix-domain socket for \"%s:%d\"",
                    g_instance.attr.attr_network.UnixSocketDir,
                    g_instance.attr.attr_network.dolphin_server_port)));

        // save dolphin sock path
        ret = strcpy_s(g_proto_ctx.sock_path, MAXPGPATH, t_thrd.libpq_cxt.libpq_cold->sock_path);
        securec_check(ret, "\0", "\0");

        // restore gauss sock path
        ret = strcpy_s(t_thrd.libpq_cxt.libpq_cold->sock_path, MAXPGPATH, gs_sock);
        securec_check(ret, "\0", "\0");

        on_proc_exit(StreamDoUnlink, 0);
    }
#endif
}

void InitTypoid2DolphinMacroHtab()
{
    if (b_typoid2DolphinMarcoHash_simple == NULL) {
        b_typoid2DolphinMarcoHash_cxt = AllocSetContextCreate(g_instance.instance_context,
            "b_typoid2DolphinMarcoHash", ALLOCSET_DEFAULT_MINSIZE, ALLOCSET_DEFAULT_INITSIZE,
            ALLOCSET_DEFAULT_MAXSIZE, SHARED_CONTEXT);
        /* alloc 2 * size for extra room */
        b_typoid2DolphinMarcoHash_simple = (struct typeoid2dolphin_hash*)typeoid2dolphin_create(
            b_typoid2DolphinMarcoHash_cxt, b_ntype_items * DOUBLE_SIZE, NULL);
    }
    for (int i = 0; i < b_ntype_items; i++) {
        TypeItem* typeItem = (TypeItem*)MemoryContextAlloc(b_typoid2DolphinMarcoHash_cxt, sizeof(TypeItem));
        typeItem->og_typname = b_type_items[i].og_typname;
        typeItem->dolphin_type_id = b_type_items[i].dolphin_type_id;
        typeItem->flags = b_type_items[i].flags;
        typeItem->charset_flag = b_type_items[i].charset_flag;

        if (strlen(typeItem->og_typname) > MAX_TYPE_NAME_LEN) {
            ereport(ERROR, (errmsg("the type name length exceed the limit of %d", MAX_TYPE_NAME_LEN)));
        }
        typeItem->og_type_oid = get_typeoid(PG_CATALOG_NAMESPACE, typeItem->og_typname);
        TypoidHashTableAccess(HASH_ENTER, typeItem->og_type_oid, typeItem);
    }
}

static inline bool JudgeCurDBNeedInit()
{
    /*
     * Use an unchanging OID (OIDOID) to determine whether the database needs to be initialized.
     * since for one connection, the connected db will not change, so we can use an u_sess var
     * to check whether the hash table has been inited, to avoid cost in hash table access.
     */
    return GetSessionContext()->typeOidHashInited == false &&
        (b_typoid2DolphinMarcoHash_simple == NULL || TypoidHashTableAccess(HASH_FIND, OIDOID, NULL) == NULL);
}

const TypeItem* GetItemByTypeOid(Oid oid)
{
    // double check is used to solve concurrent error problems
    if (JudgeCurDBNeedInit()) {
        AutoMutexLock marcoHashLock(&gMarcoHashLock);
        marcoHashLock.lock();
        if (JudgeCurDBNeedInit()) {
            InitTypoid2DolphinMacroHtab();
        }
        marcoHashLock.unLock();
    }

    /* anyway, when we reach here, the hashtable must be inited already */
    GetSessionContext()->typeOidHashInited = true;
    if (!OidIsValid(oid)) {
        ereport(ERROR, (errmsg("the oid of data type is invalid")));
    }
    const TypeItem* typeItem = TypoidHashTableAccess(HASH_FIND, oid, NULL);
    if (typeItem == NULL) {
        /*
         * Maybe the enum
         */
        Form_pg_type typeForm;

        HeapTuple tuple = SearchSysCache1(TYPEOID, ObjectIdGetDatum(oid));
        TypeItem* result = NULL;
        if (HeapTupleIsValid(tuple)) {
            typeForm = (Form_pg_type)GETSTRUCT(tuple);
            result = (TypeItem*)palloc(sizeof(TypeItem));
            result->og_typname = NameStr(typeForm->typname);
            result->og_type_oid = oid;
            result->flags = 0;
            result->charset_flag = DOLPHIN_DEFAULT_CHARSETNR; /* fixes INFORMATION_SCHEMA column charset */
            switch (typeForm->typtype) {
                case 'e':
                    result->dolphin_type_id = DOLPHIN_TYPE_ENUM;
                    break;
                case 's':
                    result->dolphin_type_id = DOLPHIN_TYPE_SET;
                    break;
                default:
                    ereport(WARNING, (errmsg("type \"%s\" cannot find the macro, use string macro instead", result->og_typname)));
                    result->dolphin_type_id = DOLPHIN_TYPE_STRING;
                    break;
            }
            ReleaseSysCache(tuple);
        } else {
            ereport(ERROR, (errmsg("%d is not the object id of type", oid)));
        }
        return result;
    }
    return typeItem;
}

static const TypeItem* TypoidHashTableAccess(HASHACTION action, Oid oid, const TypeItem* item)
{
    HashEntryTypoid2TypeItem* result = NULL;
    bool found = false;
    if (!OidIsValid(oid)) {
        ereport(ERROR, (errmsg("the oid of data type is invalid")));
    }

    b_typoidHashKey key;
    key.db_oid = u_sess->proc_cxt.MyDatabaseId;
    key.type_oid = oid;

    if (action == HASH_ENTER) {
        result = typeoid2dolphin_insert(b_typoid2DolphinMarcoHash_simple, key, &found);
        Assert(!found);
        result->item = item;
        return item;
    } else if (action == HASH_FIND) {
        result = typeoid2dolphin_lookup(b_typoid2DolphinMarcoHash_simple, key);
        if (result != NULL) {
            return result->item;
        }
    }
    return NULL;
}

UserCachedLinesHash* UserCachedLinesHashTableAccess(HASHACTION action, char* user_name, char* fastpassword)
{
    UserCachedLinesHash* result = NULL;
    bool found = false;

    if (!user_name) {
        ereport(ERROR, (errmsg("the user name is NULL")));
    }

    // Ensure that the hash table can be accessed even without initializing the plugin
    if (b_UserCachedLinesHash == NULL) {
        InitUserCachedLinesHashTable();
    }

    result = (UserCachedLinesHash*)hash_search(b_UserCachedLinesHash, user_name, action, &found);
    if (action == HASH_ENTER) {
        Assert(!found);
        errno_t rc = strcpy_s(result->fastpasswd, DOLPHIN_CRYPT_MAX_PASSWORD_SIZE, fastpassword);
        securec_check(rc, "\0", "\0");
        return result;
    } else if (action == HASH_FIND) {
        if (found) {
            return result;
        }
    } else if (action == HASH_REMOVE) {
        if (found) {
            return result;
        }
    }
    return NULL;
}

static void InitUserCachedLinesHashTable()
{
    HASHCTL info = {0};
    info.keysize = NAMEDATALEN;
    info.entrysize = sizeof(UserCachedLinesHash);
    info.hash = string_hash;
    info.hcxt = g_instance.instance_context;
    b_UserCachedLinesHash = hash_create("Dolphin User Cached Lines Hash Table",
                                        NAMEDATALEN, &info, HASH_ELEM | HASH_FUNCTION | HASH_CONTEXT);
}

const InputStmtParam* GetCachedInputStmtParamTypes(int32 stmt_id)
{
    if (unlikely(GetSessionContext()->b_stmtInputTypeHash == NULL)) {
        return NULL;
    }

    HashEntryStmtParamType *entry = b_stmt_input_lookup(GetSessionContext()->b_stmtInputTypeHash, stmt_id);
    return entry != NULL ? entry->value : NULL;
}

void SaveCachedInputStmtParamTypes(int32 stmt_id, InputStmtParam* value)
{
    if (GetSessionContext()->b_stmtInputTypeHash == NULL) {
        GetSessionContext()->b_stmtInputTypeHash = (struct b_stmt_input_hash*)b_stmt_input_create(
            u_sess->cache_mem_cxt, PARAM_TYPE_PER_SESSION, NULL);
    }

    bool found = false;
    HashEntryStmtParamType *entry = b_stmt_input_insert(GetSessionContext()->b_stmtInputTypeHash, stmt_id, &found);
    if (found) {
        /* New wire types belong to the same prepared statement. */
        value->directParams = entry->value->directParams;
        pfree_ext(entry->value->itypes);
        pfree_ext(entry->value);
    }
    entry->value = value;
}

static void InitSendBlobHashTable()
{
    HASHCTL info = {0};
    info.keysize = sizeof(Oid);
    info.entrysize = sizeof(HashEntryBlob);
    info.hash = oid_hash;
    info.hcxt = u_sess->cache_mem_cxt;
    GetSessionContext()->b_sendBlobHash = hash_create("Dolphin send blob Table", BLOB_PARAM_PER_SESSION, &info,
                                                      HASH_ELEM | HASH_FUNCTION | HASH_CONTEXT);
}

bool GetCachedParamBlob(uint32 stmt_id, uint32 param_id, const char** data, int* len)
{
    if (GetSessionContext()->b_sendBlobHash == NULL) {
        return false;
    }

    bool found = false;
    HashEntryBlob *entry = (HashEntryBlob *)hash_search(GetSessionContext()->b_sendBlobHash,
                                                        &stmt_id, HASH_FIND, &found);
    if (!found || param_id >= entry->value->count || !entry->value->params[param_id].present) {
        return false;
    }
    *data = entry->value->params[param_id].data;
    *len = (int)entry->value->params[param_id].len;
    return true;
}

void SaveCachedParamBlob(uint32 stmt_id, uint32 param_id, const char* data, int len)
{
    if (GetSessionContext()->b_sendBlobHash == NULL) {
        InitSendBlobHashTable();
    }

    bool found = false;
    HashEntryBlob *entry = (HashEntryBlob *)hash_search(GetSessionContext()->b_sendBlobHash,
                                                        &stmt_id, HASH_ENTER, &found);

    MemoryContext oldcontext = MemoryContextSwitchTo(u_sess->cache_mem_cxt);
    if (!found) {
        entry->value = (BlobParams *)palloc0(sizeof(BlobParams));
    }

    BlobParams *blob = entry->value;
    if (param_id >= blob->count) {
        uint32 old_count = blob->count;
        blob->count = param_id + 1;
        if (blob->params) {
            blob->params = (BlobParam *)repalloc(blob->params, blob->count * sizeof(BlobParam));
            errno_t rc = memset_s(blob->params + old_count, (blob->count - old_count) * sizeof(BlobParam), 0,
                                  (blob->count - old_count) * sizeof(BlobParam));
            securec_check(rc, "\0", "\0");
        } else {
            blob->params = (BlobParam *)palloc0(blob->count * sizeof(BlobParam));
        }
    }

    BlobParam *param = &blob->params[param_id];
    Size new_len = param->len + (Size)len;
    if (param->capacity < new_len + 1) {
        param->capacity = new_len + 1;
        if (param->data) {
            param->data = (char *)repalloc(param->data, param->capacity);
        } else {
            param->data = (char *)palloc(param->capacity);
        }
    }
    if (len > 0) {
        errno_t rc = memcpy_s(param->data + param->len, param->capacity - param->len, data, len);
        if (rc != EOK) {
            ereport(ERROR, (errcode(ERRCODE_INTERNAL_ERROR), errmsg("memcpy_s failed")));
        }
    }
    param->len = new_len;
    param->data[param->len] = '\0';
    param->present = true;
    MemoryContextSwitchTo(oldcontext);
}

void RemoveCachedParamBlob(uint32 stmt_id)
{
    if (GetSessionContext()->b_sendBlobHash == NULL) {
        return;
    }

    HashEntryBlob *entry = (HashEntryBlob *)hash_search(GetSessionContext()->b_sendBlobHash, &stmt_id,
                                                        HASH_REMOVE, NULL);
    if (entry != NULL) {
        for (uint32 i = 0; i < entry->value->count; i++) {
            pfree_ext(entry->value->params[i].data);
        }
        pfree_ext(entry->value->params);
        pfree_ext(entry->value);
    }
}
