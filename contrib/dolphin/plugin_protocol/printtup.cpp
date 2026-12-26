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
 * printtup.cpp
 *
 * The preceding Mulan PSL v2 notice applies to the Huawei portions of this file.
 *
 * Copyright (c) 2022 China Unicom Co.,Ltd.
 *
 * IDENTIFICATION
 *    dolphin/plugin_protocol/printtup.cpp
 * -------------------------------------------------------------------------
 */
#include "postgres.h"
#include "knl/knl_variable.h"

#include <cstring>

#include "access/printtup.h"
#include "access/transam.h"
#include "access/tableam.h"
#include "libpq/libpq.h"
#include "libpq/pqformat.h"
#include "pgstat.h"
#include "tcop/pquery.h"
#include "utils/builtins.h"
#include "utils/lsyscache.h"
#include "mb/pg_wchar.h"
#include "miscadmin.h"
#include "access/heapam.h"
#include "catalog/pg_proc.h"
#include "utils/fmgroids.h"
#include "commands/prepare.h"
#include "access/datavec/vector.h"
#include "plugin_utils/float.h"
#include "plugin_utils/timestamp.h"
#include "plugin_utils/varlena.h"
#include "plugin_protocol/dqformat.h"
#include "plugin_protocol/printtup.h"
#include "plugin_protocol/proto_com.h"
#include "plugin_postgres.h"
#ifdef DOLPHIN
#include "plugin_commands/mysqlmode.h"
#endif

#define DOLPHIN_BLOB_LENGTH 65535
#define BITS_PER_BYTE 8
#define DEFAULT_ROW_DESC_BUF_LEN 1024

/*
 * LAST_INSERT_ID() is declared as int16 in openGauss, while MySQL reports it
 * as BIGINT (unsigned).  Only the protocol metadata and binary value encoding
 * of these two built-in functions are adjusted, leaving other int16 columns
 * untouched.
 */
#define DOLPHIN_BIGINT_DISPLAY_LENGTH 20
#define DOLPHIN_UINT64_TEXT_LENGTH 21

typedef struct DolphinColumnDefCacheBuf {
    int column_num;
    bool valid;
    TupleDesc typeinfo;
    List *targetlist;
    StringInfoData buf;  /* (4 bytes len + buf) * column_num */
} DolphinColumnDefCacheBuf;

struct DolphinBoundParams {
    MemoryContext owner;
    CachedPlanSource *source;
    DolphinNumericParam values[FLEXIBLE_ARRAY_MEMBER];
};

static void printtup_startup(DestReceiver *self, int operation, TupleDesc typeinfo);
static void printtup_shutdown(DestReceiver *self);
static void printtup_destroy(DestReceiver *self);

static void FreeDolphinColumnDefinitionCache(DolphinColumnDefCacheBuf *cache);

static bool IsLastInsertIdTarget(TargetEntry *tle)
{
    if (tle == NULL || tle->expr == NULL) {
        return false;
    }
    Expr *expr = tle->expr;
    while (expr != NULL && IsA(expr, RelabelType)) {
        expr = ((RelabelType *)expr)->arg;
    }
    if (expr == NULL || !IsA(expr, FuncExpr)) {
        return false;
    }
    Oid funcid = ((FuncExpr *)expr)->funcid;
    return funcid == F_LAST_INSERT_ID_NO_ARGS || funcid == F_LAST_INSERT_ID;
}

static TargetEntry *DolphinGetColumnTargetEntry(List *target_list, int col)
{
    ListCell *tlist_item = list_head(target_list);
    int i = 0;

    while (tlist_item != NULL) {
        TargetEntry *tle = (TargetEntry *)lfirst(tlist_item);
        if (!tle->resjunk) {
            if (i == col) {
                return tle;
            }
            i++;
        }
        tlist_item = lnext(tlist_item);
    }
    return NULL;
}

static void DolphinSendColumnDefinition(StringInfo buf, TupleDesc typeinfo, List *targetlist, int16 *formats,
    CachedPlanSource *psrc);
static void DolphinSendRowDescriptionMessage(StringInfo buf, TupleDesc typeinfo, List *targetlist, int16 *formats,
    CachedPlanSource *psrc = NULL);
static List *ResolveDolphinRowDescTargetList(CachedPlanSource *psrc, Portal portal, List *fallback_target_list);
static void printtup_prepare_info(DR_printtup *myState, TupleDesc typeinfo, int numAttrs);

typedef struct LastInsertIdColumnCache {
    bool valid;
    TupleDesc typeinfo;
    int natts;
    bool flags[MaxTupleAttributeNumber];
} LastInsertIdColumnCache;

typedef struct DolphinPrinttupState {
    DR_printtup base;
    LastInsertIdColumnCache last_insert_id;
    const DolphinNumericParam **columns;
} DolphinPrinttupState;

static inline LastInsertIdColumnCache *DolphinGetLastInsertIdCache(DR_printtup *myState)
{
    return &((DolphinPrinttupState *)myState)->last_insert_id;
}

static void ResetLastInsertIdColumnCache(DR_printtup *myState)
{
    LastInsertIdColumnCache *cache = DolphinGetLastInsertIdCache(myState);
    cache->valid = false;
    cache->typeinfo = NULL;
    cache->natts = 0;
}

static void UpdateLastInsertIdColumnCache(DR_printtup *myState, TupleDesc typeinfo, List *targetlist)
{
    LastInsertIdColumnCache *cache = DolphinGetLastInsertIdCache(myState);
    int natts = typeinfo->natts;

    ResetLastInsertIdColumnCache(myState);
    if (natts > MaxTupleAttributeNumber) {
        return;
    }
    ListCell *cell = list_head(targetlist);
    for (int col = 0; col < natts; col++) {
        TargetEntry *tle = NULL;
        while (cell != NULL) {
            TargetEntry *candidate = (TargetEntry *)lfirst(cell);
            cell = lnext(cell);
            if (!candidate->resjunk) {
                tle = candidate;
                break;
            }
        }
        cache->flags[col] = (typeinfo->attrs[col].atttypid == INT16OID) && IsLastInsertIdTarget(tle);
    }
    cache->typeinfo = typeinfo;
    cache->natts = natts;
    cache->valid = true;
}

/* Shared plans still provide the original SELECT targets even without a row description cache. */
static CachedPlanSource *GetDolphinPreparedPlanSource(Portal portal)
{
    if (portal == NULL || portal->prepStmtName == NULL || portal->prepStmtName[0] == '\0') {
        return NULL;
    }
    PreparedStatement *stmt = FetchPreparedStatement(portal->prepStmtName, false, true);
    return stmt ? stmt->plansource : NULL;
}

static bool IsLastInsertIdColumn(DR_printtup *myState, TupleDesc typeinfo, int col)
{
    LastInsertIdColumnCache *cache = DolphinGetLastInsertIdCache(myState);

    if (typeinfo == NULL || col < 0 || col >= typeinfo->natts ||
        typeinfo->attrs[col].atttypid != INT16OID) {
        return false;
    }
    if (cache->valid && cache->typeinfo == typeinfo && cache->natts == typeinfo->natts) {
        return cache->flags[col];
    }
    List *targetlist = ResolveDolphinRowDescTargetList(GetDolphinPreparedPlanSource(myState->portal),
        myState->portal, myState->target_list);
    return IsLastInsertIdTarget(DolphinGetColumnTargetEntry(targetlist, col));
}

