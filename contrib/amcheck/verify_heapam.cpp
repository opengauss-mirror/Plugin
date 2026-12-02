/*-------------------------------------------------------------------------
 *
 * verify_heapam.cpp
 *	  Functions to check openGauss astore heap relations for corruption
 *
 * Ported from PostgreSQL contrib/amcheck/verify_heapam.c (amcheck 1.4).
 * openGauss specifics:
 *	- Transaction IDs are 64-bit.  Tuples store 32-bit offsets relative to the
 *	  page's pd_xid_base (pd_multi_base for multixacts), so there is no epoch
 *	  arithmetic; ranges are checked against nextXid, oldestXid and
 *	  pg_class.relfrozenxid64 / relminmxid directly.
 *	- There is no old-style VACUUM FULL (HEAP_MOVED_*): those infomask bits are
 *	  used for HEAP_HAS_8BYTE_UID instead, and t_hoff accounts for the OID and
 *	  UID fields.
 *	- The visibility map has no all-frozen bit, so skip => 'all-frozen' never
 *	  skips a page.
 *	- Besides on-disk TOAST pointers, openGauss stores bucket, LOB and huge
 *	  (>1GB) external pointers.  Their tags are validated, but only plain
 *	  on-disk TOAST pointers are reconciled with the TOAST table.
 *	- Row-compressed tuples (HEAP_COMPRESSED) are not decoded; only their
 *	  headers and visibility are checked.
 *	- UStore, column store, partitioned and hash bucket tables, and sequences
 *	  (which openGauss stores in their own page format) are rejected.
 *
 * Portions Copyright (c) 2016-2024, PostgreSQL Global Development Group
 * Portions Copyright (c) 2026, openGauss Contributors
 *
 * IDENTIFICATION
 *	  contrib/amcheck/verify_heapam.cpp
 *
 *-------------------------------------------------------------------------
 */
#include "postgres.h"
#include "knl/knl_variable.h"

#include "access/genam.h"
#include "access/heapam.h"
#include "access/multixact.h"
#include "access/transam.h"
#include "access/tuptoaster.h"
#include "access/visibilitymap.h"
#include "access/xact.h"
#include "catalog/pg_class.h"
#include "funcapi.h"
#include "miscadmin.h"
#include "storage/buf/bufmgr.h"
#include "storage/lock/lwlock.h"
#include "storage/procarray.h"
#include "utils/builtins.h"
#include "utils/fmgroids.h"
#include "utils/rel.h"
#include "utils/rel_gs.h"
#include "utils/snapmgr.h"
#include "utils/syscache.h"

extern "C" Datum verify_heapam(PG_FUNCTION_ARGS);

PG_FUNCTION_INFO_V1(verify_heapam);

/* The number of columns in tuples returned by verify_heapam */
#define HEAPCHECK_RELATION_COLS 4

/* Columns of the tuples returned by verify_heapam */
#define HEAPCHECK_COL_BLKNO 0
#define HEAPCHECK_COL_OFFNUM 1
#define HEAPCHECK_COL_ATTNUM 2
#define HEAPCHECK_COL_MSG 3

/* Argument positions of verify_heapam() */
#define VERIFY_HEAPAM_ARG_RELATION 0
#define VERIFY_HEAPAM_ARG_ON_ERROR_STOP 1
#define VERIFY_HEAPAM_ARG_CHECK_TOAST 2
#define VERIFY_HEAPAM_ARG_SKIP 3
#define VERIFY_HEAPAM_ARG_STARTBLOCK 4
#define VERIFY_HEAPAM_ARG_ENDBLOCK 5

/* Attribute numbers of chunk_seq and chunk_data in a TOAST table */
#define TOAST_CHUNK_SEQ_ATTNUM 2
#define TOAST_CHUNK_DATA_ATTNUM 3

/* The largest valid toast va_rawsize */
#define VARLENA_SIZE_LIMIT 0x3FFFFFFF

/*
 * Despite the name, we use this for reporting problems with both XIDs and
 * MXIDs.
 */
typedef enum XidBoundsViolation {
    XID_INVALID,
    XID_IN_FUTURE,
    XID_PRECEDES_CLUSTERMIN,
    XID_PRECEDES_RELMIN,
    XID_BOUNDS_OK,
} XidBoundsViolation;

typedef enum XidCommitStatus {
    CHK_XID_COMMITTED,
    CHK_XID_IS_CURRENT_XID,
    CHK_XID_IN_PROGRESS,
    CHK_XID_ABORTED,
} XidCommitStatus;

typedef enum SkipPages {
    SKIP_PAGES_ALL_FROZEN,
    SKIP_PAGES_ALL_VISIBLE,
    SKIP_PAGES_NONE,
} SkipPages;

/*
 * Struct holding information about a toasted attribute sufficient to both
 * check the toasted attribute and, if found to be corrupt, to report where it
 * was encountered in the main table.
 */
typedef struct ToastedAttribute {
    struct varatt_external toast_pointer;
    BlockNumber blkno;   /* block in main table */
    OffsetNumber offnum; /* offset in main table */
    AttrNumber attnum;   /* attribute in main table */
} ToastedAttribute;

/*
 * Struct holding the running context information during
 * a lifetime of a verify_heapam execution.
 */
typedef struct HeapCheckContext {
    /*
     * Cached copies of values from ShmemVariableCache.
     */
    TransactionId next_xid;   /* ShmemVariableCache->nextXid */
    TransactionId oldest_xid; /* ShmemVariableCache->oldestXid */
    TransactionId safe_xmin;  /* this XID and newer ones can't become
                               * all-visible while we're running */

    /*
     * Cached copy of the next multixact to be assigned
     */
    MultiXactId next_mxact;

    /*
     * Cached copies of the most recently checked xid and its status.
     */
    TransactionId cached_xid;
    XidCommitStatus cached_status;

    /* Values concerning the heap relation being checked */
    Relation rel;
    TransactionId relfrozenxid;
    MultiXactId relminmxid;
    Relation toast_rel;
    Relation toast_index;

    /* Values for iterating over pages in the relation */
    BlockNumber blkno;
    BufferAccessStrategy bstrategy;
    Buffer buffer;
    Page page;
    TransactionId xid_base;   /* base of 32-bit xids stored on page */
    TransactionId multi_base; /* base of 32-bit multixact ids stored on page */

    /* Values for iterating over tuples within a page */
    OffsetNumber offnum;
    ItemId itemid;
    uint16 lp_len;
    uint16 lp_off;
    HeapTupleHeader tuphdr;
    int natts;

    /* Values for iterating over attributes within the tuple */
    uint32 offset; /* offset in tuple data */
    AttrNumber attnum;

    /* True if tuple's xmax makes it eligible for pruning */
    bool tuple_could_be_pruned;

    /*
     * List of ToastedAttribute structs for toasted attributes which are not
     * eligible for pruning and should be checked
     */
    List *toasted_attributes;

    /* Whether verify_heapam has yet encountered any corrupt tuples */
    bool is_corrupt;

    /* The descriptor and tuplestore for verify_heapam's result tuples */
    TupleDesc tupdesc;
    Tuplestorestate *tupstore;
} HeapCheckContext;

/* Internal implementation */
static void check_tuple(HeapCheckContext *ctx, bool *xmin_commit_status_ok, XidCommitStatus *xmin_commit_status);
static void check_toast_tuple(HeapTuple toasttup, HeapCheckContext *ctx, ToastedAttribute *ta,
                              int32 *expected_chunk_seq, uint32 extsize);

static bool check_tuple_attribute(HeapCheckContext *ctx);
static void check_toasted_attribute(HeapCheckContext *ctx, ToastedAttribute *ta);

static bool check_tuple_header(HeapCheckContext *ctx);
static bool check_tuple_visibility(HeapCheckContext *ctx, bool *xmin_commit_status_ok,
                                   XidCommitStatus *xmin_commit_status);

static void report_corruption(HeapCheckContext *ctx, char *msg);
static void report_toast_corruption(HeapCheckContext *ctx, ToastedAttribute *ta, char *msg);
static void update_cached_xid_range(HeapCheckContext *ctx);
static void update_cached_mxid_range(HeapCheckContext *ctx);
static XidBoundsViolation check_mxid_in_range(MultiXactId mxid, HeapCheckContext *ctx);
static XidBoundsViolation check_mxid_valid_in_rel(MultiXactId mxid, HeapCheckContext *ctx);
static XidBoundsViolation get_xid_status(TransactionId xid, HeapCheckContext *ctx, XidCommitStatus *status);

/*
 * The xmin of a tuple, taking the page's xid base and frozen hint bits into
 * account (like PostgreSQL's HeapTupleHeaderGetXmin()).
 */
static inline TransactionId ctx_tuple_xmin(const HeapCheckContext *ctx, HeapTupleHeader tuphdr)
{
    if (HeapTupleHeaderXminFrozen(tuphdr)) {
        return FrozenTransactionId;
    }
    return ShortTransactionIdToNormal(ctx->xid_base, tuphdr->t_choice.t_heap.t_xmin);
}

/* The raw xmax of a tuple: a transaction ID or a MultiXactId */
static inline TransactionId ctx_tuple_raw_xmax(const HeapCheckContext *ctx, HeapTupleHeader tuphdr)
{
    TransactionId base = (tuphdr->t_infomask & HEAP_XMAX_IS_MULTI) ? ctx->multi_base : ctx->xid_base;

    return ShortTransactionIdToNormal(base, tuphdr->t_choice.t_heap.t_xmax);
}

