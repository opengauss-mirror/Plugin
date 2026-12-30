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
 * dqformat.cpp
 *
 * IDENTIFICATION
 *    dolphin/plugin_protocol/dqformat.cpp
 * -------------------------------------------------------------------------
 */
#include "plugin_protocol/dqformat.h"
#include "knl/knl_session.h"
#include "libpq/libpq.h"
#include "utils/builtins.h"
#include "utils/guc.h"
#include "utils/date.h"
#include "utils/geo_decls.h"
#include "utils/varbit.h"
#include "utils/bytea.h"
#include "access/printtup.h"
#include "access/xact.h"

#include "plugin_utils/year.h"
#include "plugin_utils/date.h"
#include "plugin_utils/varlena.h"
#include "plugin_commands/mysqlmode.h"

#define PRINTABLE_CHARS_COUNT 62
#define HANDSHAKE_RESPONSE_RESERVED_BYTES 23

#define AUTH_PLUGIN_DATA_PART_1 8
#define CAPABILITY_UPPER_BITS 16
#define HANDSHAKEV10_RESERVED_BYTES 10
#define ERR_PACKET_SQLSTATE_LEN 5
#define MAX_ERRMSG_LEN 512
#define DEFAULT_DATA_FIELD_LEN 100
#define DOLPHIN_TINY_BLOB_LENGTH 255U
#define DOLPHIN_BLOB_LENGTH 65535U
#define DOLPHIN_MEDIUM_BLOB_LENGTH 16777215U
#define DOLPHIN_LONG_BLOB_LENGTH UINT32_MAX
#define MAX_EOF_PACKET_LEN 16
#define MAX_OK_PACKET_LEN 32 // 1 + BYTE_1_LEN + sizeof(uint64) + BYTE_1_LEN + sizeof(uint64) + BYTE_2_LEN + BYTE_2_LEN

#define PROTO_DATE_LEN 4
#define PROTO_DATETIME_LEN 7
#define PROTO_DATETIMESTAMP_LEN 11
#define PROTO_TIME_LEN 8
#define PROTE_TIMESTATMP_LEN 12

#define PACKETOFFSET_4 4
#define PACKETOFFSET_8 8

static com_stmt_param* make_stmt_parameters_bytype(int param_count, CachedPlanSource *psrc,
    com_stmt_exec_request *req, StringInfo buf, const InputStmtParam *stmt_param);
static void fill_null_bitmap(HeapTuple spi_tuple, TupleDesc spi_tupdesc, bits8 *null_bitmap);

static char PRINTABLE_CHARS[PRINTABLE_CHARS_COUNT + 1] =
                                "1234567890abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

uint16 get_current_server_status();   /* forward decl — defined in this file */

network_mysqld_auth_challenge* make_mysqld_handshakev10_packet(char *scramble)
{
    network_mysqld_auth_challenge *challenge =
                                    (network_mysqld_auth_challenge*) palloc0(sizeof(network_mysqld_auth_challenge));
    challenge->capabilities = Dophin_Flags;
    challenge->auth_plugin_name = pstrdup("caching_sha2_password");
    challenge->server_version_str = pstrdup("8.0.28-dophin-server");
    challenge->charset = 0x21;  /* utf8_general_ci */
    // Keep in sync with sendServerStatus()/set_ok_packet_sql_mode_status():
    // the initial handshake's status_flags must reflect the same
    // NO_BACKSLASH_ESCAPES (and autocommit) computation as the OK/EOF
    // packets, otherwise a client that issues its first query without any
    // SET/init_command starts with a stale or incorrect escaping assumption.
    challenge->server_status = get_current_server_status();
    challenge->thread_id = gs_atomic_add_32(&g_proto_ctx.connect_id, 1);

    // generate a random challenge
    int retval = RAND_priv_bytes((unsigned char*)challenge->auth_plugin_data, AUTH_PLUGIN_DATA_LEN);
    if (retval != 1) {
        ereport(ERROR, (errmsg("Failed to Generate the random number,errcode:%d", retval)));
    }

    // translate random string to printable chars
    int index;
    for (int i = 0; i < AUTH_PLUGIN_DATA_LEN; i++) {
        index = (unsigned char)challenge->auth_plugin_data[i] % PRINTABLE_CHARS_COUNT;
        challenge->auth_plugin_data[i] = PRINTABLE_CHARS[index];
    }
    challenge->auth_plugin_data[AUTH_PLUGIN_DATA_LEN] = 0x00;

    errno_t rc = memcpy_s(scramble, AUTH_PLUGIN_DATA_LEN + 1, challenge->auth_plugin_data, AUTH_PLUGIN_DATA_LEN);
    securec_check(rc, "\0", "\0");
    scramble[AUTH_PLUGIN_DATA_LEN] = 0x00;

    return challenge;
}

void send_auth_switch_packet(StringInfo buf, char *scramble)
{
    dq_append_int1(buf, 0xfe);
    dq_append_string_null(buf, "mysql_native_password");
    dq_append_string_eof(buf, scramble);
    dq_append_int1(buf, 0x00);
    dq_putmessage(buf->data, buf->len);
}

char *read_switch_response(StringInfo buf)
{
    char *response_data = (char *)palloc0(sizeof(20));
    response_data = dq_get_string_eof(buf);
    return response_data;
}

void send_auth_challenge_packet(StringInfo buf, network_mysqld_auth_challenge *shake)
{
    uint i;

    dq_append_int1(buf, 0x0a);
    dq_append_string_null(buf, shake->server_version_str);
    dq_append_int4(buf, shake->thread_id);
    dq_append_string_len(buf, shake->auth_plugin_data, AUTH_PLUGIN_DATA_PART_1);
    dq_append_int1(buf, 0x00); /* filler */

    dq_append_int2(buf, shake->capabilities & 0xffff);
    dq_append_int1(buf, shake->charset);
    dq_append_int2(buf, shake->server_status);
    dq_append_int2(buf, (shake->capabilities >> CAPABILITY_UPPER_BITS) & 0xffff);

    if (shake->capabilities & CLIENT_PLUGIN_AUTH) {
        dq_append_int1(buf, AUTH_PLUGIN_DATA_LEN + 1);
    } else {
        dq_append_int1(buf, 0x00);
    }

    /* add the fillers */
    for (i = 0; i < HANDSHAKEV10_RESERVED_BYTES; i++) {
        dq_append_int1(buf, 0x00);
    }

    if (shake->capabilities & CLIENT_SECURE_CONNECTION) {
        dq_append_string_null(buf, shake->auth_plugin_data + AUTH_PLUGIN_DATA_PART_1);
    }

    if (shake->capabilities & CLIENT_PLUGIN_AUTH) {
        dq_append_string_null(buf, shake->auth_plugin_name);
    }

    dq_putmessage(buf->data, buf->len);
}