static uint64 DolphinGetLastInsertIdValue(Datum binval)
{
    int128 value = DatumGetInt128(binval);
    if (value < 0 || value > (int128)PG_UINT64_MAX) {
        ereport(ERROR, (errcode(ERRCODE_NUMERIC_VALUE_OUT_OF_RANGE),
            errmsg("LAST_INSERT_ID() value is out of range for bigint unsigned")));
    }
    return (uint64)value;
}

static void AppendLastInsertIdValue(StringInfo buf, Datum binval)
{
    dq_append_int8(buf, DolphinGetLastInsertIdValue(binval));
}

static void AppendLastInsertIdTextValue(StringInfo buf, Datum binval)
{
    char number[DOLPHIN_UINT64_TEXT_LENGTH];
    pg_ulltoa(DolphinGetLastInsertIdValue(binval), number);
    dq_append_string_lenenc(buf, number);
}

void DolphinSetLastInsertIdColumnDefinition(struct dolphin_column_definition *field)
{
    const TypeItem *bigint_item = GetItemByTypeOid(INT8OID);
    if (bigint_item == NULL) {
        return;
    }
    field->type = bigint_item->dolphin_type_id;
    field->flags = bigint_item->flags | UNSIGNED_FLAG;
    field->charsetnr = bigint_item->charset_flag;
    field->length = DOLPHIN_BIGINT_DISPLAY_LENGTH;
    field->decimals = 0;
}

bool DolphinIsLastInsertIdColumn(struct CachedPlanSource *psrc, TupleDesc typeinfo, int col)
{
    if (psrc == NULL || typeinfo == NULL || col < 0 || col >= typeinfo->natts) {
        return false;
    }
    if (typeinfo->attrs[col].atttypid != INT16OID) {
        return false;
    }
    return IsLastInsertIdTarget(DolphinGetColumnTargetEntry(CachedPlanGetTargetList(psrc), col));
}

static void spi_sql_proc_dest_destroy(DestReceiver *self);
static void spi_sql_proc_dest_shutdown(DestReceiver *self);

static inline bool check_need_free_varchar_output(const char* str)
{
    return ((char*)str == KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, varcharoutput_buffer));
}
static inline bool check_need_free_numeric_output(const char* str)
{
    return ((char*)str == KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, numericoutput_buffer));
}
static inline bool check_need_free_date_output(const char* str)
{
    return ((char*)str == KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, dateoutput_buffer));
}

DestReceiver* CreateSqlProcSpiDestReciver(CommandDest dest)
{
    DestReceiver* resdr = NULL;
    Port* MyProcPort = u_sess->proc_cxt.MyProcPort;
    if (MyProcPort && MyProcPort->protocol_config->fn_printtup_create_DR &&
        MyProcPort->protocol_config->fn_printtup_create_DR == dophin_printtup_create_DR) {
        DolphinPrinttupState *state = (DolphinPrinttupState *)palloc0(sizeof(DolphinPrinttupState));
        DR_printtup *dr = &state->base;
        dr->pub.receiveSlot = printtup; /* might get changed later */
        dr->pub.rStartup = printtup_startup;
        dr->pub.rShutdown = printtup_shutdown;
        dr->pub.rDestroy = printtup_destroy;
        dr->pub.sendRowDesc = DolphinSendRowDescriptionMessage;
        dr->pub.mydest = DestRemote;
        dr->pub.finalizeLocalStream = NULL;
        dr->pub.tmpContext = NULL;
        dr->sendDescrip = (dest == DestSqlProcSPI);
        dr->attrinfo = NULL;
        dr->nattrs = 0;
        dr->myinfo = NULL;
        dr->formats = NULL;
        resdr =(DestReceiver*)dr;
    } else {
        DR_Dolphin_proc_printtup *dr = (DR_Dolphin_proc_printtup *)palloc0(sizeof(DR_Dolphin_proc_printtup));
        dr->dest.receiveSlot = spi_sql_proc_dest_printtup; /* might get changed later */
        dr->dest.rStartup = spi_sql_proc_dest_startup;
        dr->dest.rShutdown = spi_sql_proc_dest_shutdown;
        dr->dest.rDestroy = spi_sql_proc_dest_destroy;
        dr->dest.mydest = dest;
        dr->dest.finalizeLocalStream = NULL;
        dr->dest.tmpContext = NULL;
        dr->sendDescrip = (dest == DestSqlProcSPI);
        dr->stmt = NULL;
        dr->attrinfo = NULL;
        dr->nattrs = 0;
        dr->myinfo = NULL;
        resdr =(DestReceiver*)dr;
    }
    return (DestReceiver*)resdr;
}

DestReceiver* dophin_printtup_create_DR(CommandDest dest)
{
    DolphinPrinttupState *state = (DolphinPrinttupState *)palloc0(sizeof(DolphinPrinttupState));
    DR_printtup *self = &state->base;

    self->pub.receiveSlot = printtup;
    self->pub.sendBatch = printBatch;
    self->pub.rStartup = printtup_startup;
    self->pub.rShutdown = printtup_shutdown;
    self->pub.rDestroy = printtup_destroy;
    self->pub.sendRowDesc = DolphinSendRowDescriptionMessage;
    self->pub.finalizeLocalStream = NULL;
    self->pub.mydest = dest;
    self->pub.tmpContext = NULL;

    /*
     * Send T message automatically if DestRemote or DestRemoteExecute
     */
    self->sendDescrip = (dest == DestRemote || dest == DestRemoteExecute);

    self->attrinfo = NULL;
    self->nattrs = 0;
    self->myinfo = NULL;
    self->formats = NULL;

    return (DestReceiver *)self;
}

/*
 * Set parameters for a DestRemote (or DestRemoteExecute) receiver
 */
void dolphin_set_DR_params(DestReceiver *self, List* target_list)
{
    DR_printtup *myState = (DR_printtup *)self;

    if (myState->pub.mydest == DestRemote) {
        myState->target_list = target_list;
    }
}

/* All parameters are already populated. This callback identifies our private
 * paramFetchArg when a portal creates its result receiver. */
static void DolphinFetchPreparedParam(ParamListInfo params, int paramid)
{
    Assert(paramid > 0 && paramid <= params->numParams);
    Assert(OidIsValid(params->params[paramid - 1].ptype));
}

DolphinNumericParam *InitDolphinNumericParams(ParamListInfo params, CachedPlanSource *source)
{
    DolphinBoundParams *bind = (DolphinBoundParams *)palloc0(
        offsetof(DolphinBoundParams, values) + params->numParams * sizeof(*bind->values));
    bind->owner = CurrentMemoryContext;
    bind->source = source;
    params->paramFetch = DolphinFetchPreparedParam;
    params->paramFetchArg = bind;
    return bind->values;
}

/* Describe only the bare result columns for which this execution supplied a number. */
static TupleDesc DescribeDolphinNumericParams(DolphinPrinttupState *receiver, TupleDesc desc,
    CachedPlanSource *psrc, List *targets)
{
    Portal portal = receiver->base.portal;
    ParamListInfo params = portal ? portal->portalParams : NULL;
    if (params == NULL || params->paramFetch != DolphinFetchPreparedParam) {
        return desc;
    }
    DolphinBoundParams *bind = (DolphinBoundParams *)params->paramFetchArg;
    if (bind->owner != portal->heap) {
        return desc;
    }
    if (psrc != bind->source || psrc->resultDesc == NULL || psrc->resultDesc->natts != desc->natts) {
        return desc;
    }
    int column = 0;
    ListCell *lc;
    foreach (lc, targets) {
        TargetEntry *tle = (TargetEntry *)lfirst(lc);
        if (tle->resjunk) {
            continue;
        }
        int i = column++;
        if (!IsA(tle->expr, Param)) {
            continue;
        }
        Param *param = (Param *)tle->expr;
        if (param->paramkind != PARAM_EXTERN || !OidIsValid(bind->values[param->paramid - 1].type)) {
            continue;
        }
        if (receiver->columns == NULL) {
            desc = CreateTupleDescCopy(desc);
            receiver->columns = (const DolphinNumericParam **)palloc0(desc->natts * sizeof(*receiver->columns));
        }
        receiver->columns[i] = &bind->values[param->paramid - 1];
        TupleDescInitEntry(desc, i + 1, NameStr(desc->attrs[i].attname), receiver->columns[i]->type, -1, 0);
    }
    return desc;
}