/*
 * The xid that updated or deleted the tuple.  For a multixact this looks up
 * the members, so callers must have verified that the multixact is in range.
 */
static TransactionId ctx_tuple_update_xid(const HeapCheckContext *ctx, HeapTupleHeader tuphdr, uint32 len)
{
    if (!(tuphdr->t_infomask & HEAP_XMAX_INVALID) && (tuphdr->t_infomask & HEAP_XMAX_IS_MULTI) &&
        !(tuphdr->t_infomask2 & HEAP_XMAX_LOCK_ONLY)) {
        HeapTupleData tuple;

        tuple.t_data = tuphdr;
        tuple.t_len = len;
        tuple.t_xid_base = ctx->xid_base;
        tuple.t_multi_base = ctx->multi_base;
        return HeapTupleMultiXactGetUpdateXid(&tuple);
    }
    return ctx_tuple_raw_xmax(ctx, tuphdr);
}

/* Set up the tuplestore for a materialized SRF result */
static void init_materialized_srf(FunctionCallInfo fcinfo, HeapCheckContext *ctx)
{
    ReturnSetInfo *rsinfo = (ReturnSetInfo *)fcinfo->resultinfo;
    TupleDesc tupdesc;
    MemoryContext oldcontext;

    if (rsinfo == NULL || !IsA(rsinfo, ReturnSetInfo)) {
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                        errmsg("set-valued function called in context that cannot accept a set")));
    }
    if (!(rsinfo->allowedModes & SFRM_Materialize)) {
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                        errmsg("materialize mode required, but it is not allowed in this context")));
    }
    if (get_call_result_type(fcinfo, NULL, &tupdesc) != TYPEFUNC_COMPOSITE) {
        ereport(ERROR, (errcode(ERRCODE_DATATYPE_MISMATCH), errmsg("return type must be a row type")));
    }

    oldcontext = MemoryContextSwitchTo(rsinfo->econtext->ecxt_per_query_memory);
    ctx->tupdesc = CreateTupleDescCopy(tupdesc);
    ctx->tupstore = tuplestore_begin_heap((rsinfo->allowedModes & SFRM_Materialize_Random) != 0, false,
                                          u_sess->attr.attr_memory.work_mem);
    rsinfo->returnMode = SFRM_Materialize;
    rsinfo->setResult = ctx->tupstore;
    rsinfo->setDesc = ctx->tupdesc;
    MemoryContextSwitchTo(oldcontext);
}

/* Read pg_class.relminmxid, which is not part of the relcache entry */
static MultiXactId get_relation_minmxid(Relation rel)
{
    HeapTuple classtup;
    Datum datum;
    bool isnull = true;
    MultiXactId result = InvalidMultiXactId;

    classtup = SearchSysCache1(RELOID, ObjectIdGetDatum(RelationGetRelid(rel)));
    if (HeapTupleIsValid(classtup)) {
        datum = SysCacheGetAttr(RELOID, classtup, Anum_pg_class_relminmxid, &isnull);
        if (!isnull) {
            result = DatumGetTransactionId(datum);
        }
        ReleaseSysCache(classtup);
    }
    return result;
}

/*
 * Scan and report corruption in heap pages, optionally reconciling toasted
 * attributes with entries in the associated toast table.  Intended to be
 * called from SQL with the following parameters:
 *
 *   relation:
 *     The Oid of the heap relation to be checked.
 *
 *   on_error_stop:
 *     Whether to stop at the end of the first page for which errors are
 *     detected.  Note that multiple rows may be returned.
 *
 *   check_toast:
 *     Whether to check each toasted attribute against the toast table to
 *     verify that it can be found there.
 *
 *   skip:
 *     What kinds of pages in the heap relation should be skipped.  Valid
 *     options are "all-visible", "all-frozen", and "none".
 *
 * Returns to the SQL caller a set of tuples, each containing the location
 * and a description of a corruption found in the heap.
 *
 * This code goes to some trouble to avoid crashing the server even if the
 * table pages are badly corrupted, but it's probably not perfect. If
 * check_toast is true, we'll use regular index lookups to try to fetch TOAST
 * tuples, which can certainly cause crashes if the right kind of corruption
 * exists in the toast table or index. No matter what parameters you pass,
 * we can't protect against crashes that might occur trying to look up the
 * commit status of transaction IDs (though we avoid trying to do such lookups
 * for transaction IDs that can't legally appear in the table).
 */