network_mysqld_auth_request* read_login_request(StringInfo buf, Port* port)
{
    network_mysqld_auth_request *auth = (network_mysqld_auth_request*) palloc0(sizeof(network_mysqld_auth_request));
    dq_get_int4(buf, &auth->client_capabilities);
    if (buf->len != PACKETOFFSET_4) {
        dq_get_int4(buf, &auth->max_packet_size);
        dq_get_int1(buf, &auth->charset);
    } else {
        auth->max_packet_size = 0xfffff;
    }
    if ((auth->client_capabilities & CLIENT_SSL)) {
        uint8 ssl_charset_code = 0;
        if (TlsSecureOpen(port)) {
            return NULL;
        }
        resetStringInfo(buf);
        //Read data after SSL communication
        if (dq_getmessage(buf, 0) != STATUS_OK) {
            DestroyStringInfo(buf);
            return NULL;
        }
        dq_skip_bytes(buf, PACKETOFFSET_8);
        dq_get_int1(buf, &ssl_charset_code);
    }

    dq_skip_bytes(buf, HANDSHAKE_RESPONSE_RESERVED_BYTES);
    auth->username = dq_get_string_null(buf);

    if (auth->client_capabilities & CLIENT_PLUGIN_AUTH_LENENC_CLIENT_DATA) {
        auth->auth_response = dq_get_string_lenenc(buf);
    } else if (auth->client_capabilities & CLIENT_SECURE_CONNECTION) {
        uint8 len;
        dq_get_int1(buf, &len);
        auth->auth_response = dq_get_string_len(buf, len);
    } else {
        auth->auth_response = dq_get_string_null(buf);
    }

    if ((Dophin_Flags & CLIENT_CONNECT_WITH_DB) &&
        (auth->client_capabilities & CLIENT_CONNECT_WITH_DB)) {
        auth->schema = dq_get_string_null(buf);
    }

    if ((Dophin_Flags & CLIENT_PLUGIN_AUTH) && (auth->client_capabilities & CLIENT_PLUGIN_AUTH)) {
        auth->auth_plugin_name = dq_get_string_null(buf);
    }

    return auth;
}

static uint16 get_sql_mode_server_status()
{
    uint16 server_status = 0;
    // Align with the GUC actually consulted by the SQL lexer (scan.l /
    // hint_scan.l) for backslash-escape parsing, instead of re-parsing the
    // sql_mode string. Keeps the reported status in sync even if
    // standard_conforming_strings is changed directly, or the sql_mode <->
    // standard_conforming_strings sync logic drifts in the future.
    if (u_sess->attr.attr_sql.standard_conforming_strings) {
        server_status |= SERVER_STATUS_NO_BACKSLASH_ESCAPES;
    }
    return server_status;
}
/*
 * get_current_server_status - unified server-status helper.
 * Returns the combined SERVER_STATUS flags that must appear in every
 * protocol packet: HandshakeV10, auth-success OK, normal OK and EOF.
 * All callers must use this function so the client always sees a
 * consistent view of autocommit and sql_mode state.
 */
uint16 get_current_server_status()
{
    return ((u_sess->attr.attr_storage.phony_autocommit ? SERVER_STATUS_AUTOCOMMIT : 0) |
            get_sql_mode_server_status());
}


void set_ok_packet_sql_mode_status(network_mysqld_ok_packet_t* ok_packet)
{
    if (ok_packet != NULL) {
        ok_packet->server_status |= get_sql_mode_server_status();
    }
}

void send_network_ok_packet(network_mysqld_ok_packet_t *ok_packet)
{
    char okPacket[MAX_OK_PACKET_LEN];
    int offset = 0;
    okPacket[offset++] = 0;
    offset += dq_store_int_lenenc(&okPacket[offset], ok_packet->affected_rows);
    offset += dq_store_int_lenenc(&okPacket[offset], ok_packet->insert_id);
    /* Set SERVER_MORE_RESULTS_EXISTS flag for multi-statement intermediate results.
     * Required to prevent libmysqlclient connection desync. */
    uint16 server_status = ok_packet->server_status;
    if (u_sess->proc_cxt.nextQuery) {
        server_status |= SERVER_MORE_RESULTS_EXISTS;
    }
    if (IsTransactionBlock()) {
        server_status |= SERVER_STATUS_IN_TRANS;
    }
    dq_store_int2(&okPacket[offset], server_status);
    offset += BYTE_2_LEN;
    dq_store_int2(&okPacket[offset], ok_packet->warnings);
    offset += BYTE_2_LEN;
    /* message, currently we don't support it, always empty string */
    /* dq_append_string_eof(buf, ok_packet->msg) */
    if (unlikely(ok_packet->msg != NULL && ok_packet->msg[0] != '\0')) {
        ereport(ERROR, (errmsg("currently don't support send extra message in ok packet.")));
    }
    Assert(offset <= MAX_OK_PACKET_LEN);
    dq_putmessage(okPacket, offset);
}

void send_general_ok_packet()
{
    network_mysqld_ok_packet_t ok_packet;
    make_ok_packet(0, 0, "", &ok_packet);
    set_ok_packet_sql_mode_status(&ok_packet);
    send_network_ok_packet(&ok_packet);
}

/* status flags * int<2>	status_flags	SERVER_STATUS_flags_enum*/
static inline void sendServerStatus(char* buf)
{
    uint16 serverStatus =
        u_sess->attr.attr_storage.phony_autocommit ? SERVER_STATUS_AUTOCOMMIT : 0;

    serverStatus |= get_sql_mode_server_status();

    if (u_sess->proc_cxt.nextQuery) {
        serverStatus |= SERVER_MORE_RESULTS_EXISTS;
    }

    if (IsTransactionBlock()) {
        serverStatus |= SERVER_STATUS_IN_TRANS;
    }

    dq_store_int2(buf, serverStatus);
}

