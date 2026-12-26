/*
 * Copyright (c) 2022 China Unicom Co.,Ltd.
 *
 * openGauss is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *
 *          http://license.coscl.org.cn/MulanPSL2
 *
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 * -------------------------------------------------------------------------
 *
 * dqformat.h
 *
 * IDENTIFICATION
 *    dolphin/include/plugin_protocol/dqformat.h
 * -------------------------------------------------------------------------
 */
#ifndef DQ_FORMAT_H
#define DQ_FORMAT_H

#include "plugin_protocol/proto_com.h"
#include "plugin_protocol/bytestream.h"
#include "plugin_protocol/printtup.h"
#include "plugin_postgres.h"

#include "executor/spi.h"
#include "commands/prepare.h"

#define C(x) x, sizeof(x) - 1
#define param_isnull(PARAM, BITS) ((BITS)[(PARAM) / 8] & (1 << ((PARAM) % 8)))
#define DOLPHIN_PROTOCOL_STMT_NAME_PREFIX "__dolphin_stmt_"

#define SH_PREFIX b_stmt_input
#define SH_ELEMENT_TYPE HashEntryStmtParamType
#define SH_KEY_TYPE int32
#define SH_KEY stmt_id
#define SH_HASH_KEY(tb, key) murmurhash32(key)
#define SH_EQUAL(tb, a, b) ((a) == (b))
#define SH_SCOPE static inline
#define SH_DEFINE
#define SH_DECLARE
#include "lib/simplehash.h"

/* Unified server-status helper; combines autocommit + sql_mode flags for
 * HandshakeV10, auth-success OK, normal OK and EOF packets. Defined in dqformat.cpp. */
uint16 get_current_server_status();

typedef enum {
    NETWORK_MYSQLD_PROTOCOL_VERSION_41
} network_mysqld_protocol_t;

typedef struct network_mysqld_auth_challenge {
    uint8 protocol_version;
    char *server_version_str;
    uint32 server_version;
    uint32 thread_id;
    char auth_plugin_data[AUTH_PLUGIN_DATA_LEN + 1];
    uint32 capabilities;
    uint8 charset;
    uint16 server_status;
    char *auth_plugin_name;
} network_mysqld_auth_challenge;

typedef struct network_mysqld_auth_request {
    uint32 client_capabilities;
    uint32 server_capabilities;
    uint32 max_packet_size;
    uint8 charset;
    char *username;
    char *auth_response;
    char *schema;
    char *auth_plugin_name;
    bool ssl_request;
} network_mysqld_auth_request;

enum proto_data_type {
    TYPE_STRING,
    TYPE_INT8,
    TYPE_INT4,
    TYPE_INT2,
    TYPE_INT1,
    TYPE_DOUBLE,
    TYPE_FLOAT,
    TYPE_HEX,
    TYPE_NULL
};

typedef struct proto_tm {
    uint4 year;
    uint1 month;
    uint1 day;
    uint1 hour;
    uint1 minute;
    uint1 second;
    uint4 microsecond;
    uint1 is_negative;
    uint4 days;
} proto_tm;

typedef struct com_stmt_param {
    proto_data_type type;
    uint32 wireType;
    union {
        const char *text;
        uint64 i8;
        uint32 i4;
        uint8 i1;
        union {
            float4 f4;
            uint32 i4;
        } f;
        union {
            float8 f8;
            uint64 i8;
        } d;
        proto_tm tm;
    } value;
    int length;
    bool has_length;
    bool directResult;
} com_stmt_param;

typedef struct com_stmt_exec_request {
    uint32 statement_id;
    uint8 flags;
    uint32 iteration_count;
    uint8 new_params_bind_flag;
    char *null_bitmap;
    uint32 param_count;
    com_stmt_param *parameter_values;
} com_stmt_exec_request;

typedef struct {
    uint64 affected_rows;
    uint64 insert_id;
    uint16 server_status;
    uint16 warnings;
    char *msg;
} network_mysqld_ok_packet_t;

typedef struct {
    const char *errmsg;
    const char *sqlstate;
    uint16 errcode;
    network_mysqld_protocol_t version;
} network_mysqld_err_packet_t;

network_mysqld_auth_challenge* make_mysqld_handshakev10_packet(char *scramble);

network_mysqld_auth_request* read_login_request(StringInfo buf, Port* port);

inline void make_ok_packet(uint64 affected_rows, uint64 insert_id, char *msg, network_mysqld_ok_packet_t* ok_packet)
{
    ok_packet->affected_rows = affected_rows;
    ok_packet->insert_id = insert_id;
    ok_packet->server_status =
        u_sess->attr.attr_storage.phony_autocommit ? SERVER_STATUS_AUTOCOMMIT : 0;
    ok_packet->warnings = 0;
    ok_packet->msg = msg;
}

void send_auth_switch_packet(StringInfo buf, char *scramble);

char *read_switch_response(StringInfo buf);

void send_auth_challenge_packet(StringInfo buf, network_mysqld_auth_challenge *shake);

void set_ok_packet_sql_mode_status(network_mysqld_ok_packet_t* ok_packet);
void send_network_ok_packet(network_mysqld_ok_packet_t *ok_packet);

void send_general_ok_packet();

void send_network_eof_packet();

void send_new_eof_packet();

void send_network_fetch_packet(StringInfo buf);


void send_network_err_packet(StringInfo buf, network_mysqld_err_packet_t *err_packet);

void send_field_count_packet(StringInfo buf, int count);

void make_dolphin_column_definition(const char *name, char *tableName, const char *typeName,
    dolphin_column_definition* field);

void make_dolphin_column_definition(FormData_pg_attribute *attr, char *tableName, char *oriColName,
    dolphin_column_definition* field);

void send_column_definition41_packet(StringInfo buf, dolphin_column_definition *field);

void send_com_stmt_prepare_ok_packet(StringInfo buf, int statementId, int columns, int params);

com_stmt_exec_request* read_com_stmt_exec_request(StringInfo buf, PreparedStatement **pstmt,
    CachedPlanSource **psrc);

void send_binary_protocol_resultset_row(StringInfo buf, SPITupleTable *SPI_tuptable);

void read_send_long_data_request(StringInfo buf);

void sendRowDescriptionPacket(StringInfo buf, SPITupleTable  *SPI_tuptable);

void send_text_protocol_resultset_row(StringInfo buf, SPITupleTable *SPI_tuptable);

void append_data_by_dolphin_type(const TypeItem *item, Datum binval, StringInfo buf,
    PrinttupAttrInfo *thisState = NULL);

#endif /* DQ_FORMAT_H */