Datum verify_heapam(PG_FUNCTION_ARGS)
{
    HeapCheckContext ctx;
    Buffer vmbuffer = InvalidBuffer;
    Oid relid;
    bool on_error_stop;
    bool check_toast;
    SkipPages skip_option = SKIP_PAGES_NONE;
    BlockNumber first_block;
    BlockNumber last_block;
    BlockNumber nblocks;
    const char *skip;
    char relkind;

    /* Check supplied arguments */
    if (PG_ARGISNULL(VERIFY_HEAPAM_ARG_RELATION)) {
        ereport(ERROR, (errcode(ERRCODE_INVALID_PARAMETER_VALUE), errmsg("relation cannot be null")));
    }
    relid = PG_GETARG_OID(VERIFY_HEAPAM_ARG_RELATION);

    if (PG_ARGISNULL(VERIFY_HEAPAM_ARG_ON_ERROR_STOP)) {
        ereport(ERROR, (errcode(ERRCODE_INVALID_PARAMETER_VALUE), errmsg("on_error_stop cannot be null")));
    }
    on_error_stop = PG_GETARG_BOOL(VERIFY_HEAPAM_ARG_ON_ERROR_STOP);

    if (PG_ARGISNULL(VERIFY_HEAPAM_ARG_CHECK_TOAST)) {
        ereport(ERROR, (errcode(ERRCODE_INVALID_PARAMETER_VALUE), errmsg("check_toast cannot be null")));
    }
    check_toast = PG_GETARG_BOOL(VERIFY_HEAPAM_ARG_CHECK_TOAST);

    if (PG_ARGISNULL(VERIFY_HEAPAM_ARG_SKIP)) {
        ereport(ERROR, (errcode(ERRCODE_INVALID_PARAMETER_VALUE), errmsg("skip cannot be null")));
    }
    skip = text_to_cstring(PG_GETARG_TEXT_PP(VERIFY_HEAPAM_ARG_SKIP));
    if (pg_strcasecmp(skip, "all-visible") == 0) {
        skip_option = SKIP_PAGES_ALL_VISIBLE;
    } else if (pg_strcasecmp(skip, "all-frozen") == 0) {
        /*
         * Accepted for compatibility with PostgreSQL callers, but tell the
         * user that every page is going to be read.
         */
        skip_option = SKIP_PAGES_ALL_FROZEN;
        ereport(NOTICE, (errmsg("skip option \"all-frozen\" has no effect, all pages will be checked"),
                         errdetail("The openGauss visibility map does not track all-frozen pages."),
                         errhint("Use skip => 'all-visible' to skip all-visible pages.")));
    } else if (pg_strcasecmp(skip, "none") == 0) {
        skip_option = SKIP_PAGES_NONE;
    } else {
        ereport(ERROR, (errcode(ERRCODE_INVALID_PARAMETER_VALUE), errmsg("invalid skip option"),
                        errhint("Valid skip options are \"all-visible\", \"all-frozen\", and \"none\".")));
    }

    errno_t rc = memset_s(&ctx, sizeof(HeapCheckContext), 0, sizeof(HeapCheckContext));
    securec_check(rc, "\0", "\0");
    ctx.cached_xid = InvalidTransactionId;
    ctx.toasted_attributes = NIL;

    /*
     * Any xmin newer than the xmin of our snapshot can't become all-visible
     * while we're running.
     */
    ctx.safe_xmin = GetTransactionSnapshot()->xmin;

    /*
     * If we report corruption when not examining some individual attribute,
     * we need attnum to be reported as NULL.  Set that up before any
     * corruption reporting might happen.
     */
    ctx.attnum = -1;

    /* Construct the tuplestore and tuple descriptor */
    init_materialized_srf(fcinfo, &ctx);

    /* Open relation, check relkind and access method */
    ctx.rel = relation_open(relid, AccessShareLock);

    /*
     * Check that a relation's relkind and storage format are both supported.
     */
    relkind = ctx.rel->rd_rel->relkind;
    if (relkind != RELKIND_RELATION && relkind != RELKIND_MATVIEW && relkind != RELKIND_TOASTVALUE) {
        ereport(ERROR, (errcode(ERRCODE_WRONG_OBJECT_TYPE),
                        errmsg("cannot check relation \"%s\"", RelationGetRelationName(ctx.rel)),
                        errdetail("Only tables, materialized views and TOAST tables can be checked.")));
    }

    if (RelationIsUstoreFormat(ctx.rel) || RelationIsColStore(ctx.rel)) {
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED), errmsg("only heap AM is supported"),
                        errdetail("Relation \"%s\" does not use astore row storage.",
                                  RelationGetRelationName(ctx.rel))));
    }

    if (RelationIsPartitioned(ctx.rel) || RELATION_OWN_BUCKET(ctx.rel)) {
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                        errmsg("cannot check relation \"%s\"", RelationGetRelationName(ctx.rel)),
                        errdetail("Partitioned tables and hash bucket tables are not supported.")));
    }

    /*
     * Early exit for unlogged relations during recovery.  These will have no
     * relation fork, so there won't be anything to check.  We behave as if
     * the relation is empty.
     */
    if (ctx.rel->rd_rel->relpersistence == RELPERSISTENCE_UNLOGGED && RecoveryInProgress()) {
        ereport(DEBUG1, (errcode(ERRCODE_READ_ONLY_SQL_TRANSACTION),
                         errmsg("cannot verify unlogged relation \"%s\" during recovery, skipping",
                                RelationGetRelationName(ctx.rel))));
        relation_close(ctx.rel, AccessShareLock);
        PG_RETURN_NULL();
    }

    /* Early exit if the relation is empty */
    nblocks = RelationGetNumberOfBlocks(ctx.rel);
    if (!nblocks) {
        relation_close(ctx.rel, AccessShareLock);
        PG_RETURN_NULL();
    }

    ctx.bstrategy = GetAccessStrategy(BAS_BULKREAD);
    ctx.buffer = InvalidBuffer;
    ctx.page = NULL;

    /* Validate block numbers, or handle nulls. */
    if (PG_ARGISNULL(VERIFY_HEAPAM_ARG_STARTBLOCK)) {
        first_block = 0;
    } else {
        int64 fb = PG_GETARG_INT64(VERIFY_HEAPAM_ARG_STARTBLOCK);
        if (fb < 0 || fb >= nblocks) {
            ereport(ERROR, (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                            errmsg("starting block number must be between 0 and %u", nblocks - 1)));
        }
        first_block = (BlockNumber)fb;
    }
    if (PG_ARGISNULL(VERIFY_HEAPAM_ARG_ENDBLOCK)) {
        last_block = nblocks - 1;
    } else {
        int64 lb = PG_GETARG_INT64(VERIFY_HEAPAM_ARG_ENDBLOCK);
        if (lb < 0 || lb >= nblocks) {
            ereport(ERROR, (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                            errmsg("ending block number must be between 0 and %u", nblocks - 1)));
        }
        last_block = (BlockNumber)lb;
    }

    /* Optionally open the toast relation, if any. */
    if (ctx.rel->rd_rel->reltoastrelid && check_toast) {
        /* Main relation has associated toast relation */
        ctx.toast_rel = heap_open(ctx.rel->rd_rel->reltoastrelid, AccessShareLock);
        ctx.toast_index = index_open(ctx.toast_rel->rd_rel->reltoastidxid, AccessShareLock);
    } else {
        /*
         * Main relation has no associated toast relation, or we're
         * intentionally skipping it.
         */
        ctx.toast_rel = NULL;
        ctx.toast_index = NULL;
    }

    update_cached_xid_range(&ctx);
    update_cached_mxid_range(&ctx);
    ctx.relfrozenxid = RelationGetRelFrozenxid64(ctx.rel);
    ctx.relminmxid = get_relation_minmxid(ctx.rel);

    for (ctx.blkno = first_block; ctx.blkno <= last_block; ctx.blkno++) {
        OffsetNumber maxoff;
        OffsetNumber predecessor[MaxOffsetNumber] = {0};
        OffsetNumber successor[MaxOffsetNumber];
        bool lp_valid[MaxOffsetNumber];
        bool xmin_commit_status_ok[MaxOffsetNumber];
        XidCommitStatus xmin_commit_status[MaxOffsetNumber];

        CHECK_FOR_INTERRUPTS();

        /*
         * Optionally skip over all-visible blocks.  openGauss' visibility map
         * has no all-frozen bit, so no page is known to be all-frozen.
         */
        if (skip_option == SKIP_PAGES_ALL_VISIBLE && visibilitymap_test(ctx.rel, ctx.blkno, &vmbuffer)) {
            continue;
        }

        /* Read and lock the next page. */
        ctx.buffer = ReadBufferExtended(ctx.rel, MAIN_FORKNUM, ctx.blkno, RBM_NORMAL, ctx.bstrategy);
        LockBuffer(ctx.buffer, BUFFER_LOCK_SHARE);
        ctx.page = BufferGetPage(ctx.buffer);
        if (PageIs8BXidHeapVersion(ctx.page)) {
            ctx.xid_base = ((HeapPageHeader)ctx.page)->pd_xid_base;
            ctx.multi_base = ((HeapPageHeader)ctx.page)->pd_multi_base;
        } else {
            ctx.xid_base = InvalidTransactionId;
            ctx.multi_base = InvalidTransactionId;
        }

        /* Perform tuple checks */
        maxoff = PageGetMaxOffsetNumber(ctx.page);
        for (ctx.offnum = FirstOffsetNumber; ctx.offnum <= maxoff; ctx.offnum = OffsetNumberNext(ctx.offnum)) {
            BlockNumber nextblkno;
            OffsetNumber nextoffnum;

            successor[ctx.offnum] = InvalidOffsetNumber;
            lp_valid[ctx.offnum] = false;
            xmin_commit_status_ok[ctx.offnum] = false;
            /* Skip over unused/dead line pointers */
            ctx.itemid = PageGetItemId(ctx.page, ctx.offnum);
            if (!ItemIdIsUsed(ctx.itemid) || ItemIdIsDead(ctx.itemid)) {
                continue;
            }

            /*
             * If this line pointer has been redirected, check that it
             * redirects to a valid offset within the line pointer array
             */
            if (ItemIdIsRedirected(ctx.itemid)) {
                OffsetNumber rdoffnum = ItemIdGetRedirect(ctx.itemid);
                ItemId rditem;

                if (rdoffnum < FirstOffsetNumber) {
                    report_corruption(&ctx, psprintf("line pointer redirection to item at offset %u precedes minimum "
                                                     "offset %u",
                                                     (unsigned)rdoffnum, (unsigned)FirstOffsetNumber));
                    continue;
                }
                if (rdoffnum > maxoff) {
                    report_corruption(&ctx, psprintf("line pointer redirection to item at offset %u exceeds maximum "
                                                     "offset %u",
                                                     (unsigned)rdoffnum, (unsigned)maxoff));
                    continue;
                }

                /*
                 * Since we've checked that this redirect points to a line
                 * pointer between FirstOffsetNumber and maxoff, it should now
                 * be safe to fetch the referenced line pointer. We expect it
                 * to be LP_NORMAL; if not, that's corruption.
                 */
                rditem = PageGetItemId(ctx.page, rdoffnum);
                if (!ItemIdIsUsed(rditem)) {
                    report_corruption(&ctx, psprintf("redirected line pointer points to an unused item at offset %u",
                                                     (unsigned)rdoffnum));
                    continue;
                } else if (ItemIdIsDead(rditem)) {
                    report_corruption(&ctx, psprintf("redirected line pointer points to a dead item at offset %u",
                                                     (unsigned)rdoffnum));
                    continue;
                } else if (ItemIdIsRedirected(rditem)) {
                    report_corruption(&ctx, psprintf("redirected line pointer points to another redirected line "
                                                     "pointer at offset %u",
                                                     (unsigned)rdoffnum));
                    continue;
                }

                /*
                 * Record the fact that this line pointer has passed basic
                 * sanity checking, and also the offset number to which it
                 * points.
                 */
                lp_valid[ctx.offnum] = true;
                successor[ctx.offnum] = rdoffnum;
                continue;
            }

            /* Sanity-check the line pointer's offset and length values */
            ctx.lp_len = ItemIdGetLength(ctx.itemid);
            ctx.lp_off = ItemIdGetOffset(ctx.itemid);
            if (ctx.lp_off != MAXALIGN(ctx.lp_off)) {
                report_corruption(&ctx,
                                  psprintf("line pointer to page offset %u is not maximally aligned", ctx.lp_off));
                continue;
            }
            if (ctx.lp_len < MAXALIGN(SizeofHeapTupleHeader)) {
                report_corruption(&ctx, psprintf("line pointer length %u is less than the minimum tuple header size %u",
                                                 ctx.lp_len, (unsigned)MAXALIGN(SizeofHeapTupleHeader)));
                continue;
            }
            if (ctx.lp_off + ctx.lp_len > BLCKSZ) {
                report_corruption(&ctx, psprintf("line pointer to page offset %u with length %u ends beyond maximum "
                                                 "page offset %u",
                                                 ctx.lp_off, ctx.lp_len, (unsigned)BLCKSZ));
                continue;
            }

            /* It should be safe to examine the tuple's header, at least */
            lp_valid[ctx.offnum] = true;
            ctx.tuphdr = (HeapTupleHeader)PageGetItem(ctx.page, ctx.itemid);
            ctx.natts = HeapTupleHeaderGetNatts(ctx.tuphdr, RelationGetDescr(ctx.rel));

            /* Ok, ready to check this next tuple */
            check_tuple(&ctx, &xmin_commit_status_ok[ctx.offnum], &xmin_commit_status[ctx.offnum]);

            /*
             * If the CTID field of this tuple seems to point to another tuple
             * on the same page, record that tuple as the successor of this
             * one.
             */
            nextblkno = ItemPointerGetBlockNumber(&(ctx.tuphdr)->t_ctid);
            nextoffnum = ItemPointerGetOffsetNumber(&(ctx.tuphdr)->t_ctid);
            if (nextblkno == ctx.blkno && nextoffnum != ctx.offnum && nextoffnum >= FirstOffsetNumber &&
                nextoffnum <= maxoff) {
                successor[ctx.offnum] = nextoffnum;
            }
        }

        /*
         * Update chain validation. Check each line pointer that's got a valid
         * successor against that successor.
         */
        ctx.attnum = -1;
        for (ctx.offnum = FirstOffsetNumber; ctx.offnum <= maxoff; ctx.offnum = OffsetNumberNext(ctx.offnum)) {
            ItemId curr_lp;
            ItemId next_lp;
            HeapTupleHeader curr_htup;
            HeapTupleHeader next_htup;
            TransactionId curr_xmin;
            TransactionId curr_xmax;
            TransactionId next_xmin;
            OffsetNumber nextoffnum = successor[ctx.offnum];

            /*
             * The current line pointer may not have a successor, either
             * because it's not valid or because it didn't point to anything.
             * In either case, we have to give up.
             *
             * If the current line pointer does point to something, it's
             * possible that the target line pointer isn't valid. We have to
             * give up in that case, too.
             */
            if (nextoffnum == InvalidOffsetNumber || !lp_valid[nextoffnum]) {
                continue;
            }

            /* We have two valid line pointers that we can examine. */
            curr_lp = PageGetItemId(ctx.page, ctx.offnum);
            next_lp = PageGetItemId(ctx.page, nextoffnum);

            /* Handle the cases where the current line pointer is a redirect. */
            if (ItemIdIsRedirected(curr_lp)) {
                /*
                 * We should not have set successor[ctx.offnum] to a value
                 * other than InvalidOffsetNumber unless that line pointer is
                 * LP_NORMAL.
                 */
                Assert(ItemIdIsNormal(next_lp));

                /* Can only redirect to a HOT tuple. */
                next_htup = (HeapTupleHeader)PageGetItem(ctx.page, next_lp);
                if (!HeapTupleHeaderIsHeapOnly(next_htup)) {
                    report_corruption(&ctx, psprintf("redirected line pointer points to a non-heap-only tuple at "
                                                     "offset %u",
                                                     (unsigned)nextoffnum));
                }

                /* HOT chains should not intersect. */
                if (predecessor[nextoffnum] != InvalidOffsetNumber) {
                    report_corruption(&ctx, psprintf("redirect line pointer points to offset %u, but offset %u also "
                                                     "points there",
                                                     (unsigned)nextoffnum, (unsigned)predecessor[nextoffnum]));
                    continue;
                }

                /*
                 * This redirect and the tuple to which it points seem to be
                 * part of an update chain.
                 */
                predecessor[nextoffnum] = ctx.offnum;
                continue;
            }

            /*
             * If the next line pointer is a redirect, or if it's a tuple but
             * the XMAX of this tuple doesn't match the XMIN of the next
             * tuple, then the two aren't part of the same update chain and
             * there is nothing more to do.
             *
             * A multixact xmax (e.g. a row locked FOR KEY SHARE and updated
             * concurrently) has to be resolved to its updater.  Only do that
             * for a multixact in the valid range, since check_tuple() already
             * reported out-of-range ones and looking them up is not safe.  A
             * lock-only multixact has no updater.
             */
            if (ItemIdIsRedirected(next_lp)) {
                continue;
            }
            curr_htup = (HeapTupleHeader)PageGetItem(ctx.page, curr_lp);
            if (!(curr_htup->t_infomask & HEAP_XMAX_IS_MULTI)) {
                curr_xmax = ctx_tuple_raw_xmax(&ctx, curr_htup);
            } else if ((curr_htup->t_infomask & HEAP_XMAX_INVALID) || (curr_htup->t_infomask2 & HEAP_XMAX_LOCK_ONLY)) {
                curr_xmax = InvalidTransactionId;
            } else if (check_mxid_valid_in_rel(ctx_tuple_raw_xmax(&ctx, curr_htup), &ctx) == XID_BOUNDS_OK) {
                curr_xmax = ctx_tuple_update_xid(&ctx, curr_htup, ItemIdGetLength(curr_lp));
            } else {
                continue;
            }
            next_htup = (HeapTupleHeader)PageGetItem(ctx.page, next_lp);
            next_xmin = ctx_tuple_xmin(&ctx, next_htup);
            if (!TransactionIdIsValid(curr_xmax) || !TransactionIdEquals(curr_xmax, next_xmin)) {
                continue;
            }

            /* HOT chains should not intersect. */
            if (predecessor[nextoffnum] != InvalidOffsetNumber) {
                report_corruption(&ctx, psprintf("tuple points to new version at offset %u, but offset %u also points "
                                                 "there",
                                                 (unsigned)nextoffnum, (unsigned)predecessor[nextoffnum]));
                continue;
            }

            /*
             * This tuple and the tuple to which it points seem to be part of
             * an update chain.
             */
            predecessor[nextoffnum] = ctx.offnum;

            /*
             * If the current tuple is marked as HOT-updated, then the next
             * tuple should be marked as a heap-only tuple. Conversely, if the
             * current tuple isn't marked as HOT-updated, then the next tuple
             * shouldn't be marked as a heap-only tuple.
             *
             * NB: Can't use HeapTupleHeaderIsHotUpdated() as it checks if
             * hint bits indicate xmin/xmax aborted.
             */
            if (!(curr_htup->t_infomask2 & HEAP_HOT_UPDATED) && HeapTupleHeaderIsHeapOnly(next_htup)) {
                report_corruption(&ctx, psprintf("non-heap-only update produced a heap-only tuple at offset %u",
                                                 (unsigned)nextoffnum));
            }
            if ((curr_htup->t_infomask2 & HEAP_HOT_UPDATED) && !HeapTupleHeaderIsHeapOnly(next_htup)) {
                report_corruption(&ctx, psprintf("heap-only update produced a non-heap only tuple at offset %u",
                                                 (unsigned)nextoffnum));
            }

            /*
             * If the current tuple's xmin is still in progress but the
             * successor tuple's xmin is committed, that's corruption.
             *
             * NB: We recheck the commit status of the current tuple's xmin
             * here, because it might have committed after we checked it and
             * before we checked the commit status of the successor tuple's
             * xmin. This should be safe because the xmin itself can't have
             * changed, only its commit status.
             */
            curr_xmin = ctx_tuple_xmin(&ctx, curr_htup);
            if (xmin_commit_status_ok[ctx.offnum] && xmin_commit_status[ctx.offnum] == CHK_XID_IN_PROGRESS &&
                xmin_commit_status_ok[nextoffnum] && xmin_commit_status[nextoffnum] == CHK_XID_COMMITTED &&
                TransactionIdIsInProgress(curr_xmin)) {
                report_corruption(&ctx, psprintf("tuple with in-progress xmin " XID_FMT
                                                 " was updated to produce a tuple at offset %u with committed "
                                                 "xmin " XID_FMT,
                                                 curr_xmin, (unsigned)ctx.offnum, next_xmin));
            }

            /*
             * If the current tuple's xmin is aborted but the successor
             * tuple's xmin is in-progress or committed, that's corruption.
             */
            if (xmin_commit_status_ok[ctx.offnum] && xmin_commit_status[ctx.offnum] == CHK_XID_ABORTED &&
                xmin_commit_status_ok[nextoffnum]) {
                if (xmin_commit_status[nextoffnum] == CHK_XID_IN_PROGRESS) {
                    report_corruption(&ctx, psprintf("tuple with aborted xmin " XID_FMT
                                                     " was updated to produce a tuple at offset %u with in-progress "
                                                     "xmin " XID_FMT,
                                                     curr_xmin, (unsigned)ctx.offnum, next_xmin));
                } else if (xmin_commit_status[nextoffnum] == CHK_XID_COMMITTED) {
                    report_corruption(&ctx, psprintf("tuple with aborted xmin " XID_FMT
                                                     " was updated to produce a tuple at offset %u with committed xmin "
                                                     "" XID_FMT,
                                                     curr_xmin, (unsigned)ctx.offnum, next_xmin));
                }
            }
        }

        /*
         * An update chain can start either with a non-heap-only tuple or with
         * a redirect line pointer, but not with a heap-only tuple.
         *
         * (This check is in a separate loop because we need the predecessor
         * array to be fully populated before we can perform it.)
         */
        for (ctx.offnum = FirstOffsetNumber; ctx.offnum <= maxoff; ctx.offnum = OffsetNumberNext(ctx.offnum)) {
            if (xmin_commit_status_ok[ctx.offnum] &&
                (xmin_commit_status[ctx.offnum] == CHK_XID_COMMITTED ||
                 xmin_commit_status[ctx.offnum] == CHK_XID_IN_PROGRESS) &&
                predecessor[ctx.offnum] == InvalidOffsetNumber) {
                ItemId curr_lp;

                curr_lp = PageGetItemId(ctx.page, ctx.offnum);
                if (!ItemIdIsRedirected(curr_lp)) {
                    HeapTupleHeader curr_htup;

                    curr_htup = (HeapTupleHeader)PageGetItem(ctx.page, curr_lp);
                    if (HeapTupleHeaderIsHeapOnly(curr_htup)) {
                        report_corruption(&ctx, psprintf("tuple is root of chain but is marked as heap-only tuple"));
                    }
                }
            }
        }

        /* clean up */
        UnlockReleaseBuffer(ctx.buffer);

        /*
         * Check any toast pointers from the page whose lock we just released
         */
        if (ctx.toasted_attributes != NIL) {
            ListCell *cell = NULL;

            foreach (cell, ctx.toasted_attributes)
                check_toasted_attribute(&ctx, (ToastedAttribute *)lfirst(cell));
            list_free_deep(ctx.toasted_attributes);
            ctx.toasted_attributes = NIL;
        }

        if (on_error_stop && ctx.is_corrupt) {
            break;
        }
    }

    if (vmbuffer != InvalidBuffer) {
        ReleaseBuffer(vmbuffer);
    }

    /* Close the associated toast table and index, if any. */
    if (ctx.toast_index) {
        index_close(ctx.toast_index, AccessShareLock);
    }
    if (ctx.toast_rel) {
        heap_close(ctx.toast_rel, AccessShareLock);
    }

    /* Close the main relation */
    relation_close(ctx.rel, AccessShareLock);

    PG_RETURN_NULL();
}