void send_network_eof_packet()
{
    char eofBuf[MAX_EOF_PACKET_LEN];
    int offset = 0;
    eofBuf[offset] = 0xfe;
    offset += BYTE_1_LEN;
    dq_store_int2(&eofBuf[offset], 0x00);       /* warning count */
    offset += BYTE_2_LEN;
    sendServerStatus(&eofBuf[offset]);
    offset += BYTE_2_LEN;
    Assert(offset <= MAX_EOF_PACKET_LEN);
    dq_putmessage(eofBuf, offset);
}

void send_new_eof_packet()
{
    char eofBuf[MAX_EOF_PACKET_LEN];
    int offset = 0;
    uint32 client_capabilities = GetSessionContext()->Conn_Mysql_Info->client_capabilities;
    if (client_capabilities & CLIENT_DEPRECATE_EOF) {
        eofBuf[offset++] = 0xfe;
    } else {
        eofBuf[offset++] = 0x00;
    }
    eofBuf[offset++] = 0;   //affected rows
    eofBuf[offset++] = 0;   //last insert-id
    if (client_capabilities & CLIENT_PROTOCOL_41) {
        sendServerStatus(&eofBuf[offset]);
        offset += BYTE_2_LEN;
        dq_store_int2(&eofBuf[offset], 0x00);       /* warning count *int<2>	warnings	number of warnings*/
        offset += BYTE_2_LEN;
    } else if (client_capabilities & CLIENT_TRANSACTIONS) {
        sendServerStatus(&eofBuf[offset]);
        offset += BYTE_2_LEN;
    }
    if (client_capabilities & CLIENT_SESSION_TRACK) {
        eofBuf[offset++] = 0;           // string<lenenc>	info	human readable status information
    }
    if (SERVER_SESSION_STATE_CHANGED) {
        eofBuf[offset++] = 0;  //string<lenenc>	session state info	Session State Information
    } else {
        //string<EOF>	info	human readable status information, noting to do
    }

    Assert(offset <= MAX_EOF_PACKET_LEN);
    dq_putmessage(eofBuf, offset);
}

void send_network_fetch_packet(StringInfo buf)
{
    resetStringInfo(buf);

    dq_append_int1(buf, 0xfe);
    dq_append_int2(buf, 0x00);       /* warning count */
    dq_append_int2(buf, 0x2a);      /* status flags */

    dq_putmessage(buf->data, buf->len);
}
void send_network_err_packet(StringInfo buf, network_mysqld_err_packet_t *err_packet)
{
    int errmsg_len;

    dq_append_int1(buf, 0xff); /* ERR */
    dq_append_int2(buf, err_packet->errcode); /* errorcode */
    if (err_packet->version == NETWORK_MYSQLD_PROTOCOL_VERSION_41) {
        dq_append_string_eof(buf, "#");
        if (err_packet->sqlstate && strlen(err_packet->sqlstate) > 0) {
            dq_append_string_len(buf, err_packet->sqlstate, ERR_PACKET_SQLSTATE_LEN);
        } else {
            dq_append_string_len(buf, C("07000"));
        }
    }

    errmsg_len = err_packet->errmsg ? strlen(err_packet->errmsg) : 0;
    if (errmsg_len >= MAX_ERRMSG_LEN) {
        errmsg_len = MAX_ERRMSG_LEN;
    }
    if (errmsg_len > 0) {
        dq_append_string_len(buf, err_packet->errmsg, errmsg_len);
    }

    dq_putmessage(buf->data, buf->len);
}

void send_field_count_packet(StringInfo buf, int count)
{
    resetStringInfo(buf);
    dq_append_int1(buf, count);
    dq_putmessage(buf->data, buf->len);
}

void make_dolphin_column_definition(const char *name, char *tableName, const char *typeName,
    dolphin_column_definition* field)
{
    int rc = memset_s(field, sizeof(dolphin_column_definition), 0, sizeof(dolphin_column_definition));
    securec_check(rc, "", "");

    field->name = name;
    field->db = u_sess->proc_cxt.MyProcPort->database_name;
    field->table = tableName;
    field->org_table = tableName;

    if (typeName != NULL && strcmp(typeName, "tinyblob") == 0) {
        field->length = DOLPHIN_TINY_BLOB_LENGTH;
    } else if (typeName != NULL && strcmp(typeName, "blob") == 0) {
        field->length = DOLPHIN_BLOB_LENGTH;
    } else if (typeName != NULL && strcmp(typeName, "mediumblob") == 0) {
        field->length = DOLPHIN_MEDIUM_BLOB_LENGTH;
    } else if (typeName != NULL && strcmp(typeName, "longblob") == 0) {
        field->length = DOLPHIN_LONG_BLOB_LENGTH;
    } else {
        field->type = DOLPHIN_TYPE_VAR_STRING;
        field->length = DEFAULT_DATA_FIELD_LEN;
        field->charsetnr = DOLPHIN_DEFAULT_CHARSETNR;
        return;
    }

    field->type = DOLPHIN_TYPE_BLOB;
    field->flags = BLOB_FLAG | BINARY_FLAG;
    field->charsetnr = COLLATE_BINARY;
}

