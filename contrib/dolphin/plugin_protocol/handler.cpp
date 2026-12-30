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
 * -------------------------------------------------------------------------
 *
 * handler.cpp
 *
 * Copyright (c) 2022 China Unicom Co.,Ltd.
 *
 * IDENTIFICATION
 *    dolphin/plugin_protocol/handler.cpp
 * -------------------------------------------------------------------------
 */
#include "access/xact.h"
#include "miscadmin.h"
#include "libpq/pqformat.h"
#include "libpq/libpq.h"
#include "executor/spi_priv.h"
#include "commands/prepare.h"
#include "commands/sequence.h"
#include "utils/builtins.h"
#include "plugin_utils/varlena.h"
#include "plugin_utils/int8.h"
#include "plugin_postgres.h"
#include "plugin_parser/parser.h"
#include "plugin_protocol/dqformat.h"
#include "plugin_protocol/handler.h"
#include "plugin_protocol/printtup.h"
#include "plugin_protocol/auth.h"

#include "instruments/instr_handle_mgr.h"

#define CHAR_SET_RESULTS_LEN 25
#define SELECT_TAG_LEN 6
#define SHOW_TAG_LEN 4
#define EXPLAIN_TAG_LEN 7
#define EXPLAIN_SUCCESS_TAG_LEN 15
#define INSERT_TAG_LEN 6
#define REPLACE_TAG_LEN 7
#define MYSQL_DUP_ENTRY_ERROR 1062
#define MYSQL_INTEGRITY_CONSTRAINT_VIOLATION "23000"

static int execute_text_protocol_sql(const char* sql);
static int execute_com_stmt_prepare(StringInfo buf);
static void execute_binary_protocol_req_process_b(StringInfo buf);
static void execute_binary_protocol_req_process_e();
static void remove_cached_stmt_data(uint32 *statement_id);
static void execute_com_stmt_close(StringInfo buf);
static void execute_com_stmt_reset(StringInfo buf);
static void execute_com_field_list(char *tableName);
static bool parse_query_bind_params(uint param_count,
                                    unsigned char **inout_read_pos,
                                    size_t *inout_packet_left,
                                    bool receive_named_params,
                                    bool receive_parameter_set_count);

static bool is_duplicate_key_error(const ErrorData* edata)
{
    /* Only these storage paths report duplicate row/index data.  Other
     * ERRCODE_UNIQUE_VIOLATION sites, such as duplicate constraint names,
     * must retain their original error code.
     */
    static const char* duplicateKeyFiles[] = {
        "nbtinsert.cpp",
        "ubtinsert.cpp",
        "ubtpcrinsert.cpp",
        "tuplesort.cpp",
        "mot_fdw_error.cpp"
    };

    if (edata->sqlerrcode != ERRCODE_UNIQUE_VIOLATION || edata->is_signal || edata->filename == NULL) {
        return false;
    }

    const char* filename = strrchr(edata->filename, '/');
    filename = filename == NULL ? edata->filename : filename + 1;
    for (size_t i = 0; i < sizeof(duplicateKeyFiles) / sizeof(duplicateKeyFiles[0]); i++) {
        if (strcmp(filename, duplicateKeyFiles[i]) == 0) {
            return true;
        }
    }
    return false;
}

static bool get_explicit_mysql_errno(const ErrorData* edata, uint16* errorCode)
{
    if (edata->mysql_errno == NULL) {
        return false;
    }

    char* end = NULL;
    long value = strtol(edata->mysql_errno, &end, 10);
    if (end == edata->mysql_errno || *end != '\0' || value < 0 || value > MYSQL_ERRNO_MAX) {
        return false;
    }
    *errorCode = (uint16)value;
    return true;
}

void dophin_send_ready_for_query(CommandDest dest)
{
    switch (dest) {
        case DestRemote:
        case DestRemoteExecute:
        case DestTupleBroadCast:
        case DestTupleRedistribute:
        case DestBatchBroadCast:
        case DestBatchLocalBroadCast:
        case DestBatchRedistribute:
            dolphin_finish_authentication();
            /* Flush output at end of cycle in any case. */
            pq_flush();

            break;

        case DestNone:
        case DestDebug:
        case DestSPI:
        case DestSPITupleAnalyze:
        case DestTuplestore:
        case DestIntoRel:
        case DestCopyOut:
        case DestSQLFunction:
        case DestTransientRel:
        case DestTrainModel:
        default:
            break;
    }
}