/*
 * Shared internal implementation for report_corruption and
 * report_toast_corruption.
 */
static void report_corruption_internal(Tuplestorestate *tupstore, TupleDesc tupdesc, BlockNumber blkno,
                                       OffsetNumber offnum, AttrNumber attnum, char *msg)
{
    Datum values[HEAPCHECK_RELATION_COLS] = {0};
    bool nulls[HEAPCHECK_RELATION_COLS] = {0};
    HeapTuple tuple;

    values[HEAPCHECK_COL_BLKNO] = Int64GetDatum(blkno);
    values[HEAPCHECK_COL_OFFNUM] = Int32GetDatum(offnum);
    values[HEAPCHECK_COL_ATTNUM] = Int32GetDatum(attnum);
    nulls[HEAPCHECK_COL_ATTNUM] = (attnum < 0);
    values[HEAPCHECK_COL_MSG] = CStringGetTextDatum(msg);

    /*
     * In principle, there is nothing to prevent a scan over a large, highly
     * corrupted table from using work_mem worth of memory building up the
     * tuplestore.  That's ok, but if we also leak the msg argument memory
     * until the end of the query, we could exceed work_mem by more than a
     * trivial amount.  Therefore, free the msg argument each time we are
     * called rather than waiting for our current memory context to be freed.
     */
    pfree(msg);

    tuple = heap_form_tuple(tupdesc, values, nulls);
    tuplestore_puttuple(tupstore, tuple);
}