void make_dolphin_column_definition(FormData_pg_attribute *attr, char *tableName, char *oriColName,
    dolphin_column_definition* field)
{
    int rc = memset_s(field, sizeof(dolphin_column_definition), 0, sizeof(dolphin_column_definition));
    securec_check(rc, "", "");

    field->name = attr->attname.data;
    field->org_name = oriColName;

    const TypeItem* item = GetItemByTypeOid(attr->atttypid);
    field->flags = item->flags;
    field->charsetnr = item->charset_flag;

    switch (item->dolphin_type_id) {
        /* MySQL distinguishes binary BLOB result columns by capacity. */
        case DOLPHIN_TYPE_TINY_BLOB:
            field->type = DOLPHIN_TYPE_BLOB;
            field->length = DOLPHIN_TINY_BLOB_LENGTH;
            return;
        case DOLPHIN_TYPE_MEDIUM_BLOB:
            field->type = DOLPHIN_TYPE_BLOB;
            field->length = DOLPHIN_MEDIUM_BLOB_LENGTH;
            return;
        case DOLPHIN_TYPE_LONG_BLOB:
            field->type = DOLPHIN_TYPE_BLOB;
            field->length = DOLPHIN_LONG_BLOB_LENGTH;
            return;
        /* MySQL JDBC 5.1.47 does not support ENUM and SET. */
        case DOLPHIN_TYPE_ENUM:
        case DOLPHIN_TYPE_SET:
            field->type = DOLPHIN_TYPE_STRING;
            break;
        default:
            field->type = item->dolphin_type_id;
            break;
    }

    switch (attr->atttypid) {
        case BLOBOID:
            field->length = DOLPHIN_BLOB_LENGTH;
            return;
        case BITOID:
        case INT1OID:
            field->length = attr->atttypmod;
            return;
        case BOOLOID:
            field->length = attr->attlen;
            return;
        case TIMEOID:
        case TIMESTAMPOID:
        case TIMESTAMPTZOID:
            field->decimals = attr->atttypmod == -1 ? MAX_TIME_PRECISION : attr->atttypmod;
            break;
        default:
            break;
    }

    field->length = attr->attalign;
}

void send_column_definition41_packet(StringInfo buf, dolphin_column_definition *field)
{
    resetStringInfo(buf);

    dq_append_string_lenenc(buf, field->catalog ? field->catalog : "def");
    dq_append_string_lenenc(buf, field->db ? field->db : "");
    dq_append_string_lenenc(buf, field->table ? field->table : "");
    dq_append_string_lenenc(buf, field->org_table ? field->org_table : "");
    dq_append_string_lenenc(buf, field->name ? field->name : "");
    dq_append_string_lenenc(buf, field->org_name ? field->org_name : "");

    /* length of the following block, 12 byte */
    dq_append_int_lenenc(buf, 0x0c);        /* next_length (lenenc_int) */
    dq_append_int2(buf, field->charsetnr);  /* character_set (2) */
    dq_append_int4(buf, field->length);       /* column_length (4) */
    dq_append_int1(buf, field->type);        /* column_type (1) */
    dq_append_int2(buf, field->flags);       /* flags (2) */
    dq_append_int1(buf, field->decimals);    /* decimals */
    dq_append_int2(buf, 0x00);               /* filler */

    if (field->default_value) {
        dq_append_string_lenenc(buf, field->default_value);
    }

    dq_putmessage(buf->data, buf->len);
}

void send_com_stmt_prepare_ok_packet(StringInfo buf, int statementId, int columns, int params)
{
    resetStringInfo(buf);

    dq_append_int1(buf, 0x00);
    dq_append_int4(buf, statementId);
    dq_append_int2(buf, columns);
    dq_append_int2(buf, params);
    dq_append_int1(buf, 0x00);
    dq_append_int2(buf, 0x00);

    dq_putmessage(buf->data, buf->len);
}

static void read_param_blob_data(uint32 stmt_id, int param_idx, com_stmt_param *param, StringInfo buf)
{
    /* Long-data sent via COM_STMT_SEND_LONG_DATA wins over the inline
       COM_STMT_EXECUTE payload (the client omits the bytes there). */
    if (!GetCachedParamBlob(stmt_id, param_idx, &param->value.text, &param->length)) {
        param->value.text = dq_get_string_with_len(buf, &param->length);
        if (param->value.text == NULL) {
            param->value.text = pstrdup("");
        }
    }
    param->has_length = true;
}