void dolphin_end_command(const char *completionTag)
{
    if (GetSessionContext()->commit_on_aborted_txn) {
        GetSessionContext()->commit_on_aborted_txn = false;
        ereport(ERROR,
            (errcode(ERRCODE_IN_FAILED_SQL_TRANSACTION),
                errmsg("current transaction is aborted, commands ignored until end of transaction block")));
    }

    if ((completionTag[0] == 'S' || completionTag[0] == 'E') &&
        (strncasecmp(completionTag, "SELECT", SELECT_TAG_LEN) == 0 ||
        strncasecmp(completionTag, "SHOW", SHOW_TAG_LEN) == 0 ||
        (strncasecmp(completionTag, "EXPLAIN", EXPLAIN_TAG_LEN) == 0 &&
        strncasecmp(completionTag, "EXPLAIN SUCCESS", EXPLAIN_SUCCESS_TAG_LEN) != 0))) {
        // EOF packet
        if (!(GetSessionContext()->Conn_Mysql_Info->client_capabilities & CLIENT_DEPRECATE_EOF)) {
            send_network_eof_packet();
        } else {
            send_new_eof_packet();
        }
    } else {
        network_mysqld_ok_packet_t ok_packet;
        /*
         * Only INSERT/REPLACE expose generated IDs in OK packets. COPY may set
         * last_autoinc_value to first_autoinc, but a "COPY n" completion now
         * reports insertId 0 instead of that value.
         */
        uint64 insertId = 0;
        if (strncasecmp(completionTag, "INSERT", INSERT_TAG_LEN) == 0 ||
            strncasecmp(completionTag, "REPLACE", REPLACE_TAG_LEN) == 0) {
            insertId = u_sess->cmd_cxt.last_autoinc_value;
        }
        make_ok_packet(BEENTRY_STMEMENET_CXT.current_row_count, insertId, "", &ok_packet);
        set_ok_packet_sql_mode_status(&ok_packet);
        send_network_ok_packet(&ok_packet);
    }
    u_sess->cmd_cxt.last_autoinc_value = 0;
}

void dolphin_send_message(ErrorData *edata)
{
    if (edata->elevel < ERROR) {
        return;
    }

    bool duplicateKeyError = is_duplicate_key_error(edata);
    uint16 errorCode = 0;
    const char *mappedSqlState = get_dolphin_sqlstate(edata->sqlerrcode);
    network_mysqld_err_packet_t *err_packet =
        (network_mysqld_err_packet_t *)palloc0(sizeof(network_mysqld_err_packet_t));
    if (get_explicit_mysql_errno(edata, &errorCode)) {
        err_packet->errcode = errorCode;
    } else if (duplicateKeyError) {
        err_packet->errcode = MYSQL_DUP_ENTRY_ERROR;
    } else {
        err_packet->errcode = get_dolphin_errcode(edata->sqlerrcode);
    }
    err_packet->errmsg = edata->message;
    if (edata->is_signal && edata->sqlstate != NULL) {
        err_packet->sqlstate = edata->sqlstate;
    } else if (duplicateKeyError) {
        err_packet->sqlstate = MYSQL_INTEGRITY_CONSTRAINT_VIOLATION;
    } else if (mappedSqlState != NULL) {
        err_packet->sqlstate = mappedSqlState;
    } else if (edata->sqlstate != NULL) {
        err_packet->sqlstate = edata->sqlstate;
    } else {
        err_packet->sqlstate = "HY000";
    }

    StringInfo buf = makeStringInfo();
    send_network_err_packet(buf, err_packet);

    pfree(err_packet);
    DestroyStringInfo(buf);
    pq_flush();
    u_sess->cmd_cxt.last_autoinc_value = 0;
}

int dophin_read_command(StringInfo buf)
{
    return dq_getmessage(buf, 0);
}

static void free_com_stmt_exec_request(com_stmt_exec_request *req)
{
    pfree_ext(req->parameter_values);
    pfree_ext(req->null_bitmap);
    pfree(req);
}

void response_transaction_read_only_info()
{
    errno_t rc = EOK;
    bool client_deprecate_eof = false;

    // FIELD_COUNT packet
    StringInfo buf = makeStringInfo();
    send_field_count_packet(buf, 1);

    // FIELD packet
    dolphin_column_definition field;
    memset_s(&field, sizeof(field), 0, sizeof(field));
    securec_check(rc, "\0", "\0");
    field.name = pstrdup("?column?");
    field.length = 1;
    field.type = DOLPHIN_TYPE_TINY;
    field.charsetnr = 0x2d;    // refer to b_type_items
    send_column_definition41_packet(buf, &field);

    // EOF packet
    client_deprecate_eof = GetSessionContext()->Conn_Mysql_Info->client_capabilities & CLIENT_DEPRECATE_EOF;
    if (!client_deprecate_eof) {
        send_network_eof_packet();
    }
    resetStringInfo(buf);
    dq_append_string_lenenc(buf, "1");  // return session.transaction_read_only as true

    if (!client_deprecate_eof) {
        send_network_eof_packet();
    } else {
        send_new_eof_packet();
    }

    DestroyStringInfo(buf);
}