static void printtup_startup(DestReceiver *self, int operation, TupleDesc typeinfo)
{
    DolphinPrinttupState *receiver = (DolphinPrinttupState *)self;
    DR_printtup *myState = &receiver->base;
    Portal portal = myState->portal;
    CachedPlanSource *psrc = GetDolphinPreparedPlanSource(portal);
    List *target_list = ResolveDolphinRowDescTargetList(psrc, portal, myState->target_list);

    /* create buffer to be used for all messages */
    initStringInfo(&myState->buf);
    UpdateLastInsertIdColumnCache(myState, typeinfo, target_list);

    /*
     * If we are supposed to emit row descriptions, then send the tuple
     * descriptor of the tuples.
     */
    if (myState->sendDescrip) {
        TupleDesc wireDesc = DescribeDolphinNumericParams(receiver, typeinfo, psrc, target_list);
        bool hasPrivateDesc = wireDesc != typeinfo;
        myState->pub.sendRowDesc(&myState->buf, wireDesc, target_list, portal ? portal->formats : NULL,
            hasPrivateDesc ? NULL : psrc);
        if (hasPrivateDesc) {
            FreeTupleDesc(wireDesc);
        }
    }
}

static void FreeDolphinColumnDefinitionCache(DolphinColumnDefCacheBuf *cache)
{
    if (cache == NULL) {
        return;
    }

    pfree_ext(cache->buf.data);
    pfree(cache);
}

static void DolphinSendColumnDefinition(StringInfo buf, TupleDesc typeinfo, List *targetlist, int16 *formats,
    CachedPlanSource *psrc)
{
    FormData_pg_attribute *attrs = typeinfo->attrs;
    int natts = typeinfo->natts;
    int i;
    ListCell *tlist_item = list_head(targetlist);
    TargetEntry *tle = NULL;
    DolphinColumnDefCacheBuf *col_def_buf = NULL;
    MemoryContext old = NULL;

    (void)formats;

    if (tlist_item != NULL) {
        tle = (TargetEntry *)lfirst(tlist_item);
    }

    if (psrc != NULL && psrc->describe_buf_context != NULL) {
        FreeDolphinColumnDefinitionCache((DolphinColumnDefCacheBuf *)psrc->row_desc_bufs[ROW_DESC_CACHE_PROTOCOL_B]);
        psrc->row_desc_bufs[ROW_DESC_CACHE_PROTOCOL_B] = NULL;
        old = MemoryContextSwitchTo(psrc->describe_buf_context);
        col_def_buf = (DolphinColumnDefCacheBuf *)palloc0(sizeof(DolphinColumnDefCacheBuf));
        psrc->row_desc_bufs[ROW_DESC_CACHE_PROTOCOL_B] = col_def_buf;
        col_def_buf->column_num = natts;
        col_def_buf->valid = false;
        col_def_buf->typeinfo = typeinfo;
        col_def_buf->targetlist = targetlist;
        initStringInfo(&col_def_buf->buf);
        enlargeStringInfo(&col_def_buf->buf, DEFAULT_ROW_DESC_BUF_LEN);
        MemoryContextSwitchTo(old);
    }

    for (i = 0; i < natts; ++i) {
        while (tlist_item && ((TargetEntry *)lfirst(tlist_item))->resjunk) {
            tlist_item = lnext(tlist_item);
        }

        if (tlist_item != NULL) {
            tle = (TargetEntry *)lfirst(tlist_item);
            tlist_item = lnext(tlist_item);
        }

        char* oriColName = NULL;
        if (tle != NULL && tle->resname != NULL && strcmp(tle->resname, attrs[i].attname.data) == 0 &&
            OidIsValid(tle->resorigtbl) && tle->resorigcol > 0) {
            HeapTuple tuple;
            Form_pg_attribute attForm;
            tuple = SearchSysCache2(ATTNUM, ObjectIdGetDatum(tle->resorigtbl), Int16GetDatum(tle->resorigcol));
            if (HeapTupleIsValid(tuple)) {
                attForm = (Form_pg_attribute)GETSTRUCT(tuple);
                oriColName = pstrdup(attForm->attname.data);
                ReleaseSysCache(tuple);
            }
        }

        // FIELD packet
        dolphin_column_definition field;
        make_dolphin_column_definition(&attrs[i], NULL, oriColName, &field);
        if (attrs[i].atttypid == INT16OID && IsLastInsertIdTarget(tle)) {
            DolphinSetLastInsertIdColumnDefinition(&field);
        }
        send_column_definition41_packet(buf, &field);
        if (col_def_buf != NULL) {
            old = MemoryContextSwitchTo(psrc->describe_buf_context);
            appendBinaryStringInfoNT(&col_def_buf->buf, (const char *)(&buf->len), sizeof(int));
            appendBinaryStringInfoNT(&col_def_buf->buf, buf->data, buf->len);
            MemoryContextSwitchTo(old);
        }
        pfree_ext(oriColName);
    }

    if (col_def_buf != NULL) {
        col_def_buf->valid = true;
        pgstat_report_rowdesc_cache_store(ROW_DESC_CACHE_PROTOCOL_B);
    }
}

static void DolphinSendRowDescriptionMessage(StringInfo buf, TupleDesc typeinfo, List *targetlist, int16 *formats,
    CachedPlanSource *psrc)
{
    DolphinColumnDefCacheBuf *col_def_buf = NULL;

    if (psrc != NULL && psrc->describe_buf_context != NULL) {
        col_def_buf = (DolphinColumnDefCacheBuf *)psrc->row_desc_bufs[ROW_DESC_CACHE_PROTOCOL_B];
    }

    // FIELD_COUNT packet
    send_field_count_packet(buf, typeinfo->natts);

    if (col_def_buf != NULL && col_def_buf->valid && col_def_buf->column_num == typeinfo->natts &&
        col_def_buf->typeinfo == typeinfo && col_def_buf->targetlist == targetlist) {
        char *content = col_def_buf->buf.data;
        for (int i = 0; i < col_def_buf->column_num; ++i) {
            int len = *(int *)content;
            content += sizeof(int);
            dq_putmessage(content, len);
            content += len;
        }
        Assert(col_def_buf->buf.data + col_def_buf->buf.len == content);
        pgstat_report_rowdesc_cache_hit(ROW_DESC_CACHE_PROTOCOL_B);
    } else {
        DolphinSendColumnDefinition(buf, typeinfo, targetlist, formats, psrc);
    }

    // EOF packet
    if (!(GetSessionContext()->Conn_Mysql_Info->client_capabilities & CLIENT_DEPRECATE_EOF)) {
        send_network_eof_packet();
    }
}

static List *ResolveDolphinRowDescTargetList(CachedPlanSource *psrc, Portal portal, List *fallback_target_list)
{
    if (psrc != NULL) {
        return CachedPlanGetTargetList(psrc);
    }

    if (portal != NULL) {
        return FetchPortalTargetList(portal);
    }

    return fallback_target_list;
}