/*
 * Record a single corruption found in the main table.  The values in ctx should
 * indicate the location of the corruption, and the msg argument should contain
 * a human-readable description of the corruption.
 *
 * The msg argument is pfree'd by this function.
 */
static void report_corruption(HeapCheckContext *ctx, char *msg)
{
    report_corruption_internal(ctx->tupstore, ctx->tupdesc, ctx->blkno, ctx->offnum, ctx->attnum, msg);
    ctx->is_corrupt = true;
}

/*
 * Record corruption found in the toast table.  The values in ta should
 * indicate the location in the main table where the toast pointer was
 * encountered, and the msg argument should contain a human-readable
 * description of the toast table corruption.
 *
 * As above, the msg argument is pfree'd by this function.
 */
static void report_toast_corruption(HeapCheckContext *ctx, ToastedAttribute *ta, char *msg)
{
    report_corruption_internal(ctx->tupstore, ctx->tupdesc, ta->blkno, ta->offnum, ta->attnum, msg);
    ctx->is_corrupt = true;
}

/*
 * Check for tuple header corruption.
 *
 * Some kinds of corruption make it unsafe to check the tuple attributes, for
 * example when the line pointer refers to a range of bytes outside the page.
 * In such cases, we return false (not checkable) after recording appropriate
 * corruption messages.
 *
 * Some other kinds of tuple header corruption confuse the question of where
 * the tuple attributes begin, or how long the nulls bitmap is, etc., making it
 * unreasonable to attempt to check attributes, even if all candidate answers
 * to those questions would not result in reading past the end of the line
 * pointer or page.  In such cases, like above, we record corruption messages
 * about the header and then return false.
 *
 * Other kinds of tuple header corruption do not bear on the question of
 * whether the tuple attributes can be checked, so we record corruption
 * messages for them but we do not return false merely because we detected
 * them.
 *
 * Returns whether the tuple is sufficiently sensible to undergo visibility and
 * attribute checks.
 */
static bool check_tuple_header(HeapCheckContext *ctx)
{
    HeapTupleHeader tuphdr = ctx->tuphdr;
    uint16 infomask = tuphdr->t_infomask;
    int raw_natts = tuphdr->t_infomask2 & HEAP_NATTS_MASK;
    bool result = true;
    unsigned expected_hoff;
    unsigned header_len;

    if (ctx->tuphdr->t_hoff > ctx->lp_len) {
        report_corruption(ctx, psprintf("data begins at offset %u beyond the tuple length %u", ctx->tuphdr->t_hoff,
                                        ctx->lp_len));
        result = false;
    }

    if ((ctx->tuphdr->t_infomask & HEAP_XMAX_COMMITTED) && (ctx->tuphdr->t_infomask & HEAP_XMAX_IS_MULTI)) {
        report_corruption(ctx, pstrdup("multixact should not be marked committed"));

        /*
         * This condition is clearly wrong, but it's not enough to justify
         * skipping further checks, because we don't rely on this to determine
         * whether the tuple is visible or to interpret other relevant header
         * fields.
         */
    }

    /*
     * Test the raw xmax rather than the update xid, so that a corrupt
     * multixact is never resolved here.
     */
    if (tuphdr->t_choice.t_heap.t_xmax == InvalidTransactionId && HeapTupleHeaderIsHotUpdated(tuphdr)) {
        report_corruption(ctx, psprintf("tuple has been HOT updated, but xmax is 0"));

        /*
         * As above, even though this shouldn't happen, it's not sufficient
         * justification for skipping further checks, we should still be able
         * to perform sensibly.
         */
    }

    if (HeapTupleHeaderIsHeapOnly(tuphdr) && ((tuphdr->t_infomask & HEAP_UPDATED) == 0)) {
        report_corruption(ctx, psprintf("tuple is heap only, but not the result of an update"));

        /* Here again, we can still perform further checks. */
    }

    if ((infomask & HEAP_HASOID) && (infomask & HEAP_HAS_8BYTE_UID)) {
        report_corruption(ctx, psprintf("tuple has both an object ID and a UID"));
        result = false;
    }

    header_len = SizeofHeapTupleHeader;
    if (infomask & HEAP_HASNULL) {
        header_len += BITMAPLEN(raw_natts);
    }
    if (infomask & HEAP_HASOID) {
        header_len += sizeof(Oid);
    }
    if (infomask & HEAP_HAS_8BYTE_UID) {
        header_len += sizeof(uint64);
    }
    expected_hoff = MAXALIGN(header_len);
    if (ctx->tuphdr->t_hoff != expected_hoff) {
        if ((infomask & HEAP_HASNULL) && raw_natts == 1) {
            report_corruption(ctx, psprintf("tuple data should begin at byte %u, but actually begins at byte %u (1 "
                                            "attribute, has nulls)",
                                            expected_hoff, ctx->tuphdr->t_hoff));
        } else if ((infomask & HEAP_HASNULL)) {
            report_corruption(ctx, psprintf("tuple data should begin at byte %u, but actually begins at byte %u (%u "
                                            "attributes, has nulls)",
                                            expected_hoff, ctx->tuphdr->t_hoff, raw_natts));
        } else if (raw_natts == 1) {
            report_corruption(ctx, psprintf("tuple data should begin at byte %u, but actually begins at byte %u (1 "
                                            "attribute, no nulls)",
                                            expected_hoff, ctx->tuphdr->t_hoff));
        } else {
            report_corruption(ctx, psprintf("tuple data should begin at byte %u, but actually begins at byte %u (%u "
                                            "attributes, no nulls)",
                                            expected_hoff, ctx->tuphdr->t_hoff, raw_natts));
        }
        result = false;
    }

    return result;
}

/*
 * Checks tuple visibility so we know which further checks are safe to
 * perform.
 *
 * If a tuple could have been inserted by a transaction that also added a
 * column to the table, but which ultimately did not commit, or which has not
 * yet committed, then the table's current TupleDesc might differ from the one
 * used to construct this tuple, so we must not check it.
 *
 * As a special case, if our own transaction inserted the tuple, even if we
 * added a column to the table, our TupleDesc should match.  We could check the
 * tuple, but choose not to do so.
 *
 * If a tuple has been updated or deleted, we can still read the old tuple for
 * corruption checking purposes, as long as we are careful about concurrent
 * vacuums.  The main table tuple itself cannot be vacuumed away because we
 * hold a buffer lock on the page, but if the deleting transaction is older
 * than our transaction snapshot's xmin, then vacuum could remove the toast at
 * any time, so we must not try to follow TOAST pointers.
 *
 * If xmin or xmax values are older than can be checked against clog, or appear
 * to be in the future, then we cannot make a determination about the
 * visibility of the tuple, so we skip further checks.
 *
 * Returns true if the tuple itself should be checked, false otherwise.  Sets
 * ctx->tuple_could_be_pruned if the tuple -- and thus also any associated
 * TOAST tuples -- are eligible for pruning.
 *
 * Sets *xmin_commit_status_ok to true if the commit status of xmin is known
 * and false otherwise. If it's set to true, then also set *xmin_commit_status
 * to the actual commit status.
 */