void execute_select_transaction_read_only(const char* sql)
{
    PG_TRY();
    {
        execute_simple_query(sql);
    }
    PG_CATCH();
    {
        response_transaction_read_only_info();
        FlushErrorState();
    }
    PG_END_TRY();
}

int dolphin_process_command(StringInfo buf)
{
    GetSessionContext()->enableBCmptMode = true;
    u_sess->attr.attr_common.enable_set_variable_b_format = true;
    GetSessionContext()->commit_on_aborted_txn = false;

    uint8 command = pq_getmsgbyte(buf);

    switch (command) {
        case COM_PING: {
            send_general_ok_packet();
            break;
        }
        case COM_QUIT: {
            proc_exit(0);
            break;
        }
        case COM_INIT_DB: {
            char *schemaName = dq_get_string_eof(buf);
            StringInfo sql = makeStringInfo();
            appendStringInfo(sql, "use %s", schemaName);
            execute_text_protocol_sql(sql->data);
            break;
        }
        case COM_QUERY: {
            size_t sql_len =  buf->len - buf->cursor;
            unsigned char* sql = (unsigned char*)dq_get_string_len(buf, buf->len - buf->cursor);
            parse_query_bind_params(/*THD *thd, */0, &sql, &sql_len, TRUE, TRUE);
            if (strcmp((const char*)sql, "select @@version_comment limit 1") == 0) {
                execute_text_protocol_sql("select \'dolphin\'");
            } else if (pg_strcasecmp((const char*)sql, "SELECT @@session.transaction_read_only") == 0) {
                /* mysql driver will execute SELECT @@session.transaction_read_only first when commit or rollback
                 * but kernel cannot do any query operation on the aborted transaction
                 * if we keep throwing error, mysql driver cannot do the
                 * commit or rollback operation after transaction exception. it cannot be tolerated.
                 * so we need to catch all the exception for sql SELECT @@session.transaction_read_only.
                 */
                execute_select_transaction_read_only((const char*)sql);
            } else {
                execute_simple_query((const char*)sql);
            }
            break;
        }
        case COM_FIELD_LIST: {
            char *tableName = dq_get_string_null(buf);
            execute_com_field_list(tableName);
            break;
        }
        case COM_STMT_PREPARE: {
            execute_com_stmt_prepare(buf);
            break;
        }
        case COM_STMT_EXECUTE: {
            GetSessionContext()->is_binary_proto = true;
            PG_TRY();
            {
                execute_binary_protocol_req_process_b(buf);
                execute_binary_protocol_req_process_e();
                exec_sync_message();
            }
            PG_CATCH();
            {
                GetSessionContext()->is_binary_proto = false;
                u_sess->param_cxt.use_parame = false;
                PG_RE_THROW();
            }
            PG_END_TRY();
            GetSessionContext()->is_binary_proto = false;
            break;
        }
        case COM_STMT_SEND_LONG_DATA: {
            read_send_long_data_request(buf);
            break;
        }
        case COM_STMT_RESET: {
            execute_com_stmt_reset(buf);
            break;
        }
        case COM_STMT_CLOSE: {
            execute_com_stmt_close(buf);
            break;
        }
        case COM_SET_OPTION: {
            uint32 option;
            dq_get_int2(buf, &option);
            if (option == 0) {
                GetSessionContext()->Conn_Mysql_Info->client_capabilities |= CLIENT_MULTI_STATEMENTS;
            } else if (option == 1) {
                GetSessionContext()->Conn_Mysql_Info->client_capabilities &= ~CLIENT_MULTI_STATEMENTS;
            } else {
                ereport(ERROR, (errcode(ERRCODE_PROTOCOL_VIOLATION),
                    errmsg("invalid COM_SET_OPTION value: %u", option)));
            }
            send_general_ok_packet();
            break;
        }
        default:
            // COM_CREATE_DB, COM_DROP_DB have deprecated by mysql-server
            ereport(ERROR, (errcode(ERRCODE_INTERNAL_ERROR), errmsg("dolphin server protocol not supported.")));
    }
    return 0;
}