inline MemoryContext changeToTmpContext(DestReceiver *self)
{
    MemoryContext old_context = CurrentMemoryContext;
    if (self->tmpContext != NULL) {
        old_context = MemoryContextSwitchTo(self->tmpContext);
    }
    return old_context;
}

static void convertBitsToBytes(char* bitStr, StringInfo buf)
{
    int bitlen = strlen(bitStr);
    int bytelen = (bitlen + BITS_PER_BYTE - 1) / BITS_PER_BYTE;
    uint8 bytes[bytelen];
    errno_t rc = memset_sp(bytes, bytelen, 0, bytelen);
    securec_check(rc, "\0", "\0");

    int bitindex = 0;
    int byteindex = bytelen - 1;
    for (int i = bitlen - 1; i >= 0; --i) {
        if (bitStr[i] == '1') {
            bytes[byteindex] |= (1 << bitindex);
        }
        bitindex++;
        if (byteindex > 0 && bitindex == BITS_PER_BYTE) {
            bitindex = 0;
            byteindex--;
        }
    }
    dq_append_int_lenenc(buf, bytelen);
    for (int i = 0; i < bytelen; ++i) {
        dq_append_int1(buf, bytes[i]);
    }
}

static inline bool is_binary_type(Oid type_oid)
{
    if (type_oid == BLOBOID || type_oid == RAWOID || type_oid == BYTEAOID) {
        return true;
    }

    if (type_oid >= FirstNormalObjectId && (type_oid == BINARYOID || type_oid == VARBINARYOID ||
        type_oid == TINYBLOBOID || type_oid == MEDIUMBLOBOID || type_oid == LONGBLOBOID)) {
        return true;
    }
    return false;
}

static char* get_output_str(PrinttupAttrInfo *state, Datum attr, bool *need_free)
{
    char *outputstr = NULL;
    Datum new_attr;
    *need_free = false;
    switch (state->typoutput) {
        case F_INT4OUT: {
            outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, int4output_buffer);
            int length = 0;
            pg_ltoa(DatumGetInt32(attr), outputstr, &length);
            break;
        }
        case F_INT8OUT: {
            outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, int8output_buffer);
            int length = 0;
            pg_lltoa(DatumGetInt64(attr), outputstr, &length);
            break;
        }
        case F_BPCHAROUT:
            outputstr = output_text_to_cstring((text*)DatumGetPointer(attr));
            if (!SQL_MODE_PAD_CHAR_TO_FULL_LENGTH()) {
                trim_trailing_space(outputstr);
            }
            *need_free = !check_need_free_varchar_output(outputstr);
            break;
        case F_VARCHAROUT:
            outputstr = output_text_to_cstring((text*)DatumGetPointer(attr));
            *need_free = !check_need_free_varchar_output(outputstr);
            break;
        case F_FLOAT4OUT: {
            outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, float4output_buffer);
            pg_ftoa<MAXFLOATWIDTH>(DatumGetFloat4(attr), outputstr);
            break;
        }
        case F_FLOAT8OUT: {
            outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, float8output_buffer);
            dolphin_dtoa<MAXDOUBLEWIDTH>(DatumGetFloat8(attr), outputstr);
            break;
        }
        case F_NUMERIC_OUT:
            new_attr = PointerGetDatum(DatumGetNumeric(attr));
            outputstr = output_numeric_out((Numeric)new_attr);
            *need_free = !check_need_free_numeric_output(outputstr);
            if (DatumGetPointer(new_attr) != DatumGetPointer(attr)) {
                pfree(DatumGetPointer(new_attr));
            }
            break;
        case F_DATE_OUT:
            outputstr = output_date_out(DatumGetDateADT(attr));
            *need_free = !check_need_free_date_output(outputstr);
            break;
        case F_VECTOR_OUT:
            outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, vectoroutput_buffer);
            PrintOutVector(outputstr, attr);
            break;
        case F_TIMESTAMP_OUT: {
            outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, timestamp_output_buffer);
            Timestamp ts = DatumGetTimestamp(attr);
            timestamp_out(ts, outputstr);
            break;
        }
        case F_TIMESTAMPTZ_OUT: {
            outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, timestamp_output_buffer);
            Timestamp ts = DatumGetTimestampTz(attr);
            timestamptz_out_internal(ts, outputstr, false);
            break;
        }
        default: {
            new_attr = state->typisvarlena ? PointerGetDatum(PG_DETOAST_DATUM(attr)) : attr;
            outputstr = OutputFunctionCall(&state->finfo, new_attr);
            *need_free = true;
            if (DatumGetPointer(new_attr) != DatumGetPointer(attr)) {
                pfree(DatumGetPointer(new_attr));
            }
            break;
        }
    }
    return outputstr;
}

static void send_textproto(TupleTableSlot *slot, DR_printtup *myState, int natts, StringInfo buf)
{
     /*
     * send the attributes of this tuple
     */
    for (int i = 0; i < natts; ++i) {
        PrinttupAttrInfo *thisState = myState->myinfo + i;
        Datum attr = slot->tts_values[i];
        char *outputstr = NULL;

        if (slot->tts_isnull[i] || thisState->attisdropped) {
            dq_append_string_lenenc(buf, NULL);
            continue;
        }

        Oid typeOid = slot->tts_tupleDescriptor->attrs[i].atttypid;
        if (IsLastInsertIdColumn(myState, slot->tts_tupleDescriptor, i)) {
            AppendLastInsertIdTextValue(buf, attr);
            continue;
        }
        if (is_binary_type(typeOid)) {
            bytea* barg = DatumGetByteaPP(attr);
            dq_append_string_lenenc(buf, VARDATA_ANY(barg), VARSIZE_ANY_EXHDR(barg));
        } else {
            bool need_free = false;
            outputstr = get_output_str(thisState, attr, &need_free);
            if (typeOid == BITOID) {
                convertBitsToBytes(outputstr, buf);
            } else {
                dq_append_string_lenenc(buf, outputstr);
            }

            if (need_free) {
                pfree(outputstr);
            }
        }
    }
}

static void send_binaryproto(TupleTableSlot *slot, DR_printtup *myState, int natts, StringInfo buf)
{
    TupleDesc desc = slot->tts_tupleDescriptor;

    const DolphinNumericParam **columns = ((DolphinPrinttupState *)myState)->columns;

    // [0x00] packet header
    dq_append_int1(buf, 0x00);

    // NULL bitmap, length= (column_count + 7 + 2) / 8
    int len = (natts + 7 + 2) / 8;
    bits8 null_bitmap[len] = {0x00};
    for (int j = 0; j < natts; j++) {
        if (slot->tts_isnull[j] || desc->attrs[j].attisdropped) {
            int byte_pos = (j + 2) / 8;
            int bit_pos = (j + 2) % 8;
            null_bitmap[byte_pos] |= 1 << bit_pos;
        }
    }

    for (int k = 0; k < len; k++) {
        dq_append_int1(buf, null_bitmap[k]);
    }

    // values for non-null columns
    for (int i = 0; i < natts; i++) {
        if (slot->tts_isnull[i] || desc->attrs[i].attisdropped) {
            continue;
        }
        if (columns != NULL && columns[i] != NULL) {
            append_data_by_dolphin_type(GetItemByTypeOid(columns[i]->type), columns[i]->value, buf);
            continue;
        }
        PrinttupAttrInfo *thisState = myState->myinfo + i;
        Datum binval = slot->tts_values[i];
        if (IsLastInsertIdColumn(myState, desc, i)) {
            AppendLastInsertIdValue(buf, binval);
            continue;
        }
        const TypeItem *item = GetItemByTypeOid(desc->attrs[i].atttypid);
        append_data_by_dolphin_type(item, binval, buf, thisState);
    }
}