static com_stmt_param* make_stmt_parameters_bytype(int param_count, CachedPlanSource *psrc,
    com_stmt_exec_request *req, StringInfo buf, const InputStmtParam *stmt_param)
{
    com_stmt_param *parameters = (com_stmt_param *)palloc0(sizeof(com_stmt_param) * param_count);
    if (stmt_param == NULL) {
        stmt_param = GetCachedInputStmtParamTypes(req->statement_id);
    }
    for (int i = 0; i < param_count; i++) {
        if (param_isnull(i, req->null_bitmap)) {
            continue;
        }
        if (stmt_param == NULL || i >= (int)stmt_param->count) {
            ereport(ERROR, (errcode(ERRCODE_PROTOCOL_VIOLATION),
                errmsg("missing cached type for prepared parameter %d", i + 1)));
        }
        parameters[i].directResult = bms_is_member(i, stmt_param->directParams);
        parameters[i].wireType = stmt_param->itypes[i];
        switch (parameters[i].wireType & 0xff) {
            case DOLPHIN_TYPE_LONG:
            case DOLPHIN_TYPE_INT24: {
                parameters[i].type = TYPE_INT4;
                dq_get_int4(buf, &parameters[i].value.i4);
                break;
            }
            case DOLPHIN_TYPE_LONGLONG: {
                parameters[i].type = TYPE_INT8;
                dq_get_int8(buf, &parameters[i].value.i8);
                break;
            }
            case DOLPHIN_TYPE_SHORT: {
                uint32 raw = 0;
                parameters[i].type = TYPE_INT2;
                dq_get_int2(buf, &raw);
                /* COM_STMT_EXECUTE uses the high byte of the two-byte parameter
                 * type as the unsigned flag and encodes the value in two's
                 * complement. Only signed SHORT values need sign extension:
                 * an unsigned SHORT (65535 / 32768) has to stay positive so that
                 * an INT target column receives the original value. YEAR is
                 * always unsigned and keeps its own branch. */
                if (stmt_param->itypes[i] & 0x8000U) {
                    parameters[i].value.i4 = raw & 0xffff;
                } else {
                    parameters[i].value.i4 = (uint32)(int32)(int16)(uint16)(raw & 0xffff);
                }
                break;
            }
            case DOLPHIN_TYPE_YEAR: {
                parameters[i].type = TYPE_INT2;
                dq_get_int2(buf, &parameters[i].value.i4);
                break;
            }
            case DOLPHIN_TYPE_TINY: {
                parameters[i].type = TYPE_INT1;
                dq_get_int1(buf, &parameters[i].value.i1);
                break;
            }
            case DOLPHIN_TYPE_DOUBLE: {
                parameters[i].type = TYPE_DOUBLE;
                dq_get_int8(buf, &parameters[i].value.d.i8);
                break;
            }
            case DOLPHIN_TYPE_FLOAT: {
                parameters[i].type = TYPE_FLOAT;
                dq_get_int4(buf, &parameters[i].value.f.i4);
                break;
            }
            case DOLPHIN_TYPE_LONG_BLOB:
            case DOLPHIN_TYPE_MEDIUM_BLOB:
            case DOLPHIN_TYPE_BLOB:
            case DOLPHIN_TYPE_TINY_BLOB: {
                read_param_blob_data(req->statement_id, i, &parameters[i], buf);
                parameters[i].type = TYPE_STRING;
                break;
            }
            case DOLPHIN_TYPE_STRING:
            case DOLPHIN_TYPE_VARCHAR:
            case DOLPHIN_TYPE_VAR_STRING:
            case DOLPHIN_TYPE_ENUM:
            case DOLPHIN_TYPE_SET:
            case DOLPHIN_TYPE_GEOMETRY:
            case DOLPHIN_TYPE_BIT:
            case DOLPHIN_TYPE_DECIMAL:
            case DOLPHIN_TYPE_NEWDECIMAL: {
                const TypeItem* item = GetItemByTypeOid(psrc->param_types[i]);
                switch (item->dolphin_type_id) {
                    case DOLPHIN_TYPE_BIT: {
                        parameters[i].type = TYPE_HEX;
                        break;
                    }
                    default: {
                        parameters[i].type = TYPE_STRING;
                        break;
                    }
                }
                /* Long-data (COM_STMT_SEND_LONG_DATA) wins over the inline payload.
                   The mysql crate declares oversized Bytes params as VAR_STRING and
                   omits their bytes from COM_STMT_EXECUTE, so the cache must be
                   consulted here too (not only in the BLOB branch). */
                read_param_blob_data(req->statement_id, i, &parameters[i], buf);
                break;
            }
            case DOLPHIN_TYPE_DATE:
            case DOLPHIN_TYPE_TIMESTAMP:
            case DOLPHIN_TYPE_DATETIME: {
                parameters[i].type = TYPE_STRING;
                uint8 len;
                proto_tm tm;
                dq_get_int1(buf, &len);
                StringInfo text = makeStringInfo();
                if (len == PROTO_DATE_LEN) {
                    dq_get_int2(buf, &tm.year);
                    dq_get_int1(buf, &tm.month);
                    dq_get_int1(buf, &tm.day);
                    appendStringInfo(text, "%d-%d-%d", tm.year, tm.month, tm.day);
                    parameters[i].value.text = text->data;
                } else if (len == PROTO_DATETIME_LEN) {
                    dq_get_int2(buf, &tm.year);
                    dq_get_int1(buf, &tm.month);
                    dq_get_int1(buf, &tm.day);
                    dq_get_int1(buf, &tm.hour);
                    dq_get_int1(buf, &tm.minute);
                    dq_get_int1(buf, &tm.second);
                    appendStringInfo(text, "%d-%d-%d %d:%d:%d",
                                     tm.year, tm.month, tm.day, tm.hour, tm.minute, tm.second);
                    parameters[i].value.text = text->data;
                } else if (len == PROTO_DATETIMESTAMP_LEN) {
                    dq_get_int2(buf, &tm.year);
                    dq_get_int1(buf, &tm.month);
                    dq_get_int1(buf, &tm.day);
                    dq_get_int1(buf, &tm.hour);
                    dq_get_int1(buf, &tm.minute);
                    dq_get_int1(buf, &tm.second);
                    dq_get_int4(buf, &tm.microsecond);
                    appendStringInfo(text, "%d-%d-%d %d:%d:%d.%u",
                                     tm.year, tm.month, tm.day, tm.hour, tm.minute, tm.second, tm.microsecond);
                    parameters[i].value.text =  text->data;
                }
                break;
            }
            case DOLPHIN_TYPE_TIME: {
                parameters[i].type = TYPE_STRING;
                uint8 len;
                proto_tm tm;
                dq_get_int1(buf, &len);
                StringInfo text = makeStringInfo();
                if (len == PROTO_TIME_LEN) {
                    dq_get_int1(buf, &tm.is_negative);
                    dq_get_int4(buf, &tm.days);
                    dq_get_int1(buf, &tm.hour);
                    dq_get_int1(buf, &tm.minute);
                    dq_get_int1(buf, &tm.second);
                    const char* fmt = tm.is_negative ? "-%d:%d:%d" : "%d:%d:%d";
                    appendStringInfo(text, fmt, tm.hour, tm.minute, tm.second);
                    parameters[i].value.text = text->data;
                } else if (len == PROTE_TIMESTATMP_LEN) {
                    dq_get_int1(buf, &tm.is_negative);
                    dq_get_int4(buf, &tm.days);
                    dq_get_int1(buf, &tm.hour);
                    dq_get_int1(buf, &tm.minute);
                    dq_get_int1(buf, &tm.second);
                    dq_get_int4(buf, &tm.microsecond);
                    const char* fmt = tm.is_negative ? "-%d:%d:%d.%u" : "%d:%d:%d.%u";
                    appendStringInfo(text, fmt, tm.hour, tm.minute, tm.second, tm.microsecond);
                    parameters[i].value.text = text->data;
                }
                break;
            }
            default:
                break;
        }
    }
    return parameters;
}