static bool check_tuple_visibility(HeapCheckContext *ctx, bool *xmin_commit_status_ok,
                                   XidCommitStatus *xmin_commit_status)
{
    TransactionId xmin;
    TransactionId xmax;
    XidCommitStatus xmin_status = CHK_XID_ABORTED;
    XidCommitStatus xmax_status = CHK_XID_ABORTED;
    HeapTupleHeader tuphdr = ctx->tuphdr;

    ctx->tuple_could_be_pruned = true; /* have not yet proven otherwise */
    *xmin_commit_status_ok = false;    /* have not yet proven otherwise */

    /* If xmin is normal, it should be within valid range */
    xmin = ctx_tuple_xmin(ctx, tuphdr);
    switch (get_xid_status(xmin, ctx, &xmin_status)) {
        case XID_INVALID:
            /* Could be the result of a speculative insertion that aborted. */
            return false;
        case XID_BOUNDS_OK:
            *xmin_commit_status_ok = true;
            *xmin_commit_status = xmin_status;
            break;
        case XID_IN_FUTURE:
            report_corruption(ctx, psprintf("xmin " XID_FMT " equals or exceeds next valid transaction ID " XID_FMT,
                                            xmin, ctx->next_xid));
            return false;
        case XID_PRECEDES_CLUSTERMIN:
            report_corruption(ctx, psprintf("xmin " XID_FMT " precedes oldest valid transaction ID " XID_FMT, xmin,
                                            ctx->oldest_xid));
            return false;
        case XID_PRECEDES_RELMIN:
            report_corruption(ctx, psprintf("xmin " XID_FMT " precedes relation freeze threshold " XID_FMT, xmin,
                                            ctx->relfrozenxid));
            return false;
        default:
            break;
    }

    /*
     * Has inserting transaction committed?
     */
    if (!HeapTupleHeaderXminCommitted(tuphdr)) {
        if (HeapTupleHeaderXminInvalid(tuphdr)) {
            return false; /* inserter aborted, don't check */
        } else if (xmin_status != CHK_XID_COMMITTED) {
            /*
             * Inserting transaction is not in progress, and not committed, so
             * it might have changed the TupleDesc in ways we don't know
             * about. Thus, don't try to check the tuple structure.
             *
             * If xmin_status happens to be CHK_XID_IS_CURRENT_XID, then in theory
             * any such DDL changes ought to be visible to us, so perhaps we
             * could check anyway in that case. But, for now, let's be
             * conservative and treat this like any other uncommitted insert.
             */
            return false;
        }
    }

    /*
     * Okay, the inserter committed, so it was good at some point.  Now what
     * about the deleting transaction?
     */

    if (tuphdr->t_infomask & HEAP_XMAX_IS_MULTI) {
        /*
         * xmax is a multixact, so sanity-check the MXID. Note that we do this
         * prior to checking for HEAP_XMAX_INVALID or
         * HEAP_XMAX_IS_LOCKED_ONLY. This might therefore complain about
         * things that wouldn't actually be a problem during a normal scan,
         * but eventually we're going to have to freeze, and that process will
         * ignore hint bits.
         *
         * Even if the MXID is out of range, we still know that the original
         * insert committed, so we can check the tuple itself. However, we
         * can't rule out the possibility that this tuple is dead, so don't
         * clear ctx->tuple_could_be_pruned.
         */
        xmax = ctx_tuple_raw_xmax(ctx, tuphdr);
        switch (check_mxid_valid_in_rel(xmax, ctx)) {
            case XID_INVALID:
                report_corruption(ctx, pstrdup("multitransaction ID is invalid"));
                return true;
            case XID_PRECEDES_RELMIN:
                report_corruption(ctx, psprintf("multitransaction ID " XID_FMT
                                                " precedes relation minimum multitransaction ID threshold " XID_FMT,
                                                xmax, ctx->relminmxid));
                return true;
            case XID_PRECEDES_CLUSTERMIN:
                /* not reported for multixacts, see check_mxid_in_range() */
                return true;
            case XID_IN_FUTURE:
                report_corruption(ctx, psprintf("multitransaction ID " XID_FMT
                                                " equals or exceeds next valid multitransaction ID " XID_FMT,
                                                xmax, ctx->next_mxact));
                return true;
            case XID_BOUNDS_OK:
                break;
            default:
                break;
        }
    }

    if (tuphdr->t_infomask & HEAP_XMAX_INVALID) {
        /*
         * This tuple is live.  A concurrently running transaction could
         * delete it before we get around to checking the toast, but any such
         * running transaction is surely not less than our safe_xmin, so the
         * toast cannot be vacuumed out from under us.
         */
        ctx->tuple_could_be_pruned = false;
        return true;
    }

    if (HEAP_XMAX_IS_LOCKED_ONLY(tuphdr->t_infomask, tuphdr->t_infomask2)) {
        /*
         * "Deleting" xact really only locked it, so the tuple is live in any
         * case.  As above, a concurrently running transaction could delete
         * it, but it cannot be vacuumed out from under us.
         */
        ctx->tuple_could_be_pruned = false;
        return true;
    }

    if (tuphdr->t_infomask & HEAP_XMAX_IS_MULTI) {
        /*
         * We already checked above that this multixact is within limits for
         * this table.  Now check the update xid from this multixact.
         */
        xmax = ctx_tuple_update_xid(ctx, tuphdr, ctx->lp_len);
        switch (get_xid_status(xmax, ctx, &xmax_status)) {
            case XID_INVALID:
                /* not LOCKED_ONLY, so it has to have an xmax */
                report_corruption(ctx, pstrdup("update xid is invalid"));
                return true;
            case XID_IN_FUTURE:
                report_corruption(ctx, psprintf("update xid " XID_FMT
                                                " equals or exceeds next valid transaction ID " XID_FMT,
                                                xmax, ctx->next_xid));
                return true;
            case XID_PRECEDES_RELMIN:
                report_corruption(ctx, psprintf("update xid " XID_FMT " precedes relation freeze threshold " XID_FMT,
                                                xmax, ctx->relfrozenxid));
                return true;
            case XID_PRECEDES_CLUSTERMIN:
                report_corruption(ctx, psprintf("update xid " XID_FMT " precedes oldest valid transaction ID " XID_FMT,
                                                xmax, ctx->oldest_xid));
                return true;
            case XID_BOUNDS_OK:
                break;
            default:
                break;
        }

        switch (xmax_status) {
            case CHK_XID_IS_CURRENT_XID:
            case CHK_XID_IN_PROGRESS:

                /*
                 * The delete is in progress, so it cannot be visible to our
                 * snapshot.
                 */
                ctx->tuple_could_be_pruned = false;
                break;
            case CHK_XID_COMMITTED:

                /*
                 * The delete committed.  Whether the toast can be vacuumed
                 * away depends on how old the deleting transaction is.
                 */
                ctx->tuple_could_be_pruned = TransactionIdPrecedes(xmax, ctx->safe_xmin);
                break;
            case CHK_XID_ABORTED:

                /*
                 * The delete aborted or crashed.  The tuple is still live.
                 */
                ctx->tuple_could_be_pruned = false;
                break;
            default:
                break;
        }

        /* Tuple itself is checkable even if it's dead. */
        return true;
    }

    /* xmax is an XID, not a MXID. Sanity check it. */
    xmax = ctx_tuple_raw_xmax(ctx, tuphdr);
    switch (get_xid_status(xmax, ctx, &xmax_status)) {
        case XID_INVALID:
            ctx->tuple_could_be_pruned = false;
            return true;
        case XID_IN_FUTURE:
            report_corruption(ctx, psprintf("xmax " XID_FMT " equals or exceeds next valid transaction ID " XID_FMT,
                                            xmax, ctx->next_xid));
            return false; /* corrupt */
        case XID_PRECEDES_RELMIN:
            report_corruption(ctx, psprintf("xmax " XID_FMT " precedes relation freeze threshold " XID_FMT, xmax,
                                            ctx->relfrozenxid));
            return false; /* corrupt */
        case XID_PRECEDES_CLUSTERMIN:
            report_corruption(ctx, psprintf("xmax " XID_FMT " precedes oldest valid transaction ID " XID_FMT, xmax,
                                            ctx->oldest_xid));
            return false; /* corrupt */
        case XID_BOUNDS_OK:
            break;
        default:
            break;
    }

    /*
     * Whether the toast can be vacuumed away depends on how old the deleting
     * transaction is.
     */
    switch (xmax_status) {
        case CHK_XID_IS_CURRENT_XID:
        case CHK_XID_IN_PROGRESS:

            /*
             * The delete is in progress, so it cannot be visible to our
             * snapshot.
             */
            ctx->tuple_could_be_pruned = false;
            break;

        case CHK_XID_COMMITTED:

            /*
             * The delete committed.  Whether the toast can be vacuumed away
             * depends on how old the deleting transaction is.
             */
            ctx->tuple_could_be_pruned = TransactionIdPrecedes(xmax, ctx->safe_xmin);
            break;

        case CHK_XID_ABORTED:

            /*
             * The delete aborted or crashed.  The tuple is still live.
             */
            ctx->tuple_could_be_pruned = false;
            break;
        default:
            break;
    }

    /* Tuple itself is checkable even if it's dead. */
    return true;
}

/*
 * Check the current toast tuple against the state tracked in ctx, recording
 * any corruption found in ctx->tupstore.
 *
 * This is not equivalent to running verify_heapam on the toast table itself,
 * and is not hardened against corruption of the toast table.  Rather, when
 * validating a toasted attribute in the main table, the sequence of toast
 * tuples that store the toasted value are retrieved and checked in order, with
 * each toast tuple being checked against where we are in the sequence, as well
 * as each toast tuple having its varlena structure sanity checked.
 *
 * On entry, *expected_chunk_seq should be the chunk_seq value that we expect
 * to find in toasttup. On exit, it will be updated to the value the next call
 * to this function should expect to see.
 */