void dolphin_comm_reset(void)
{
    conn_mysql_infoP_t connection = GetMysqlConnectionInfo();
    if (connection != NULL) {
        connection->authentication_pending = false;
    }
    if (temp_Conn_Mysql_Info) {
        pfree_ext(temp_Conn_Mysql_Info->requested_schema);
        pfree(temp_Conn_Mysql_Info);
        temp_Conn_Mysql_Info = NULL;
    }
}

#define CHARSET_251         251
#define CHARSET_252         252
#define CHARSET_253         253
#define CHARSETNUM_0        0
#define CHARSETNUM_1        1
#define CHARSETNUM_2        2
#define CHARSETNUM_3        3
#define CHARSETNUM_4        4
#define CHARSETNUM_8        8
#define CHARSETNUM_9        9
#define CHARSETNUM_16       16
#define PARAMNUM            65535

static uint16 uint2korr(const unsigned char *A)
{
    errno_t rc = 0;
    uint16 ret;
    rc = memcpy_s(&ret, sizeof(ret), A, sizeof(ret));
    securec_check(rc, "\0", "\0");
    return ret;
}

static uint32 uint3korr(const unsigned char *A)
{
    return (uint32)(((uint32)(A[CHARSETNUM_0])) +
           (((uint32)(A[CHARSETNUM_1])) << CHARSETNUM_8) + (((uint32)(A[CHARSETNUM_2])) << CHARSETNUM_16));
}

static uint32 uint4korr(const unsigned char *A)
{
    errno_t rc = 0;
    uint32 ret;
    rc = memcpy_s(&ret, sizeof(ret), A, sizeof(ret));
    securec_check(rc, "\0", "\0");
    return ret;
}

/* Get the length of next field. Change parameter to point at fieldstart */
ulong net_field_length(unsigned char **packet)
{
    const unsigned char *pos = *packet;
    if (*pos < CHARSET_251) {
        (*packet)++;
        return (ulong)*pos;
    }
    if (*pos == CHARSET_251) {
        (*packet)++;
        return ((unsigned long)~0);
    }
    if (*pos == CHARSET_252) {
        (*packet) += CHARSETNUM_3;
        return (ulong)uint2korr(pos + 1);
    }
    if (*pos == CHARSET_253) {
        (*packet) += CHARSETNUM_4;
        return (ulong)uint3korr(pos + 1);
    }
    (*packet) += CHARSETNUM_9; /* Must be 254 when here */
    return (ulong)uint4korr(pos + 1);
}

uint net_field_length_size(const unsigned char *pos)
{
    if (*pos <= CHARSET_251) {
        return CHARSETNUM_1;
    }
    if (*pos == CHARSET_252) {
        return CHARSETNUM_3;
    }
    if (*pos == CHARSET_253) {
        return CHARSETNUM_4;
    }
    return CHARSETNUM_9;
}

static bool parse_query_bind_params(uint param_count,
                                    unsigned char **inout_read_pos,
                                    size_t *inout_packet_left,
                                    bool receive_named_params,
                                    bool receive_parameter_set_count)
{
    unsigned char *read_pos = *inout_read_pos;
    size_t packet_left = *inout_packet_left;

    if (receive_named_params) {
        unsigned long n_params = 0, n_sets;
        if (packet_left < 1 || packet_left < net_field_length_size(read_pos)) {
            return true;
        }
        unsigned char *pre = read_pos;
        /* read the number of params */
        n_params = net_field_length(&read_pos);
        packet_left -= read_pos - pre;

        if (receive_parameter_set_count) {
            if (packet_left < 1 || packet_left < net_field_length_size(read_pos)) {
                return true;
            }
            pre = read_pos;
            n_sets = net_field_length(&read_pos);
            packet_left -= read_pos - pre;
            if (n_sets != 1) {
                return true;
            }
        }

        /* Cap the param count to 64k. Should be enough for everybody! */
        if (n_params > PARAMNUM) {
            return true;
        }
        param_count = n_params;
    }

    *inout_read_pos = read_pos;
    *inout_packet_left = packet_left;
    return false;
}