com_stmt_exec_request* read_com_stmt_exec_request(StringInfo buf, PreparedStatement **pstmt,
    CachedPlanSource **psrc)
{
    com_stmt_exec_request *req = (com_stmt_exec_request *)palloc0(sizeof(com_stmt_exec_request));
    dq_get_int4(buf, &req->statement_id);
    dq_get_int1(buf, &req->flags);
    dq_get_int4(buf, &req->iteration_count);
    char stmt_name[NAMEDATALEN] = DOLPHIN_PROTOCOL_STMT_NAME_PREFIX;
    char statement_id_str[MAX_INT32_LEN + 1];
    uint32 client_query_attr = GetSessionContext()->Conn_Mysql_Info->client_capabilities & CLIENT_QUERY_ATTRIBUTES;

    pg_lltoa((int64)req->statement_id, statement_id_str);
    int rc = strcat_s(stmt_name, NAMEDATALEN, statement_id_str);
    securec_check(rc, "", "");

    get_prepared_statement(stmt_name, pstmt, psrc);
    int param_count = 0;
    if (client_query_attr) {
        uint64 len;
        param_count = dq_get_int_lenenc(buf, (void *)&len);
    } else {
        param_count = (*psrc)->num_params;
    }
    if (param_count <= 0) {
        return req;
    }

    InputStmtParam *parameter_types = NULL;
    int len = (param_count + 7) / 8;
    req->null_bitmap = dq_get_string_len(buf, len);
    dq_get_int1(buf, &req->new_params_bind_flag);
    if (req->new_params_bind_flag) {
        /* malloc private data using u_sess->cache_mem_cxt */
        MemoryContext oldcontext = MemoryContextSwitchTo(u_sess->cache_mem_cxt);
        parameter_types = (InputStmtParam *)palloc0(sizeof(InputStmtParam));
        parameter_types->count = param_count;
        parameter_types->itypes = (uint32 *)palloc(sizeof(uint32) * param_count);
        for (int i = 0; i < param_count; i++) {
            dq_get_int2(buf, &parameter_types->itypes[i]);
            if (client_query_attr) {
                /*At present, there is no stored parameter name, only read and not used.
                It will be automatically released after completion*/
                dq_skip_string(buf);
            }
        }
        SaveCachedInputStmtParamTypes(req->statement_id, parameter_types);
        (void)MemoryContextSwitchTo(oldcontext);
    }
    com_stmt_param *parameters = make_stmt_parameters_bytype(param_count, *psrc, req, buf, parameter_types);
    req->parameter_values = parameters;
    req->param_count = param_count;
    return req;
}

static void fill_null_bitmap(HeapTuple spi_tuple, TupleDesc spi_tupdesc, bits8 *null_bitmap)
{
    if (HeapTupleHasNulls(spi_tuple)) {
        for (int j = 0; j < spi_tupdesc->natts; j++) {
            if (att_isnull(j, spi_tuple->t_data->t_bits)) {
                int byte_pos = (j + 2) / 8;
                int bit_pos = (j + 2) % 8;
                null_bitmap[byte_pos] |= 1 << bit_pos;
            }
        }
    }
}

static void append_bit_binary_value(StringInfo buf, Datum binval)
{
    VarBit *original = (VarBit *)DatumGetPointer(binval);
    VarBit *bits = DatumGetVarBitP(binval);
    int bit_len = VARBITLEN(bits);
    int nbytes = VARBITBYTES(bits);
    const unsigned char *src = (const unsigned char *)VARBITS(bits);
    char *data = (char *)palloc0(nbytes);
    int shift = nbytes * BITS_PER_BYTE - bit_len;
    unsigned char carry = 0;
    for (int i = 0; i < nbytes; i++) {
        unsigned char cur = src[i];
        ((unsigned char *)data)[i] = (unsigned char)((cur >> shift) | carry);
        carry = (unsigned char)((cur & ((1 << shift) - 1)) << (BITS_PER_BYTE - shift));
    }
    dq_append_string_lenenc(buf, data, nbytes);
    pfree_ext(data);
    if (bits != original) {
        pfree_ext(bits);
    }
}