static void check_toast_tuple(HeapTuple toasttup, HeapCheckContext *ctx, ToastedAttribute *ta,
                              int32 *expected_chunk_seq, uint32 extsize)
{
    int32 chunk_seq;
    int32 last_chunk_seq = (extsize - 1) / TOAST_MAX_CHUNK_SIZE;
    Pointer chunk;
    bool isnull = false;
    int32 chunksize;
    int32 expected_size;

    /* Sanity-check the sequence number. */
    chunk_seq = DatumGetInt32(fastgetattr(toasttup, TOAST_CHUNK_SEQ_ATTNUM, ctx->toast_rel->rd_att, &isnull));
    if (isnull) {
        report_toast_corruption(ctx, ta, psprintf("toast value %u has toast chunk with null sequence number",
                                                  ta->toast_pointer.va_valueid));
        return;
    }
    if (chunk_seq != *expected_chunk_seq) {
        /* Either the TOAST index is corrupt, or we don't have all chunks. */
        report_toast_corruption(ctx, ta, psprintf("toast value %u index scan returned chunk %d when expecting chunk %d",
                                                  ta->toast_pointer.va_valueid, chunk_seq, *expected_chunk_seq));
    }
    *expected_chunk_seq = chunk_seq + 1;

    /* Sanity-check the chunk data. */
    chunk = DatumGetPointer(fastgetattr(toasttup, TOAST_CHUNK_DATA_ATTNUM, ctx->toast_rel->rd_att, &isnull));
    if (isnull) {
        report_toast_corruption(ctx, ta, psprintf("toast value %u chunk %d has null data",
                                                  ta->toast_pointer.va_valueid, chunk_seq));
        return;
    }
    if (!VARATT_IS_EXTENDED(chunk)) {
        chunksize = VARSIZE(chunk) - VARHDRSZ;
    } else if (VARATT_IS_SHORT(chunk)) {
        /*
         * could happen due to heap_form_tuple doing its thing
         */
        chunksize = VARSIZE_SHORT(chunk) - VARHDRSZ_SHORT;
    } else {
        /* should never happen */
        uint32 header = ((varattrib_4b *)chunk)->va_4byte.va_header;

        report_toast_corruption(ctx, ta, psprintf("toast value %u chunk %d has invalid varlena header %0x",
                                                  ta->toast_pointer.va_valueid, chunk_seq, header));
        return;
    }

    /*
     * Some checks on the data we've found
     */
    if (chunk_seq > last_chunk_seq) {
        report_toast_corruption(ctx, ta, psprintf("toast value %u chunk %d follows last expected chunk %d",
                                                  ta->toast_pointer.va_valueid, chunk_seq, last_chunk_seq));
        return;
    }

    expected_size = chunk_seq < last_chunk_seq ? (int32)TOAST_MAX_CHUNK_SIZE
                                               : (int32)(extsize - (last_chunk_seq * TOAST_MAX_CHUNK_SIZE));

    if (chunksize != expected_size) {
        report_toast_corruption(ctx, ta, psprintf("toast value %u chunk %d has size %u, but expected size %u",
                                                  ta->toast_pointer.va_valueid, chunk_seq, chunksize, expected_size));
    }
}

/*
 * Check the current attribute as tracked in ctx, recording any corruption
 * found in ctx->tupstore.
 *
 * This function follows the logic performed by heap_deform_tuple(), and in the
 * case of a toasted value, optionally stores the toast pointer so later it can
 * be checked following the logic of heap_tuple_fetch_attr(), checking for any
 * conditions that would result in either of those functions Asserting or
 * crashing the backend.  The checks performed by Asserts present in those two
 * functions are also performed here and in check_toasted_attribute.  In cases
 * where those two functions are a bit cavalier in their assumptions about data
 * being correct, we perform additional checks not present in either of those
 * two functions.
 *
 * Returns true if the tuple attribute is sane enough for processing to
 * continue on to the next attribute, false otherwise.
 */
static bool check_tuple_attribute(HeapCheckContext *ctx)
{
    Datum attdatum;
    struct varlena *attr;
    char *tp; /* pointer to the tuple data */
    uint16 infomask;
    Form_pg_attribute thisatt;
    struct varatt_external toast_pointer;
    uint8 va_tag;

    infomask = ctx->tuphdr->t_infomask;
    thisatt = TupleDescAttr(RelationGetDescr(ctx->rel), ctx->attnum);

    tp = (char *)ctx->tuphdr + ctx->tuphdr->t_hoff;

    if (ctx->tuphdr->t_hoff + ctx->offset > ctx->lp_len) {
        report_corruption(ctx, psprintf("attribute with length %d starts at offset %u beyond total tuple length %u",
                                        thisatt->attlen, ctx->tuphdr->t_hoff + ctx->offset, ctx->lp_len));
        return false;
    }

    /* Skip null values */
    if ((infomask & HEAP_HASNULL) && att_isnull(ctx->attnum, ctx->tuphdr->t_bits)) {
        return true;
    }

    /* Skip non-varlena values, but update offset first */
    if (thisatt->attlen != -1) {
        ctx->offset = att_align_nominal(ctx->offset, thisatt->attalign);
        ctx->offset = att_addlength_pointer(ctx->offset, thisatt->attlen, tp + ctx->offset);
        if (ctx->tuphdr->t_hoff + ctx->offset > ctx->lp_len) {
            report_corruption(ctx, psprintf("attribute with length %d ends at offset %u beyond total tuple length %u",
                                            thisatt->attlen, ctx->tuphdr->t_hoff + ctx->offset, ctx->lp_len));
            return false;
        }
        return true;
    }

    /* Ok, we're looking at a varlena attribute. */
    ctx->offset = att_align_pointer(ctx->offset, thisatt->attalign, -1, tp + ctx->offset);

    /* Get the (possibly corrupt) varlena datum */
    attdatum = fetchatt(thisatt, tp + ctx->offset);

    /*
     * We have the datum, but we cannot decode it carelessly, as it may still
     * be corrupt.
     */

    /*
     * Check that VARTAG_SIZE won't hit a Trap on a corrupt va_tag before
     * risking a call into att_addlength_pointer.  Huge (>1GB) pointers set
     * the high bit of the tag.
     */
    if (VARATT_IS_EXTERNAL(tp + ctx->offset)) {
        uint8 base_tag;

        va_tag = VARTAG_EXTERNAL(tp + ctx->offset);
        base_tag = va_tag & 0x7f;
        if (base_tag != VARTAG_ONDISK && base_tag != VARTAG_BUCKET && base_tag != VARTAG_LOB) {
            report_corruption(ctx, psprintf("toasted attribute has unexpected TOAST tag %u", va_tag));
            /* We can't know where the next attribute begins */
            return false;
        }
    }

    /* Ok, should be safe now */
    ctx->offset = att_addlength_pointer(ctx->offset, thisatt->attlen, tp + ctx->offset);
    if (ctx->tuphdr->t_hoff + ctx->offset > ctx->lp_len) {
        report_corruption(ctx, psprintf("attribute with length %d ends at offset %u beyond total tuple length %u",
                                        thisatt->attlen, ctx->tuphdr->t_hoff + ctx->offset, ctx->lp_len));

        return false;
    }

    /*
     * heap_deform_tuple would be done with this attribute at this point,
     * having stored it in values[], and would continue to the next attribute.
     * We go further, because we need to check if the toast datum is corrupt.
     */

    /* Skip values that are not external */
    attr = (struct varlena *)DatumGetPointer(attdatum);
    if (!VARATT_IS_EXTERNAL(attr)) {
        return true;
    }

    /* The tuple header better claim to contain toasted values */
    if (!(infomask & HEAP_HASEXTERNAL)) {
        report_corruption(ctx, psprintf("external attribute with TOAST tag %u but tuple header flag HEAP_HASEXTERNAL "
                                        "not set",
                                        (unsigned)VARTAG_EXTERNAL(attr)));
        return true;
    }

    /*
     * Only plain on-disk TOAST pointers are reconciled with the toast table.
     * Bucket, LOB and huge pointers have a different layout or point
     * elsewhere.
     */
    if (VARTAG_EXTERNAL(attr) != VARTAG_ONDISK) {
        return true;
    }

    /*
     * Must copy attr into toast_pointer for alignment considerations
     */
    VARATT_EXTERNAL_GET_POINTER(toast_pointer, attr);

    /* Toasted attributes too large to be untoasted should never be stored */
    if (toast_pointer.va_rawsize > VARLENA_SIZE_LIMIT) {
        report_corruption(ctx, psprintf("toast value %u rawsize %d exceeds limit %d", toast_pointer.va_valueid,
                                        toast_pointer.va_rawsize, VARLENA_SIZE_LIMIT));
    }

    /* The relation better have a toast table */
    if (!ctx->rel->rd_rel->reltoastrelid) {
        report_corruption(ctx, psprintf("toast value %u is external but relation has no toast relation",
                                        toast_pointer.va_valueid));
        return true;
    }

    /* If we were told to skip toast checking, then we're done. */
    if (ctx->toast_rel == NULL) {
        return true;
    }

    /*
     * If this tuple is eligible to be pruned, we cannot check the toast.
     * Otherwise, we push a copy of the toast tuple so we can check it after
     * releasing the main table buffer lock.
     */
    if (!ctx->tuple_could_be_pruned) {
        ToastedAttribute *ta;

        ta = (ToastedAttribute *)palloc0(sizeof(ToastedAttribute));

        VARATT_EXTERNAL_GET_POINTER(ta->toast_pointer, attr);
        ta->blkno = ctx->blkno;
        ta->offnum = ctx->offnum;
        ta->attnum = ctx->attnum;
        ctx->toasted_attributes = lappend(ctx->toasted_attributes, ta);
    }

    return true;
}