int execute_text_protocol_sql(const char *sql)
{
    int rc;

    start_xact_command();

    if (!u_sess->attr.attr_storage.phony_autocommit) {
        BeginTxnForAutoCommitOff();
    }

    SPI_STACK_LOG("connect", NULL, NULL);
    if ((rc = SPI_connect()) != SPI_OK_CONNECT) {
        ereport(ERROR, (errcode(ERRCODE_INTERNAL_ERROR),
            errmsg("dolphin SPI_connect failed: %s", SPI_result_code_string(rc)),
            errdetail("SPI_connect failed"),
            errcause("System error."),
            erraction("Check whether the snapshot retry is successful")));
    }

    rc = SPI_execute(sql, false, 0);

    if (SPI_tuptable) {
        StringInfo buf = makeStringInfo();
        sendRowDescriptionPacket(buf, SPI_tuptable);

        // send None or many text Protocol Resultset Row packet
        if (SPI_processed > 0) {
            send_text_protocol_resultset_row(buf, SPI_tuptable);
        }
        DestroyStringInfo(buf);
        // EOF packet
        if (!(GetSessionContext()->Conn_Mysql_Info->client_capabilities & CLIENT_DEPRECATE_EOF)) {
            send_network_eof_packet();
        } else {
            send_new_eof_packet();
        }
    } else {
        network_mysqld_ok_packet_t ok_packet;
        make_ok_packet(SPI_processed, 0, "", &ok_packet);
        set_ok_packet_sql_mode_status(&ok_packet);
        send_network_ok_packet(&ok_packet);
    }

    SPI_STACK_LOG("finish", NULL, NULL);
    SPI_finish();
    finish_xact_command();

    return 0;
}

int execute_com_stmt_prepare(StringInfo buf)
{
    OgRecordAutoController _local_opt(SRT6_P);
    char *client_sql = dq_get_string_eof(buf);
    CachedPlanSource *psrc = NULL;
    PreparedStatement *pstmt = NULL;
    bool client_dep_eof = GetSessionContext()->Conn_Mysql_Info->client_capabilities & CLIENT_DEPRECATE_EOF;
    uint32 statement_id = gs_atomic_add_32(&g_proto_ctx.statement_id, 1);
    char stmt_name[NAMEDATALEN];
    int rc = sprintf_s(stmt_name, NAMEDATALEN, "%s%u", DOLPHIN_PROTOCOL_STMT_NAME_PREFIX, statement_id);
    securec_check_ss(rc, "", "");

    exec_pre_parse_message();
    exec_parse_message(client_sql, stmt_name, NULL, NULL, NULL, 0, false);
    get_prepared_statement(stmt_name, &pstmt, &psrc);
    PG_TRY();
    {
        if (psrc->resultDesc != NULL) {
            Bitmapset* direct = DolphinDirectResultParams(psrc->raw_parse_tree, client_sql, psrc->param_types,
                psrc->num_params);
            if (!bms_is_empty(direct)) {
                AutoContextSwitch active(u_sess->cache_mem_cxt);
                InputStmtParam* params = (InputStmtParam*)palloc0(sizeof(InputStmtParam));
                params->directParams = bms_copy(direct);
                SaveCachedInputStmtParamTypes(statement_id, params);
            }
        }
    }
    PG_CATCH();
    {
        DropPreparedStatement(stmt_name, false);
        remove_cached_stmt_data(&statement_id);
        PG_RE_THROW();
    }
    PG_END_TRY();
    int column_count = psrc->resultDesc == NULL ? 0 : psrc->resultDesc->natts;
    int param_count = psrc->num_params;

    StringInfo sql = makeStringInfo();
    send_com_stmt_prepare_ok_packet(sql, statement_id, column_count, param_count);

    for (int i = 0; i < param_count; i++) {
        dolphin_column_definition param_field;
        make_dolphin_column_definition("?", NULL, NULL, &param_field);
        const TypeItem* item = GetItemByTypeOid(psrc->param_types[i]);
        param_field.type = item->dolphin_type_id;
        param_field.charsetnr = item->charset_flag;
        send_column_definition41_packet(sql, &param_field);
    }
    if (param_count != 0 && !client_dep_eof) {
        send_network_eof_packet();
    }

    for (int i = 0; i < column_count; i++) {
        dolphin_column_definition column_field;
        /* Use real column attributes for column name, matching COM_QUERY behavior. */
        make_dolphin_column_definition(&psrc->resultDesc->attrs[i], NULL, NULL, &column_field);
        if (DolphinIsLastInsertIdColumn(psrc, psrc->resultDesc, i)) {
            DolphinSetLastInsertIdColumnDefinition(&column_field);
        }
        send_column_definition41_packet(sql, &column_field);
    }
    if (column_count != 0 && !client_dep_eof) {
        send_network_eof_packet();
    }
    DestroyStringInfo(sql);
    pfree_ext(client_sql);
    exec_after_parse_message(stmt_name);
    return 0;
}