void append_data_by_dolphin_type(const TypeItem *item, Datum binval, StringInfo buf, PrinttupAttrInfo *thisState)
{
    /* Binary columns: send raw bytes (detoast first), decided by BINARY_FLAG (OID-independent)
       before the type switch so blob/bytea/binary and text all route consistently. */
    if (dolphin_type_is_binary(item)) {
        struct varlena *original = (struct varlena *)DatumGetPointer(binval);
        struct varlena *value = (struct varlena *)PG_DETOAST_DATUM(binval);
        dq_append_string_lenenc(buf, VARDATA_ANY(value), VARSIZE_ANY_EXHDR(value));
        if (value != original) {
            pfree_ext(value);
        }
        return;
    }

    switch (item->dolphin_type_id) {
        case DOLPHIN_TYPE_LONG:
        case DOLPHIN_TYPE_INT24: {
            int32 val = DatumGetInt32(binval);
            dq_append_int4(buf, val);
            break;
        }
        case DOLPHIN_TYPE_LONGLONG: {
            int64 val = DatumGetInt64(binval);
            dq_append_int8(buf, val);
            break;
        }
        case DOLPHIN_TYPE_SHORT: {
            int16 val = DatumGetInt16(binval);
            dq_append_int2(buf, val);
            break;
        }
        case DOLPHIN_TYPE_YEAR: {
            int16 year = DatumGetInt16(binval);
            int16 val = year >= 0 ? YearADT_to_Year(year) : YearADT_to_Year(-year) % 100;
            dq_append_int2(buf, val);
            break;
        }
        case DOLPHIN_TYPE_TINY: {
            int8 val = DatumGetInt8(binval);
            dq_append_int1(buf, val);
            break;
        }
        case DOLPHIN_TYPE_DOUBLE: {
            int64 num = DatumGetInt64(binval);
            dq_append_int8(buf, num);
            break;
        }
        case DOLPHIN_TYPE_FLOAT: {
            int32 num = DatumGetInt32(binval);
            dq_append_int4(buf, num);
            break;
        }
        case DOLPHIN_TYPE_STRING: {
            char *val = nullptr;
            if (item->og_type_oid == BPCHAROID) {
                val = output_text_to_cstring((text*)DatumGetPointer(binval));
                if (!SQL_MODE_PAD_CHAR_TO_FULL_LENGTH()) {
                    trim_trailing_space(val);
                }
                dq_append_string_lenenc(buf, val);
                if (val != KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, varcharoutput_buffer)) {
                    pfree(val);
                }
            } else {
                Oid typoutput;
                bool typIsVarlena = false;
                getTypeOutputInfo(item->og_type_oid, &typoutput, &typIsVarlena);
                val = OidOutputFunctionCall(typoutput, binval);
                dq_append_string_lenenc(buf, val);
                pfree_ext(val);
            }
            break;
        }
        case DOLPHIN_TYPE_VARCHAR:
        case DOLPHIN_TYPE_VAR_STRING:
        case DOLPHIN_TYPE_JSON: {
            char *val = TextDatumGetCString(binval);
            dq_append_string_lenenc(buf, val);
            pfree_ext(val);
            break;
        }
        case DOLPHIN_TYPE_LONG_BLOB:
        case DOLPHIN_TYPE_MEDIUM_BLOB:
        case DOLPHIN_TYPE_BLOB:
        case DOLPHIN_TYPE_TINY_BLOB: {
            /* Non-binary blob-family types are text (e.g. "text") -> output as text. */
            char *val = TextDatumGetCString(binval);
            dq_append_string_lenenc(buf, val);
            pfree_ext(val);
            break;
        }
        case DOLPHIN_TYPE_BIT: {
            append_bit_binary_value(buf, binval);
            break;
        }
        case DOLPHIN_TYPE_GEOMETRY: {
            char *val;
            if (item->og_type_oid == POINTOID) {
                val = DatumGetCString(DirectFunctionCall1(point_out, binval));
            } else if (item->og_type_oid == LINEOID) {
                val = DatumGetCString(DirectFunctionCall1(line_out, binval));
            } else if (item->og_type_oid == POLYGONOID) {
                val = DatumGetCString(DirectFunctionCall1(poly_out, binval));
            } else {
                ereport(ERROR, (errmsg("unsupport geometry type: %u", item->og_type_oid)));
            }
            dq_append_string_lenenc(buf, val);
            pfree_ext(val);
            break;
        }
        case DOLPHIN_TYPE_DECIMAL:
        case DOLPHIN_TYPE_NEWDECIMAL: {
            char *val = output_numeric_out(DatumGetNumeric(binval));
            dq_append_string_lenenc(buf, val);
            if (val != KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, numericoutput_buffer)) {
                pfree_ext(val);
            }
            break;
        }
        case DOLPHIN_TYPE_ENUM: {
            char *val = DatumGetCString(DirectFunctionCall1(enum_out, binval));
            dq_append_string_lenenc(buf, val);
            pfree_ext(val);
            break;
        }
        case DOLPHIN_TYPE_SET: {
            char *val = DatumGetCString(DirectFunctionCall1(set_out, binval));
            dq_append_string_lenenc(buf, val);
            pfree_ext(val);
            break;
        }
        case DOLPHIN_TYPE_DATE: {
            struct pg_tm tt, *tm = &tt;
            DateADT date = DatumGetDateADT(binval);
            j2date(date + POSTGRES_EPOCH_JDATE, &(tm->tm_year), &(tm->tm_mon), &(tm->tm_mday));
            dq_append_int1(buf, 0x04);
            dq_append_int2(buf, tm->tm_year);
            dq_append_int1(buf, tm->tm_mon);
            dq_append_int1(buf, tm->tm_mday);
            break;
        }

        case DOLPHIN_TYPE_TIMESTAMP: {
            TimestampTz val = DatumGetTimestampTz(binval);
            int tz;
            struct pg_tm tt, *tm = &tt;
            fsec_t fsec;
            const char* tzn = NULL;
            timestamp2tm(val, &tz, tm, &fsec, &tzn, NULL);

#ifdef DOLPHIN
            dq_append_int1(buf, fsec == 0 ? PROTO_DATETIME_LEN : PROTO_DATETIMESTAMP_LEN);
#else
            dq_append_int1(buf, 0x0b);
#endif
            dq_append_int2(buf, tm->tm_year);
            dq_append_int1(buf, tm->tm_mon);
            dq_append_int1(buf, tm->tm_mday);
            dq_append_int1(buf, tm->tm_hour);
            dq_append_int1(buf, tm->tm_min);
            dq_append_int1(buf, tm->tm_sec);
#ifdef DOLPHIN
            if (fsec != 0) {
                dq_append_int4(buf, fsec);
            }
#else
            dq_append_int4(buf, fsec);
#endif
            break;
        }
        case DOLPHIN_TYPE_DATETIME: {
            Timestamp val = DatumGetTimestamp(binval);
            struct pg_tm tt, *tm = &tt;
            fsec_t fsec;
            timestamp2tm(val, NULL, tm, &fsec, NULL, NULL);
#ifdef DOLPHIN
            dq_append_int1(buf, fsec == 0 ? PROTO_DATETIME_LEN : PROTO_DATETIMESTAMP_LEN);
#else
            dq_append_int1(buf, 0x0b);
#endif
            dq_append_int2(buf, tm->tm_year);
            dq_append_int1(buf, tm->tm_mon);
            dq_append_int1(buf, tm->tm_mday);
            dq_append_int1(buf, tm->tm_hour);
            dq_append_int1(buf, tm->tm_min);
            dq_append_int1(buf, tm->tm_sec);
#ifdef DOLPHIN
            if (fsec != 0) {
                dq_append_int4(buf, fsec);
            }
#else
            dq_append_int4(buf, fsec);
#endif
            break;
        }
        case DOLPHIN_TYPE_TIME: {
            TimeADT val = DatumGetTimeADT(binval);
#ifdef HAVE_INT64_TIMESTAMP
            int64 time_usecs = val;
#else
            /* Floating-point TimeADT stores seconds, not microseconds. */
            int64 time_usecs = (int64)rint(val * USECS_PER_SEC);
#endif
            int64 abs_time = time_usecs < 0 ? -time_usecs : time_usecs;
            uint32 days = (uint32)(abs_time / USECS_PER_DAY);
            int64 rem = abs_time % USECS_PER_DAY;
            uint8 hour = (uint8)(rem / USECS_PER_HOUR);
            int64 rem2 = rem % USECS_PER_HOUR;
            uint8 minute = (uint8)(rem2 / USECS_PER_MINUTE);
            int64 rem3 = rem2 % USECS_PER_MINUTE;
            uint8 second = (uint8)(rem3 / USECS_PER_SEC);
            uint32 fsec = (uint32)(rem3 % USECS_PER_SEC);

            dq_append_int1(buf, 0x0c);
            dq_append_int1(buf, val < 0 ? 0x01 : 0x00);
            dq_append_int4(buf, days);
            dq_append_int1(buf, hour);
            dq_append_int1(buf, minute);
            dq_append_int1(buf, second);
            dq_append_int4(buf, fsec);

            break;
        }
        case DOLPHIN_TYPE_NULL: {
            break;
        }
        default:
            break;
    }
}