void printtup(TupleTableSlot *slot, DestReceiver *self)
{
    TupleDesc typeinfo = slot->tts_tupleDescriptor;
    DR_printtup *myState = (DR_printtup *)self;
    StringInfo buf = &myState->buf;
    int natts = typeinfo->natts;
    bool is_binary_proto = GetSessionContext()->is_binary_proto;
    /* Set or update my derived attribute info, if needed */
    if (!is_binary_proto && (myState->attrinfo != typeinfo || myState->nattrs != natts)) {
        printtup_prepare_info(myState, typeinfo, natts);
    }

    /* Make sure the tuple is fully deconstructed */
    tableam_tslot_getallattrs(slot);

    MemoryContext old_context = changeToTmpContext(self);

    resetStringInfo(buf);

    if (!is_binary_proto) {
        send_textproto(slot, myState, natts, buf);
    } else {
        send_binaryproto(slot, myState, natts, buf);
    }

    (void)MemoryContextSwitchTo(old_context);

    dq_putmessage(buf->data, buf->len);
}

/*
 * Get the lookup info that printtup() needs
 */
static void printtup_prepare_info(DR_printtup *myState, TupleDesc typeinfo, int numAttrs)
{
    int16 *formats = myState->portal != NULL ? myState->portal->formats : myState->formats;
    int i;

    /* get rid of any old data */
    if (myState->myinfo != NULL) {
        pfree(myState->myinfo);
    }
    myState->myinfo = NULL;

    myState->attrinfo = typeinfo;
    myState->nattrs = numAttrs;
    myState->has_binary_format = false;
    if (numAttrs <= 0) {
        return;
    }

    if (myState->portal != NULL && myState->portal->tupDesc != NULL) {
#ifdef USE_ASSERT_CHECKING
        Assert(numAttrs <= myState->portal->tupDesc->natts);
#else
        if (numAttrs > myState->portal->tupDesc->natts) {
            ereport(ERROR, (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                    errmsg("num attrs from DN is %d, mismatch num attrs %d in portal", numAttrs, myState->portal->tupDesc->natts)));
        }
#endif
    }

    myState->myinfo = (PrinttupAttrInfo *)palloc0(numAttrs * sizeof(PrinttupAttrInfo));

    for (i = 0; i < numAttrs; i++) {
        PrinttupAttrInfo *thisState = myState->myinfo + i;
        int16 format = (formats ? formats[i] : 0);

        /*
         * for analyze global stats, because DN will send sample rows to CN,
         * if we encounter droped columns, we should send it to CN. but atttypid of dropped column
         * is invalid in pg_attribute, it will generate error, so we should do special process for the reason.
         */
        if (typeinfo->attrs[i].attisdropped) {
            typeinfo->attrs[i].atttypid = UNKNOWNOID;
        }

        thisState->attisdropped = typeinfo->attrs[i].attisdropped;
        thisState->is_anyarray = (typeinfo->attrs[i].atttypid == ANYARRAYOID);
        if (format != 0) {
            myState->has_binary_format = true;
        }
        thisState->format = format;
        if (format == 0) {
            getTypeOutputInfo(typeinfo->attrs[i].atttypid, &thisState->typoutput, &thisState->typisvarlena);
            fmgr_info(thisState->typoutput, &thisState->finfo);
            if (typeinfo->attrs[i].attcollation == BINARY_COLLATION_OID && ENABLE_MULTI_CHARSET) {
                thisState->encoding = GetDatabaseEncoding();
             } else {
                thisState->encoding = get_valid_charset_by_collation(typeinfo->attrs[i].attcollation);
            }
            construct_conversion_fmgr_info(
                thisState->encoding, u_sess->mb_cxt.ClientEncoding->encoding, (void*)&thisState->convert_finfo);
        } else if (format == 1) {
            getTypeBinaryOutputInfo(typeinfo->attrs[i].atttypid, &thisState->typsend, &thisState->typisvarlena);
            fmgr_info(thisState->typsend, &thisState->finfo);
            thisState->encoding = PG_INVALID_ENCODING; // just initialize, should not be used
            thisState->convert_finfo.fn_oid = InvalidOid;
        } else {
            ereport(ERROR, (errcode(ERRCODE_INVALID_PARAMETER_VALUE), errmsg("unsupported format code: %d", format)));
        }
    }
}

void printBatch(VectorBatch *batch, DestReceiver *self){
}

/* ----------------
 *		printtup_shutdown
 * ----------------
*/static void printtup_shutdown(DestReceiver *self)
{
    DolphinPrinttupState *receiver = (DolphinPrinttupState *)self;
    DR_printtup *myState = &receiver->base;
    pfree_ext(receiver->columns);

    ResetLastInsertIdColumnCache(myState);
    if (myState->myinfo != NULL)
        pfree(myState->myinfo);
    myState->myinfo = NULL;

    myState->attrinfo = NULL;
}

/* ----------------
 *		printtup_destroy
 * ----------------
 */
static void printtup_destroy(DestReceiver *self)
{
    ResetLastInsertIdColumnCache((DR_printtup *)self);
    pfree(self);
}

void SetSqlProcSpiStmtParams(DestReceiver *self, SPIPlanPtr plan)
{
    if (self->mydest == DestSqlProcSPI && plan) {
        DR_Dolphin_proc_printtup *dr = (DR_Dolphin_proc_printtup *)self;
        List* stmts = plan->stmt_list;
        if (stmts) {
            ListCell* lc = NULL;
            foreach (lc, stmts) {
                Node* stmt = (Node*)lfirst(lc);
                if (IsA(stmt, PlannedStmt)) {
                    if (((PlannedStmt*)stmt)->canSetTag) {
                        dr->stmt = stmt;
                        break;
                    }
                } else if (IsA(stmt, Query)) {
                    if (((Query*)stmt)->canSetTag) {
                        dr->stmt = stmt;
                        break;
                    }
                } else if (list_length(stmts) == 1) {
                    /* Utility stmts are assumed canSetTag if they're the only stmt */
                    dr->stmt = stmt;
                    break;
                }
            }
        } else {
            dr->stmt = NULL;
        }
    }
}

void spi_sql_proc_dest_startup(DestReceiver* self, int operation, TupleDesc typeinfo)
{
    DR_Dolphin_proc_printtup *myState = (DR_Dolphin_proc_printtup *)self;
    Node* stmt = myState->stmt;

    /* create buffer to be used for all messages */
    initStringInfo(&myState->buf);

    if (PG_PROTOCOL_MAJOR(FrontendProtocol) < 3) {
        /*
         * Send portal name to frontend (obsolete cruft, gone in proto 3.0)
         *
         * If portal name not specified, use "blank" portal.
         */
        const char *portalName = "blank";

        pq_puttextmessage('P', portalName);
    }

    /*
     * If we are supposed to emit row descriptions, then send the tuple
     * descriptor of the tuples.
     */
    if (myState->sendDescrip)
        SendRowDescriptionMessage(&myState->buf, typeinfo, FetchStatementTargetList(stmt), NULL, NULL);
}

/* ----------------
 *		spi_sql_proc_dest_printtup --- print a tuple in protocol 3.0,when call procedure
 * ----------------
 */