static inline Datum stringtype_input(Oid type, char* str, int len)
{
    /* Binary: use the type's receive fn (bytearecv, length-aware) to read all bytes,
       not the strlen text input which truncates at 0x00. Decided by BINARY_FLAG. */
    const TypeItem *item = OidIsValid(type) ? GetItemByTypeOid(type) : NULL;
    if (dolphin_type_is_binary(item)) {
        StringInfo si = makeStringInfo();
        appendBinaryStringInfo(si, str, len);
        Oid typreceive;
        Oid typioparam;
        getTypeBinaryInputInfo(type, &typreceive, &typioparam);
        Datum r = OidReceiveFunctionCall(typreceive, si, typioparam, -1);
        pfree(si->data);
        pfree(si);
        return r;
    }

    switch (type) {
        case BPCHAROID:
            PG_RETURN_BPCHAR_P(bpchar_input(str, len, -1));
            break;
        case VARCHAROID:
            PG_RETURN_VARCHAR_P(varchar_input(str, len, -1));
            break;
        default: {
            Oid typinput;
            Oid typioparam;
            getTypeInputInfo(type, &typinput, &typioparam);
            return OidInputFunctionCall(typinput, (char*)str, typioparam, -1);
        }
    }
}

void dolphin_get_param_list_info(BindMessage* pqBindMessage, CachedPlanSource* psrc, ParamListInfo* params,
    MemoryContext paramCtx, MemoryContext valueCtx)
{
    int numParams = pqBindMessage->numParams;
    /*
     * Fetch parameters, if any, and store in the portal's memory context.
     */
    if (numParams <= 0) {
        return;
    }

    MemoryContext oldCtx = MemoryContextSwitchTo(paramCtx);
    if (*params == NULL) {
        *params = (ParamListInfo)palloc(offsetof(ParamListInfoData, params) + numParams * sizeof(ParamExternData));
        (*params)->parserSetup = NULL;
        (*params)->parserSetupArg = NULL;
        (*params)->params_need_process = false;
        (*params)->numParams = numParams;
        (*params)->uParamInfo = DEFUALT_INFO;
        (*params)->params_lazy_bind = false;
    }

    (*params)->paramFetch = NULL;
    (*params)->paramFetchArg = NULL;

    MemoryContextSwitchTo(valueCtx);
    DolphinNumericParam* wireValues = NULL;
    com_stmt_param *param = (com_stmt_param *)pqBindMessage->pvalue;
    for (int i = 0; i < numParams; i++) {
        bool direct = param[i].directResult;
        bool isUnsigned = (param[i].wireType & 0x8000) != 0;
        bool isNull = false;
        Datum pval = 0;
        Oid ptype = psrc->param_types[i];
        Oid sendType = InvalidOid;
        switch (param[i].type) {
            case TYPE_STRING: {
                char* str = (char*)param[i].value.text;
                if (str == NULL) {
                    isNull = true;
                    break;
                }
                int efflen = param[i].has_length ? param[i].length : (int)strlen(str);
                uint32 type = param[i].wireType & 0xff;
                if (direct && (type == DOLPHIN_TYPE_DECIMAL || type == DOLPHIN_TYPE_NEWDECIMAL)) {
                    sendType = NUMERICOID;
                }
                pval = stringtype_input(OidIsValid(sendType) ? sendType : ptype, str, efflen);
                break;
            }
            case TYPE_INT1: {
                if (!direct) {
                    sendType = INT1OID;
                    pval = Int8GetDatum(param[i].value.i1);
                    break;
                }
                sendType = isUnsigned ? UINT8OID : INT8OID;
                pval = Int64GetDatum(isUnsigned ? param[i].value.i1 : (int8)param[i].value.i1);
                break;
            }
            case TYPE_INT2:
            case TYPE_INT4: {
                if (!direct) {
                    sendType = INT4OID;
                    pval = Int32GetDatum(param[i].value.i4);
                    break;
                }
                sendType = isUnsigned ? UINT8OID : INT8OID;
                int64 value = param[i].value.i4;
                if (!isUnsigned) {
                    value = param[i].type == TYPE_INT2 ? (int16)value : (int32)value;
                }
                pval = Int64GetDatum(value);
                break;
            }
            case TYPE_INT8: {
                sendType = direct && isUnsigned ? UINT8OID : INT8OID;
                pval = Int64GetDatum(param[i].value.i8);
                break;
            }
            case TYPE_FLOAT: {
                if (!direct) {
                    sendType = FLOAT4OID;
                    pval = Float4GetDatum(param[i].value.f.f4);
                    break;
                }
                sendType = FLOAT8OID;
                pval = Float8GetDatum((double)param[i].value.f.f4);
                break;
            }
            case TYPE_DOUBLE: {
                sendType = FLOAT8OID;
                pval = Float8GetDatum(param[i].value.d.f8);
                break;
            }
            case TYPE_HEX: {
                if (param[i].value.text == NULL) {
                    isNull = true;
                    break;
                }
                sendType = BITOID;
                Oid typinput;
                Oid typioparam;
                getTypeInputInfo(sendType, &typinput, &typioparam);
                pval = OidInputFunctionCall(typinput, (char*)param[i].value.text, typioparam, -1);
                break;
            }
            default:
                isNull = true;
                break;
        }

        /* Keep the binary number before the executor converts this bare parameter to text. */
        if (direct && paramCtx == valueCtx && OidIsValid(sendType)) {
            if (wireValues == NULL) {
                wireValues = InitDolphinNumericParams(*params, psrc);
            }
            wireValues[i].type = sendType;
            wireValues[i].value = pval;
        }

        if (!isNull && sendType == INT8OID && ptype == INT4OID) {
            pval = int84_internal(DatumGetInt64(pval), false);
        } else if (!isNull && sendType != InvalidOid && sendType != ptype) {
            /* maybe we have better way to deal with these data type transform? */
            Oid castFunc;
            CoercionPathType pathtype = find_coercion_pathway(ptype, sendType, COERCION_EXPLICIT, &castFunc);
            switch (pathtype) {
                case COERCION_PATH_NONE:
                    ereport(ERROR, (errcode(ERRCODE_DATATYPE_MISMATCH),
                        errmsg("parameter $%d of type %s cannot be coerced to the expected type %s",
                            i + 1,
                            format_type_be(sendType),
                            format_type_be(ptype)),
                        errhint("You will need to rewrite or cast the expression.")));
                    break;
                case COERCION_PATH_FUNC:
                    pval = OidFunctionCall1(castFunc, pval);
                    break;
                case COERCION_PATH_RELABELTYPE:
                    /* binary equal, noting to do */
                    break;
                case COERCION_PATH_COERCEVIAIO:
                case COERCION_PATH_ARRAYCOERCE: {
                    Oid typinout;
                    Oid typioparam;
                    bool typIsVarlena = false;

                    getTypeOutputInfo(sendType, &typinout, &typIsVarlena);
                    char* result = OidOutputFunctionCall(typinout, pval);

                    getTypeInputInfo(ptype, &typinout, &typioparam);
                    pval = OidInputFunctionCall(typinout, result, typioparam, -1);
                    pfree_ext(result);
                    break;
                }
                default:
                    /* should not happen */
                    ereport(ERROR, (errmsg("Unknown coerce path type: %d.", pathtype)));
                    break;
            }
        }
        (*params)->params[i].value = pval;
        (*params)->params[i].isnull = isNull;

        /*
         * We mark the params as CONST.  This ensures that any custom plan
         * makes full use of the parameter values.
         */
        (*params)->params[i].pflags = PARAM_FLAG_CONST;
        (*params)->params[i].ptype = ptype;
        (*params)->params[i].tabInfo = NULL;
    }
    MemoryContextSwitchTo(oldCtx);
}