/*
 * For each attribute collected in ctx->toasted_attributes, look up the value
 * in the toast table and perform checks on it.  This function should only be
 * called on toast pointers which cannot be vacuumed away during our
 * processing.
 */
static void check_toasted_attribute(HeapCheckContext *ctx, ToastedAttribute *ta)
{
    ScanKeyData toastkey;
    SysScanDesc toastscan;
    bool found_toasttup;
    HeapTuple toasttup;
    uint32 extsize;
    int32 expected_chunk_seq = 0;
    int32 last_chunk_seq;

    extsize = (uint32)ta->toast_pointer.va_extsize;
    last_chunk_seq = (extsize - 1) / TOAST_MAX_CHUNK_SIZE;

    /*
     * Setup a scan key to find chunks in toast table with matching va_valueid
     */
    ScanKeyInit(&toastkey, (AttrNumber)1, BTEqualStrategyNumber, F_OIDEQ,
                ObjectIdGetDatum(ta->toast_pointer.va_valueid));

    /*
     * Check if any chunks for this toasted object exist in the toast table,
     * accessible via the index.
     */
    toastscan = systable_beginscan_ordered(ctx->toast_rel, ctx->toast_index, SnapshotToast, 1, &toastkey);
    found_toasttup = false;
    while ((toasttup = systable_getnext_ordered(toastscan, ForwardScanDirection)) != NULL) {
        found_toasttup = true;
        check_toast_tuple(toasttup, ctx, ta, &expected_chunk_seq, extsize);
    }
    systable_endscan_ordered(toastscan);

    if (!found_toasttup) {
        report_toast_corruption(ctx, ta, psprintf("toast value %u not found in toast table",
                                                  ta->toast_pointer.va_valueid));
    } else if (expected_chunk_seq <= last_chunk_seq) {
        report_toast_corruption(ctx, ta, psprintf("toast value %u was expected to end at chunk %d, but ended while "
                                                  "expecting chunk %d",
                                                  ta->toast_pointer.va_valueid, last_chunk_seq, expected_chunk_seq));
    }
}

/*
 * Check the current tuple as tracked in ctx, recording any corruption found in
 * ctx->tupstore.
 *
 * We return some information about the status of xmin to aid in validating
 * update chains.
 */
static void check_tuple(HeapCheckContext *ctx, bool *xmin_commit_status_ok, XidCommitStatus *xmin_commit_status)
{
    /*
     * Check various forms of tuple header corruption, and if the header is
     * too corrupt, do not continue with other checks.
     */
    if (!check_tuple_header(ctx)) {
        return;
    }

    /*
     * Check tuple visibility.  If the inserting transaction aborted, we
     * cannot assume our relation description matches the tuple structure, and
     * therefore cannot check it.
     */
    if (!check_tuple_visibility(ctx, xmin_commit_status_ok, xmin_commit_status)) {
        return;
    }

    /*
     * The tuple is visible, so it must be compatible with the current version
     * of the relation descriptor. It might have fewer columns than are
     * present in the relation descriptor, but it cannot have more.
     */
    if (RelationGetDescr(ctx->rel)->natts < ctx->natts) {
        report_corruption(ctx, psprintf("number of attributes %u exceeds maximum expected for table %u", ctx->natts,
                                        RelationGetDescr(ctx->rel)->natts));
        return;
    }

    /*
     * Row-compressed tuples store their attributes in an encoded form that
     * depends on the page's compression dictionary; don't walk them.
     */
    if (HEAP_TUPLE_IS_COMPRESSED(ctx->tuphdr)) {
        return;
    }

    /*
     * Check each attribute unless we hit corruption that confuses what to do
     * next, at which point we abort further attribute checks for this tuple.
     * Note that we don't abort for all types of corruption, only for those
     * types where we don't know how to continue.  We also don't abort the
     * checking of toasted attributes collected from the tuple prior to
     * aborting.  Those will still be checked later along with other toasted
     * attributes collected from the page.
     */
    ctx->offset = 0;
    for (ctx->attnum = 0; ctx->attnum < ctx->natts; ctx->attnum++) {
        if (!check_tuple_attribute(ctx)) {
            break; /* cannot continue */
        }
    }

    /* revert attnum to -1 until we again examine individual attributes */
    ctx->attnum = -1;
}

/*
 * Update our cached range of valid transaction IDs.
 */
static void update_cached_xid_range(HeapCheckContext *ctx)
{
    /* Make cached copies */
    LWLockAcquire(XidGenLock, LW_SHARED);
    ctx->next_xid = t_thrd.xact_cxt.ShmemVariableCache->nextXid;
    ctx->oldest_xid = t_thrd.xact_cxt.ShmemVariableCache->oldestXid;
    LWLockRelease(XidGenLock);
}

/*
 * Update our cached next multitransaction ID.
 */
static void update_cached_mxid_range(HeapCheckContext *ctx)
{
    ctx->next_mxact = ReadNextMultiXactId();
}

/*
 * Checks whether a multitransaction ID is in the cached valid range, returning
 * the nature of the range violation, if any.
 *
 * openGauss does not expose the oldest multixact still kept in pg_multixact,
 * so the lower bound is the relation's relminmxid only.
 */
static XidBoundsViolation check_mxid_in_range(MultiXactId mxid, HeapCheckContext *ctx)
{
    if (!MultiXactIdIsValid(mxid)) {
        return XID_INVALID;
    }
    if (MultiXactIdIsValid(ctx->relminmxid) && mxid < ctx->relminmxid) {
        return XID_PRECEDES_RELMIN;
    }
    if (ctx->next_mxact <= mxid) {
        return XID_IN_FUTURE;
    }
    return XID_BOUNDS_OK;
}

/*
 * Checks whether the given mxid is valid to appear in the heap being checked,
 * returning the nature of the range violation, if any.
 *
 * This function attempts to return quickly by caching the known valid mxid
 * range in ctx.  Callers should already have performed the initial setup of
 * the cache prior to the first call to this function.
 */
static XidBoundsViolation check_mxid_valid_in_rel(MultiXactId mxid, HeapCheckContext *ctx)
{
    XidBoundsViolation result;

    result = check_mxid_in_range(mxid, ctx);
    if (result == XID_BOUNDS_OK) {
        return XID_BOUNDS_OK;
    }

    /* The range may have advanced.  Recheck. */
    update_cached_mxid_range(ctx);
    return check_mxid_in_range(mxid, ctx);
}

/*
 * Checks whether the given transaction ID is (or was recently) valid to appear
 * in the heap being checked, or whether it is too old or too new to appear in
 * the relation, returning information about the nature of the bounds violation.
 *
 * We cache the range of valid transaction IDs.  If xid is in that range, we
 * conclude that it is valid, even though concurrent changes to the table might
 * invalidate it under certain corrupt conditions.  Reporting the xid as valid
 * under such conditions seems acceptable, since if we had checked it earlier
 * in our scan it would have truly been valid at that time.
 *
 * If the status argument is not NULL, and if and only if the transaction ID
 * appears to be valid in this relation, the status argument will be set with
 * the commit status of the transaction ID.
 */
static XidBoundsViolation get_xid_status(TransactionId xid, HeapCheckContext *ctx, XidCommitStatus *status)
{
    /* Quick check for special xids */
    if (!TransactionIdIsValid(xid)) {
        return XID_INVALID;
    } else if (xid == BootstrapTransactionId || xid == FrozenTransactionId) {
        if (status != NULL) {
            *status = CHK_XID_COMMITTED;
        }
        return XID_BOUNDS_OK;
    }

    /* Check if the xid is within bounds */
    if (xid >= ctx->next_xid || xid < ctx->oldest_xid) {
        /*
         * We may have been checking against stale values.  Update the cached
         * range to be sure.
         */
        update_cached_xid_range(ctx);
    }

    if (ctx->next_xid <= xid) {
        return XID_IN_FUTURE;
    }
    if (xid < ctx->oldest_xid) {
        return XID_PRECEDES_CLUSTERMIN;
    }
    if (TransactionIdIsNormal(ctx->relfrozenxid) && xid < ctx->relfrozenxid) {
        return XID_PRECEDES_RELMIN;
    }

    /* Early return if the caller does not request clog checking */
    if (status == NULL) {
        return XID_BOUNDS_OK;
    }

    /* Early return if we just checked this xid in a prior call */
    if (xid == ctx->cached_xid) {
        *status = ctx->cached_status;
        return XID_BOUNDS_OK;
    }

    /*
     * Unlike PostgreSQL there is no XactTruncationLock to hold here.
     * vac_truncate_clog() removes pg_clog segments before it advances
     * oldestXid, so an xid that passed the checks above can still have its
     * clog page removed concurrently and make the lookup below fail.  Healthy
     * tuples are not affected since their xids are not older than
     * relfrozenxid; only a corrupt xid in that window turns into an ERROR
     * instead of a reported corruption.
     */
    if (TransactionIdIsCurrentTransactionId(xid)) {
        *status = CHK_XID_IS_CURRENT_XID;
    } else if (TransactionIdIsInProgress(xid)) {
        *status = CHK_XID_IN_PROGRESS;
    } else if (TransactionIdDidCommit(xid)) {
        *status = CHK_XID_COMMITTED;
    } else {
        *status = CHK_XID_ABORTED;
    }
    ctx->cached_xid = xid;
    ctx->cached_status = *status;
    return XID_BOUNDS_OK;
}