static void spi_proc_printtup_prepare_info(DR_Dolphin_proc_printtup *myState, TupleDesc typeinfo, int numAttrs)
{
    int16 *formats = NULL;
    int i;

    /* get rid of any old data */
    if (myState->myinfo != NULL) {
        pfree(myState->myinfo);
    }
    myState->myinfo = NULL;

    myState->attrinfo = typeinfo;
    myState->nattrs = numAttrs;
    myState->has_binary_format = false;
    if (numAttrs <= 0) {
        return;
    }

    myState->myinfo = (PrinttupAttrInfo *)palloc0(numAttrs * sizeof(PrinttupAttrInfo));

    for (i = 0; i < numAttrs; i++) {
        PrinttupAttrInfo *thisState = myState->myinfo + i;
        int16 format = (formats ? formats[i] : 0);

        /*
         * for analyze global stats, because DN will send sample rows to CN,
         * if we encounter droped columns, we should send it to CN. but atttypid of dropped column
         * is invalid in pg_attribute, it will generate error, so we should do special process for the reason.
         */
        if (typeinfo->attrs[i].attisdropped) {
            typeinfo->attrs[i].atttypid = UNKNOWNOID;
        }

        thisState->attisdropped = typeinfo->attrs[i].attisdropped;
        thisState->is_anyarray = (typeinfo->attrs[i].atttypid == ANYARRAYOID);
        if (format != 0) {
            myState->has_binary_format = true;
        }
        thisState->format = format;
        if (format == 0) {
            getTypeOutputInfo(typeinfo->attrs[i].atttypid, &thisState->typoutput, &thisState->typisvarlena);
            fmgr_info(thisState->typoutput, &thisState->finfo);
        } else if (format == 1) {
            getTypeBinaryOutputInfo(typeinfo->attrs[i].atttypid, &thisState->typsend, &thisState->typisvarlena);
            fmgr_info(thisState->typsend, &thisState->finfo);
        } else {
            ereport(ERROR, (errcode(ERRCODE_INVALID_PARAMETER_VALUE), errmsg("unsupported format code: %d", format)));
        }
    }
}


void spi_sql_proc_dest_printtup(TupleTableSlot *slot, DestReceiver *self)
{
    TupleDesc typeinfo = slot->tts_tupleDescriptor;
    DR_Dolphin_proc_printtup *myState = (DR_Dolphin_proc_printtup *)self;
    StringInfo buf = &myState->buf;
    int natts = typeinfo->natts;
    int i;
    bool needFree = false;
    /* just as we define in backend/commands/analyze.cpp */
#define WIDTH_THRESHOLD 1024

    /* Set or update my derived attribute info, if needed */
    if (myState->attrinfo != typeinfo || myState->nattrs != natts)
        spi_proc_printtup_prepare_info(myState, typeinfo, natts);

#ifdef PGXC

    /*
     * The datanodes would have sent all attributes in TEXT form. But
     * if the client has asked for any attribute to be sent in a binary format,
     * then we must decode the datarow and send every attribute in the format
     * that the client has asked for. Otherwise its ok to just forward the
     * datarow as it is.
     */
    if (slot->tts_dataRow != NULL && (pg_get_client_encoding() == GetDatabaseEncoding()) &&
        !myState->has_binary_format) {
        pq_beginmessage_reuse(buf, 'D');
        appendBinaryStringInfo(buf, slot->tts_dataRow, slot->tts_dataLen);
        pq_endmessage_reuse(buf);
        StreamTimeSerilizeEnd(t_thrd.pgxc_cxt.GlobalNetInstr);
        return;
    }
#endif

    /* Make sure the tuple is fully deconstructed */
    tableam_tslot_getallattrs(slot);

    MemoryContext old_context = changeToTmpContext(self);
    /*
     * Prepare a DataRow message
     */
    pq_beginmessage_reuse(buf, 'D');

    pq_sendint16(buf, natts);

    /*
     * send the attributes of this tuple
     */
    for (i = 0; i < natts; ++i) {
        PrinttupAttrInfo *thisState = myState->myinfo + i;
        Datum attr = slot->tts_values[i];

        /*
         * skip null value attribute,
         * we need to skip the droped columns for analyze global stats.
         */
        if (slot->tts_isnull[i] || thisState->attisdropped) {
            pq_sendint32(buf, (uint32)-1);
            continue;
        }

        if (thisState->is_anyarray && slot->tts_dataRow != NULL) {
            /*
             * For ANYARRAY type, the not null DataRow-based tuple indicates the value in
             * attr had been converted to CSTRING type previously by using anyarray_out.
             * just send over the DataRow message as we received it.
             */
            pq_sendcountedtext_printtup(buf, (char *)attr, strlen((char *)attr), thisState->encoding, (void*)&thisState->convert_finfo);
        } else {
            if (thisState->format == 0) {
                /* Text output */
                char *outputstr = NULL;
#ifndef ENABLE_MULTIPLE_NODES
                t_thrd.xact_cxt.callPrint = true;
#endif
                needFree = false;
                switch (thisState->typoutput) {
                    case F_INT4OUT: {
                        outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, int4output_buffer);
                        int length = 0;
                        pg_ltoa(DatumGetInt32(attr), outputstr, &length);
#ifndef ENABLE_MULTIPLE_NODES
                        t_thrd.xact_cxt.callPrint = false;
#endif
                        pq_sendcountedtext_printtup(buf, outputstr, length, thisState->encoding,
                                                    (void *)&thisState->convert_finfo);
                        continue;
                    }
                    case F_INT8OUT: {
                        outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, int8output_buffer);
                        int length = 0;
                        pg_lltoa(DatumGetInt64(attr), outputstr, &length);
#ifndef ENABLE_MULTIPLE_NODES
                        t_thrd.xact_cxt.callPrint = false;
#endif
                        pq_sendcountedtext_printtup(buf, outputstr, length, thisState->encoding,
                                                    (void *)&thisState->convert_finfo);
                        continue;
                    }
                    case F_FLOAT4OUT: {
                        outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, float4output_buffer);
                        pg_ftoa<MAXFLOATWIDTH>(DatumGetFloat4(attr), outputstr);
                        pq_sendcountedtext_printtup(buf, outputstr, std::strlen(outputstr), thisState->encoding,
                                                    (void*)&thisState->convert_finfo);
                        continue;
                    }
                    case F_FLOAT8OUT: {
                        outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, float8output_buffer);
                        dolphin_dtoa<MAXDOUBLEWIDTH>(DatumGetFloat8(attr), outputstr);
                        pq_sendcountedtext_printtup(buf, outputstr, std::strlen(outputstr), thisState->encoding,
                                                    (void *)&thisState->convert_finfo);
                        continue;
                    }
                    case F_BPCHAROUT:
                        /* support dolphin customizing bpcharout */
                        outputstr = OutputFunctionCall(&thisState->finfo, attr);
                        needFree = true;
                        break;
                    case F_VARCHAROUT:
                        outputstr = output_text_to_cstring((text*)DatumGetPointer(attr));
                        needFree = !check_need_free_varchar_output(outputstr);
                        break;
                    case F_NUMERIC_OUT:
                        outputstr = output_numeric_out(DatumGetNumeric(attr));
                        needFree = !check_need_free_numeric_output(outputstr);
                        break;
                    case F_DATE_OUT:
                        /* support dolphin customizing dateout */
                        outputstr = OutputFunctionCall(&thisState->finfo, attr);
                        needFree = true;
                        break;
                    default:
                        outputstr = OutputFunctionCall(&thisState->finfo, attr);
                        needFree = true;
                        break;
                }
#ifndef ENABLE_MULTIPLE_NODES
                t_thrd.xact_cxt.callPrint = false;