static void execute_binary_protocol_req_process_b(StringInfo buf)
{
    OgRecordAutoController _local_opt_b(SRT7_B);
    PreparedStatement *pstmt = NULL;
    CachedPlanSource *psrc = NULL;

    exec_pre_bind_message();

    com_stmt_exec_request *req = read_com_stmt_exec_request(buf, &pstmt, &psrc);
    uint32 statement_id = req->statement_id;
    char stmt_name[NAMEDATALEN] = DOLPHIN_PROTOCOL_STMT_NAME_PREFIX;
    char statement_id_str[MAX_INT32_LEN + 1];

    pg_ultoa(req->statement_id, statement_id_str);
    int rc = strcat_s(stmt_name, NAMEDATALEN, statement_id_str);
    securec_check(rc, "", "");
    BindMessage pqBindMessage;
    pqBindMessage.portalName = "";
    pqBindMessage.stmtName = stmt_name;
    pqBindMessage.numPFormats = 0;
    pqBindMessage.pformats = NULL;
    pqBindMessage.numParams = req->param_count;
    pqBindMessage.plength = NULL;
    pqBindMessage.pvalue = (const char**)req->parameter_values;
    pqBindMessage.numRFormats = 0;
    pqBindMessage.rformats = NULL;
    pqBindMessage.needFormat = false;

    /* The SEND_LONG_DATA chunks are consumed while binding. Clear them right
       after (also on error) so a repeat execute / reset never sees stale data. */
    PG_TRY();
    {
        exec_bind_message(&pqBindMessage, pstmt, psrc, false, dolphin_get_param_list_info);
    }
    PG_CATCH();
    {
        RemoveCachedParamBlob(statement_id);
        free_com_stmt_exec_request(req);
        PG_RE_THROW();
    }
    PG_END_TRY();
    free_com_stmt_exec_request(req);
    RemoveCachedParamBlob(statement_id);
}