void send_binary_protocol_resultset_row(StringInfo buf, SPITupleTable *SPI_tuptable)
{
    TupleDesc spi_tupdesc = SPI_tuptable->tupdesc;
    Form_pg_attribute attrs = spi_tupdesc->attrs;

    for (uint32 i = 0; i < SPI_processed; i++) {
        resetStringInfo(buf);

        // [0x00] packet header
        dq_append_int1(buf, 0x00);

        HeapTuple spi_tuple = SPI_tuptable->vals[i];

        // NULL bitmap, length= (column_count + 7 + 2) / 8
        int len = (spi_tupdesc->natts + 7 + 2) / 8;
        bits8 null_bitmap[len] = {0x00};
        fill_null_bitmap(spi_tuple, spi_tupdesc, null_bitmap);

        for (int k = 0; k < len; k++) {
            dq_append_int1(buf, null_bitmap[k]);
        }

        // values for non-null columns
        for (int m = 0; m < spi_tupdesc->natts; m++) {
            bool isnull = false;
            Datum binval = SPI_getbinval(spi_tuple, spi_tupdesc, (int)m + 1, &isnull);
            if (isnull) continue;
            // it's better to reuse dolphin_column_definition here
            const TypeItem *item = GetItemByTypeOid(attrs[m].atttypid);
            append_data_by_dolphin_type(item, binval, buf);
        }
        dq_putmessage(buf->data, buf->len);
    }
}

void read_send_long_data_request(StringInfo buf)
{
    uint32 statement_id;
    uint32 param_id;

    dq_get_int4(buf, &statement_id);
    dq_get_int2(buf, &param_id);

    char stmt_name[NAMEDATALEN] = DOLPHIN_PROTOCOL_STMT_NAME_PREFIX;
    char statement_id_str[MAX_INT32_LEN + 1];
    pg_lltoa((int64)statement_id, statement_id_str);
    int rc = strcat_s(stmt_name, NAMEDATALEN, statement_id_str);
    if (rc != EOK) {
        ereport(ERROR, (errcode(ERRCODE_INTERNAL_ERROR),
                        errmsg("failed to build prepared statement name")));
    }

    PreparedStatement *pstmt = NULL;
    CachedPlanSource *psrc = NULL;
    get_prepared_statement(stmt_name, &pstmt, &psrc);
    if (psrc == NULL || param_id >= (uint16)psrc->num_params) {
        ereport(ERROR, (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                        errmsg("parameter %u is out of range for prepared statement %u", param_id, statement_id)));
    }

    /* Read the payload as raw bytes with its exact length. 0x00 is data, not a
       string terminator, so no length-encoded / C-string read is used here. */
    int payload_len = buf->len - buf->cursor;
    char *payload = dq_get_string_len(buf, payload_len);
    if (payload == NULL) {
        payload = pstrdup("");
    }
    SaveCachedParamBlob(statement_id, param_id, payload, payload_len);
}

void sendRowDescriptionPacket(StringInfo buf, SPITupleTable  *SPI_tuptable)
{
    TupleDesc spi_tupdesc = SPI_tuptable->tupdesc;
    int natts = spi_tupdesc->natts;
    Form_pg_attribute attrs = spi_tupdesc->attrs;

    // FIELD_COUNT packet
    send_field_count_packet(buf, natts);

    // send column_count * column_definition packet
    for (int i = 0; i < natts; ++i) {
        // FIELD packet
        dolphin_column_definition field;
        make_dolphin_column_definition(&attrs[i], NULL, NULL, &field);
        send_column_definition41_packet(buf, &field);
    }

    // EOF packet
    if (!(GetSessionContext()->Conn_Mysql_Info->client_capabilities & CLIENT_DEPRECATE_EOF)) {
        send_network_eof_packet();
    }
}

void send_text_protocol_resultset_row(StringInfo buf, SPITupleTable *SPI_tuptable)
{
    TupleDesc spi_tupdesc = SPI_tuptable->tupdesc;
    int natts = spi_tupdesc->natts;
    Form_pg_attribute attrs = spi_tupdesc->attrs;

    PrinttupAttrInfo *myinfo = (PrinttupAttrInfo *)palloc0(natts * sizeof(PrinttupAttrInfo));

    for (int i = 0; i < natts; i++) {
        PrinttupAttrInfo *thisState = myinfo + i;

        if (attrs[i].attisdropped) {
            attrs[i].atttypid = UNKNOWNOID;
        }
        getTypeOutputInfo(attrs[i].atttypid, &thisState->typoutput, &thisState->typisvarlena);
        fmgr_info(thisState->typoutput, &thisState->finfo);
    }

    for (uint32 i = 0; i < SPI_processed; i++) {
        resetStringInfo(buf);
        HeapTuple spi_tuple = SPI_tuptable->vals[i];

        for (int j = 0; j < natts; ++j) {
            bool isnull = false;
            Datum origattr = SPI_getbinval(spi_tuple, spi_tupdesc, (int)j + 1, &isnull);
            Datum attr = (Datum)0;
            char *outputstr = NULL;

            if (isnull) {
                dq_append_string_lenenc(buf, "");
                continue;
            }

            PrinttupAttrInfo *thisState = myinfo + j;
            attr = thisState->typisvarlena ? PointerGetDatum(PG_DETOAST_DATUM(origattr)) : origattr;

            outputstr = OutputFunctionCall(&thisState->finfo, attr);
            dq_append_string_lenenc(buf, outputstr);

            pfree(outputstr);

            /* Clean up detoasted copy, if any */
            if (DatumGetPointer(attr) != DatumGetPointer(origattr)) {
                pfree(DatumGetPointer(attr));
            }
        }
        dq_putmessage(buf->data, buf->len);
    }
}