#endif
                pq_sendcountedtext_printtup(buf, outputstr, strlen(outputstr), thisState->encoding, (void*)&thisState->convert_finfo);
                if (needFree) {
                    pfree(outputstr);
                }
            } else {
                /* Binary output */
                bytea *outputbytes = NULL;

                outputbytes = SendFunctionCall(&thisState->finfo, attr);
                pq_sendint32(buf, VARSIZE(outputbytes) - VARHDRSZ);
                pq_sendbytes(buf, VARDATA(outputbytes), VARSIZE(outputbytes) - VARHDRSZ);
                pfree(outputbytes);
            }
        }
    }

    (void)MemoryContextSwitchTo(old_context);

    pq_endmessage_reuse(buf);
}

/* ----------------
 *		spi_sql_proc_dest_destroy
 * ----------------
 */
static void spi_sql_proc_dest_shutdown(DestReceiver *self)
{
    DR_Dolphin_proc_printtup *myState = (DR_Dolphin_proc_printtup *)self;

    if (myState->myinfo != NULL)
        pfree(myState->myinfo);
    myState->myinfo = NULL;

    myState->attrinfo = NULL;
}

/* ----------------
 *		spi_sql_proc_dest_destroy
 * ----------------
 */
static void spi_sql_proc_dest_destroy(DestReceiver *self)
{
    pfree(self);
}

inline void AddCheckInfo(StringInfo buf)
{
    StringInfoData buf_check;
    bool is_check_added = false;

    /* add check info  for datanode and coordinator */
    if (IS_SPQ_EXECUTOR || IsConnFromCoord()) {
#ifdef USE_ASSERT_CHECKING
        initStringInfo(&buf_check);
        AddCheckMessage(&buf_check, buf, false);
        is_check_added = true;
#else
        if (anls_opt_is_on(ANLS_STREAM_DATA_CHECK)) {
            initStringInfo(&buf_check);
            AddCheckMessage(&buf_check, buf, false);
            is_check_added = true;
        }
#endif

        if (unlikely(is_check_added)) {
            pfree(buf->data);
            buf->len = buf_check.len;
            buf->maxlen = buf_check.maxlen;
            buf->data = buf_check.data;
        }
    }
}

#ifdef DOLPHIN
bool is_req_from_gsql()
{
    return strcmp(u_sess->attr.attr_common.application_name, "gsql") == 0;
}

bool inline is_type_support_not_escape_zero(Oid type)
{
    return type >= FirstNormalObjectId && BINARYOID == type;
}

void dolphin_pq_sendcountedtext_binary_printtup(StringInfo buf, const char* str, int slen, int src_encoding, void* convert_finfo)
{
    char* p = (char*)str;
    char* p2 = NULL;

    if (unlikely(src_encoding != u_sess->mb_cxt.ClientEncoding->encoding)) {
        int check_len = strlen(str);
        p = pg_any_to_client(str, check_len, src_encoding, convert_finfo);
        if (unlikely(p != str)) {
            p2 = (char*)palloc(slen + 1);
            errno_t rc = memset_sp(p2, slen + 1, 0, slen + 1);
            securec_check(rc, "\0", "\0");
            rc = memcpy_sp(p2, (size_t)slen, p, (size_t)strlen(p));
            securec_check(rc, "\0", "\0");
            pfree(p);
            p = p2;
        }
    }
    if (unlikely(p != str)) { /* actual conversion has been done? */
        enlargeStringInfo(buf, slen + sizeof(uint32));
        pq_writeint32(buf, (uint32)slen);
        errno_t rc = memcpy_sp(buf->data + buf->len, (size_t)(buf->maxlen - buf->len), p, (size_t)slen);
        securec_check(rc, "\0", "\0");
        buf->len += slen;
        buf->data[buf->len] = '\0';
        pfree(p);
        p = NULL;
    } else {
        enlargeStringInfo(buf, slen + sizeof(uint32));
        pq_writeint32(buf, (uint32)slen);
        errno_t rc = memcpy_sp(buf->data + buf->len, (size_t)(buf->maxlen - buf->len), str, (size_t)slen);
        securec_check(rc, "\0", "\0");
        buf->len += slen;
        buf->data[buf->len] = '\0';
    }
}


void dolphin_default_printtup(TupleTableSlot *slot, DestReceiver *self)
{
    TupleDesc typeinfo = slot->tts_tupleDescriptor;
    DR_printtup *myState = (DR_printtup *)self;
    StringInfo buf = &myState->buf;
    int natts = typeinfo->natts;
    int i;
    bool need_free = false;
    /* just as we define in backend/commands/analyze.cpp */
#define WIDTH_THRESHOLD 1024

    /* Set or update my derived attribute info, if needed */
    if (myState->attrinfo != typeinfo || myState->nattrs != natts)
        printtup_prepare_info(myState, typeinfo, natts);

#ifdef PGXC

    /*
     * The datanodes would have sent all attributes in TEXT form. But
     * if the client has asked for any attribute to be sent in a binary format,
     * then we must decode the datarow and send every attribute in the format
     * that the client has asked for. Otherwise its ok to just forward the
     * datarow as it is.
     */
    if (slot->tts_dataRow != NULL && (pg_get_client_encoding() == GetDatabaseEncoding()) &&
        !myState->has_binary_format) {
        pq_beginmessage_reuse(buf, 'D');
        appendBinaryStringInfo(buf, slot->tts_dataRow, slot->tts_dataLen);
        AddCheckInfo(buf);
        pq_endmessage_reuse(buf);
        return;
    }
#endif

    /* Make sure the tuple is fully deconstructed */
    tableam_tslot_getallattrs(slot);

    MemoryContext old_context = changeToTmpContext(self);
    /*
     * Prepare a DataRow message
     */
    pq_beginmessage_reuse(buf, 'D');

    pq_sendint16(buf, natts);

    /*
     * send the attributes of this tuple
     */
    for (i = 0; i < natts; ++i) {
        PrinttupAttrInfo *thisState = myState->myinfo + i;
        Datum attr = slot->tts_values[i];

        /*
         * skip null value attribute,
         * we need to skip the droped columns for analyze global stats.
         */
        if (slot->tts_isnull[i] || thisState->attisdropped) {
            pq_sendint32(buf, (uint32)-1);
            continue;
        }

        if (thisState->is_anyarray && slot->tts_dataRow != NULL) {
            /*
             * For ANYARRAY type, the not null DataRow-based tuple indicates the value in
             * attr had been converted to CSTRING type previously by using anyarray_out.
             * just send over the DataRow message as we received it.
             */
            pq_sendcountedtext_printtup(buf, (char *)attr, strlen((char *)attr), thisState->encoding, (void*)&thisState->convert_finfo);
        } else {
            if (thisState->format == 0) {
                /* Text output */
                char *outputstr = NULL;
                char *zero_without_escape_output = NULL;
                int actual_len = 0;
#ifndef ENABLE_MULTIPLE_NODES
                t_thrd.xact_cxt.callPrint = true;
#endif
                need_free = false;
                switch (thisState->typoutput) {
                    case F_INT4OUT: {
                        outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, int4output_buffer);
                        int length = 0;
                        pg_ltoa(DatumGetInt32(attr), outputstr, &length);
#ifndef ENABLE_MULTIPLE_NODES
                        t_thrd.xact_cxt.callPrint = false;
#endif
                        pq_sendcountedtext_printtup(buf, outputstr, length, thisState->encoding,
                                                    (void *)&thisState->convert_finfo);
                        continue;
                    }
                    case F_INT8OUT: {
                        outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, int8output_buffer);
                        int length = 0;
                        pg_lltoa(DatumGetInt64(attr), outputstr, &length);
#ifndef ENABLE_MULTIPLE_NODES
                        t_thrd.xact_cxt.callPrint = false;
#endif
                        pq_sendcountedtext_printtup(buf, outputstr, length, thisState->encoding,
                                                    (void *)&thisState->convert_finfo);
                        continue;
                    }
                    case F_BPCHAROUT:
                        outputstr = output_text_to_cstring((text*)DatumGetPointer(attr));
                        if (!SQL_MODE_PAD_CHAR_TO_FULL_LENGTH()) {
                            trim_trailing_space(outputstr);
                        }
                        need_free = !check_need_free_varchar_output(outputstr);
                        break;
                    case F_VARCHAROUT:
                        outputstr = output_text_to_cstring((text*)DatumGetPointer(attr));
                        need_free = !check_need_free_varchar_output(outputstr);
                        break;
                    case F_FLOAT4OUT: {
                        outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, float4output_buffer);
                        pg_ftoa<MAXFLOATWIDTH>(DatumGetFloat4(attr), outputstr);
                        pq_sendcountedtext_printtup(buf, outputstr, std::strlen(outputstr), thisState->encoding,
                                                    (void*)&thisState->convert_finfo);
                        continue;
                    }
                    case F_FLOAT8OUT: {
                        outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, float8output_buffer);
                        dolphin_dtoa<MAXDOUBLEWIDTH>(DatumGetFloat8(attr), outputstr);
                        pq_sendcountedtext_printtup(buf, outputstr, std::strlen(outputstr), thisState->encoding,
                                                    (void *)&thisState->convert_finfo);
                        continue;
                    }
                    case F_NUMERIC_OUT:
                        outputstr = output_numeric_out(DatumGetNumeric(attr), true);
                        need_free = !check_need_free_numeric_output(outputstr);
                        break;
                    case F_DATE_OUT:
                        outputstr = output_date_out(DatumGetDateADT(attr));
                        need_free = !check_need_free_date_output(outputstr);
                        break;
                    case F_VECTOR_OUT:
                        outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, vectoroutput_buffer);
                        PrintOutVector(outputstr, attr);
                        break;
                    case F_TIMESTAMP_OUT: {
                        outputstr = KNL_UTILS_GUC_FIELD(&u_sess->utils_cxt, timestamp_output_buffer);
                        Timestamp ts = DatumGetTimestamp(attr);

                        timestamp_out(ts, outputstr);
                        break;
                    }
                    default:
                        outputstr = OutputFunctionCall(&thisState->finfo, attr);
                        if (typeinfo->attrs[i].atttypid == YEAROID && strcmp(outputstr, "0") == 0) {
                            pfree(outputstr);
                            outputstr = pstrdup("0000");
                        }
                        need_free = false;
                        break;
                }