static void execute_binary_protocol_req_process_e()
{
    OgRecordAutoController _local_opt_e(SRT8_E);
    /* set use_parame to true, so in opfusion state it will send row desc, check OpFusion::setReceiver */
    u_sess->param_cxt.use_parame = true;
    if (exec_pre_execute_message("", FETCH_ALL, false)) {
        u_sess->param_cxt.use_parame = false;
        return;
    }

    exec_execute_message("", FETCH_ALL, false);
    u_sess->param_cxt.use_parame = false;
}

void remove_cached_stmt_data(uint32 *statement_id)
{
    RemoveCachedParamBlob(*statement_id);

    if (GetSessionContext()->b_stmtInputTypeHash) {
        HashEntryStmtParamType *entry = b_stmt_input_lookup(GetSessionContext()->b_stmtInputTypeHash, *statement_id);
        if (entry != NULL) {
            InputStmtParam *param = entry->value;
            b_stmt_input_delete_item(GetSessionContext()->b_stmtInputTypeHash, entry);
            bms_free(param->directParams);
            pfree_ext(param->itypes);
            pfree_ext(param);
        }
    }
}

void execute_com_stmt_reset(StringInfo buf)
{
    uint32 statement_id;
    dq_get_int4(buf, &statement_id);
    /* RESET clears the long-data chunks but keeps the cached parameter types, so
       a following execute with new_params_bind_flag=0 still binds correctly. */
    RemoveCachedParamBlob(statement_id);
    send_general_ok_packet();
}

void execute_com_stmt_close(StringInfo buf)
{
    OgRecordAutoController _local_opt(SRT11_C);
    uint32 statement_id;
    char stmt_name[NAMEDATALEN];
    dq_get_int4(buf, &statement_id);
    int rc = sprintf_s(stmt_name, NAMEDATALEN, "%s%u", DOLPHIN_PROTOCOL_STMT_NAME_PREFIX, statement_id);
    securec_check_ss(rc, "\0", "\0");

    DropPreparedStatement(stmt_name, false);

    remove_cached_stmt_data(&statement_id);
}

void execute_com_field_list(char *tableName)
{
    int rc;

    start_xact_command();

    SPI_STACK_LOG("connect", NULL, NULL);
    if ((rc = SPI_connect()) != SPI_OK_CONNECT) {
        ereport(ERROR, (errcode(ERRCODE_INTERNAL_ERROR),
            errmsg("dolphin SPI_connect failed: %s", SPI_result_code_string(rc)),
            errdetail("SPI_connect failed"),
            errcause("System error."),
            erraction("Check whether the snapshot retry is successful")));
    }

    StringInfo sql = makeStringInfo();
    appendStringInfo(sql, "show columns from %s", tableName);

    rc = SPI_execute(sql->data, false, 0);

    StringInfo buf = makeStringInfo();
    if (rc == SPI_OK_SELECT && SPI_processed > 0) {
        TupleDesc spi_tupdesc = SPI_tuptable->tupdesc;
        int typeCol = SPI_fnumber(spi_tupdesc, "Type");
        for (uint32 i = 0; i < SPI_processed; i++) {
            HeapTuple spi_tuple = SPI_tuptable->vals[i];
            char *name = SPI_getvalue(spi_tuple, spi_tupdesc, SPI_fnumber(spi_tupdesc, "Field"));
            char *default_value = SPI_getvalue(spi_tuple, spi_tupdesc, SPI_fnumber(spi_tupdesc, "Default"));
            char *typeName = SPI_getvalue(spi_tuple, spi_tupdesc, typeCol);
            /* SHOW COLUMNS can quote type names with backticks or ANSI double quotes. */
            size_t len = typeName == NULL ? 0 : strlen(typeName);
            if (len > 1 && (typeName[0] == '`' || typeName[0] == '"') && typeName[len - 1] == typeName[0]) {
                typeName[len - 1] = '\0';
                ++typeName;
            }
            dolphin_column_definition field;
            make_dolphin_column_definition(name, tableName, typeName, &field);
            field.default_value = default_value;
            send_column_definition41_packet(buf, &field);
        }

        /* EOF packet at end of all rows*/
        if (!(GetSessionContext()->Conn_Mysql_Info->client_capabilities & CLIENT_DEPRECATE_EOF)) {
            send_network_eof_packet();
        } else {
            send_new_eof_packet();
        }
    }

    DestroyStringInfo(sql);
    DestroyStringInfo(buf);

    SPI_STACK_LOG("finish", NULL, NULL);
    SPI_finish();

    finish_xact_command();
}