#ifndef ENABLE_MULTIPLE_NODES
                t_thrd.xact_cxt.callPrint = false;
#endif
                if (is_type_support_not_escape_zero(typeinfo->attrs[i].atttypid) &&
                    SQL_MODE_NOT_ESCAPE_ZERO_IN_BINARY() && is_req_from_jdbc()) {
                    int escape_len = strlen(outputstr);
                    zero_without_escape_output = (char*)palloc(escape_len + 1);
                    for (int i = 0; i < escape_len; i++) {
                        if ((i + 3 < escape_len) && outputstr[i] == '\\' && outputstr[i + 1] == '0' &&
                            outputstr[i + 2] == '0' &&  outputstr[i + 3] == '0') {
                            zero_without_escape_output[actual_len++] = 0;
                            i = i + 3;
                        } else {
                            zero_without_escape_output[actual_len++] = outputstr[i];
                        }
                    }
                    zero_without_escape_output[actual_len] = '\0';
                    dolphin_pq_sendcountedtext_binary_printtup(buf, zero_without_escape_output, actual_len, thisState->encoding, (void*)&thisState->convert_finfo);
                    pfree(zero_without_escape_output);
                } else {
                    pq_sendcountedtext_printtup(buf, outputstr, strlen(outputstr), thisState->encoding, (void*)&thisState->convert_finfo);
                }
                if (need_free) {
                    pfree(outputstr);
                }
            } else {
                /* Binary output */
                bytea *outputbytes = NULL;
                outputbytes = SendFunctionCall(&thisState->finfo, attr);
                pq_sendint32(buf, VARSIZE(outputbytes) - VARHDRSZ);
                pq_sendbytes(buf, VARDATA(outputbytes), VARSIZE(outputbytes) - VARHDRSZ);
                pfree(outputbytes);
            }
        }
    }

    (void)MemoryContextSwitchTo(old_context);

    AddCheckInfo(buf);
    pq_endmessage_reuse(buf);
}


static void dolphin_default_printtup_startup(DestReceiver *self, int operation, TupleDesc typeinfo)
{
    DR_printtup *myState = (DR_printtup *)self;
    Portal portal = myState->portal;
    CachedPlanSource *psrc = ResolveRowDescPlanSource(portal);

    /* create buffer to be used for all messages */
    initStringInfo(&myState->buf);

    if (PG_PROTOCOL_MAJOR(FrontendProtocol) < 3) {
        /*
         * Send portal name to frontend (obsolete cruft, gone in proto 3.0)
         *
         * If portal name not specified, use "blank" portal.
         */
        const char *portalName = portal->name;

        if (portalName == NULL || portalName[0] == '\0')
            portalName = "blank";

        pq_puttextmessage('P', portalName);
    }

    /*
     * If we are supposed to emit row descriptions, then send the tuple
     * descriptor of the tuples.
     */
    if (myState->sendDescrip)
        SendRowDescriptionMessage(&myState->buf,
            typeinfo,
            ResolveDolphinRowDescTargetList(psrc, portal, NIL),
            portal->formats,
            psrc);

    /* ----------------
     * We could set up the derived attr info at this time, but we postpone it
     * until the first call of printtup, for 2 reasons:
     * 1. We don't waste time (compared to the old way) if there are no
     *	  tuples at all to output.
     * 2. Checking in printtup allows us to handle the case that the tuples
     *	  change type midway through (although this probably can't happen in
     *	  the current executor).
     * ----------------
     */
}


static void dolphin_default_printtup_shutdown(DestReceiver *self)
{
    DR_printtup *myState = (DR_printtup *)self;

    if (myState->myinfo != NULL)
        pfree(myState->myinfo);
    myState->myinfo = NULL;

    myState->attrinfo = NULL;
}


static void dolphin_default_printtup_destroy(DestReceiver *self)
{
    pfree(self);
}


DestReceiver* dophin_default_printtup_create_DR(CommandDest dest)
{
    DR_printtup *self = (DR_printtup *)palloc0(sizeof(DR_printtup));

    if (StreamTopConsumerAmI())
        self->pub.receiveSlot = printtupStream;
    else
        self->pub.receiveSlot = dolphin_default_printtup; /* might get changed later */

    self->pub.sendBatch = printBatch;
    self->pub.rStartup = dolphin_default_printtup_startup;
    self->pub.rShutdown = dolphin_default_printtup_shutdown;
    self->pub.rDestroy = dolphin_default_printtup_destroy;
    self->pub.sendRowDesc = SendRowDescriptionMessage;
    self->pub.finalizeLocalStream = NULL;
    self->pub.mydest = dest;
    self->pub.tmpContext = NULL;

    /*
     * Send T message automatically if DestRemote, but not if
     * DestRemoteExecute
     */
    self->sendDescrip = (dest == DestRemote);

    self->attrinfo = NULL;
    self->nattrs = 0;
    self->myinfo = NULL;
    self->formats = NULL;

    return (DestReceiver *)self;
}

#endif
