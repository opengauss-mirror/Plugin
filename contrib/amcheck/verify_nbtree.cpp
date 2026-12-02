/*-------------------------------------------------------------------------
 *
 * verify_nbtree.cpp
 *		Verifies the integrity of nbtree indexes based on invariants.
 *
 * For B-Tree indexes, verification includes checking that each page in the
 * target index has items in logical order as reported by an insertion scankey
 * (the insertion scankey sort-wise NULL semantics are needed for
 * verification).
 *
 * When index-to-heap verification is requested, a Bloom filter is used to
 * fingerprint all tuples in the target index, as the index is traversed to
 * verify its structure.  A heap scan later uses Bloom filter probes to verify
 * that every visible heap tuple has a matching index tuple.
 *
 * Ported from PostgreSQL contrib/amcheck/verify_nbtree.c (amcheck 1.4).
 * openGauss specifics:
 *	- Only astore B-Tree indexes (relam = btree) on non-partitioned tables are
 *	  supported.  UStore indexes (ubtree) should be checked with
 *	  gs_index_verify().
 *	- openGauss B-Tree version 3 corresponds to PostgreSQL B-Tree version 4
 *	  (heapkeyspace, suffix truncation, deduplication); version 2 indexes
 *	  (system catalogs, pre-upgrade indexes) are !heapkeyspace.
 *	- Deleted pages keep the 32-bit xact in the level field, so their level is
 *	  never trusted (PostgreSQL 13 behaviour).
 *
 * Portions Copyright (c) 2017-2024, PostgreSQL Global Development Group
 * Portions Copyright (c) 2026, openGauss Contributors
 *
 * IDENTIFICATION
 *	  contrib/amcheck/verify_nbtree.cpp
 *
 *-------------------------------------------------------------------------
 */
#include "postgres.h"
#include "knl/knl_variable.h"

#include "access/heapam.h"
#include "access/nbtree.h"
#include "access/relscan.h"
#include "access/transam.h"
#include "access/tuptoaster.h"
#include "access/xact.h"
#include "catalog/index.h"
#include "catalog/pg_am.h"
#include "executor/executor.h"
#include "funcapi.h"
#include "miscadmin.h"
#include "storage/buf/bufmgr.h"
#include "storage/lmgr.h"
#include "storage/smgr/smgr.h"
#include "utils/builtins.h"
#include "utils/guc.h"
#include "utils/memutils.h"
#include "utils/rel.h"
#include "utils/rel_gs.h"
#include "utils/snapmgr.h"
#include "utils/timestamp.h"

#include "bloomfilter.h"

PG_MODULE_MAGIC;

/*
 * A B-Tree cannot possibly have this many levels, since there must be one
 * block per level, which is bound by the range of BlockNumber:
 */
#define InvalidBtreeLevel ((uint32)InvalidBlockNumber)
#define BTreeTupleGetNKeyAtts(itup, rel) \
    Min(IndexRelationGetNumberOfKeyAttributes(rel), BTREE_TUPLE_GET_NUM_OF_ATTS(itup, rel))
#define BTPageGetOpaque(page) ((BTPageOpaqueInternal)PageGetSpecialPointer(page))

/* Argument positions of bt_index_check() and bt_index_parent_check() */
#define BT_CHECK_ARG_INDEX 0
#define BT_CHECK_ARG_HEAPALLINDEXED 1
#define BT_CHECK_ARG_CHECKUNIQUE 2
#define BT_PARENT_CHECK_ARG_ROOTDESCEND 2
#define BT_PARENT_CHECK_ARG_CHECKUNIQUE 3

/* Each leaf page is assumed to hold at least MAX_TIDS_PER_BTREE_PAGE / 3 plain tuples */
#define MIN_PLAIN_TUPLES_DIVISOR 3
#define UINT32_BITS 32

/*
 * State associated with verifying a B-Tree index
 *
 * target is the point of reference for a verification operation.
 *
 * Other B-Tree pages may be allocated, but those are always auxiliary (e.g.,
 * they are current target's child pages).  Conceptually, problems are only
 * ever found in the current target page (or for a particular heap tuple during
 * heapallindexed verification).  Each page found by verification's left/right,
 * top/bottom scan becomes the target exactly once.
 */
typedef struct BtreeCheckState {
    /*
     * Unchanging state, established at start of verification:
     */

    /* B-Tree Index Relation and associated heap relation */
    Relation rel;
    Relation heaprel;
    /* rel is heapkeyspace index? */
    bool heapkeyspace;
    /* ShareLock held on heap/index, rather than AccessShareLock? */
    bool readonly;
    /* Also verifying heap has no unindexed tuples? */
    bool heapallindexed;
    /* Also making sure non-pivot tuples can be found by new search? */
    bool rootdescend;
    /* Also check uniqueness constraint if index is unique */
    bool checkunique;
    /* Per-page context */
    MemoryContext targetcontext;
    /* Buffer access strategy */
    BufferAccessStrategy checkstrategy;

    /*
     * Info for uniqueness checking. Fill these fields once per index check.
     */
    IndexInfo *indexinfo;
    Snapshot snapshot;

    /*
     * Mutable state, for verification of particular page:
     */

    /* Current target page */
    Page target;
    /* Target block number */
    BlockNumber targetblock;
    /* Target page's LSN */
    XLogRecPtr targetlsn;

    /*
     * Low key: high key of left sibling of target page.  Used only for child
     * verification.  So, 'lowkey' is kept only when 'readonly' is set.
     */
    IndexTuple lowkey;

    /*
     * The rightlink and incomplete split flag of block one level down to the
     * target page, which was visited last time via downlink from target page.
     * We use it to check for missing downlinks.
     */
    BlockNumber prevrightlink;
    bool previncompletesplit;

    /*
     * Mutable state, for optional heapallindexed verification:
     */

    /* Bloom filter fingerprints B-Tree index */
    amcheck_bloom_filter *filter;
    /* Debug counter */
    int64 heaptuplespresent;
} BtreeCheckState;

/*
 * Starting point for verifying an entire B-Tree index level
 */
typedef struct BtreeLevel {
    /* Level number (0 is leaf page level). */
    uint32 level;

    /* Left most block on level.  Scan of level begins here. */
    BlockNumber leftmost;

    /* Is this level reported as "true" root level by meta page? */
    bool istruerootlevel;
} BtreeLevel;

/*
 * Information about the last visible entry with current B-tree key.  Used
 * for validation of the unique constraint.
 */
typedef struct BtreeLastVisibleEntry {
    BlockNumber blkno;   /* Index block */
    OffsetNumber offset; /* Offset on index block */
    int postingIndex;    /* Number in the posting list (-1 for
                          * non-deduplicated tuples) */
    ItemPointer tid;     /* Heap tid */
} BtreeLastVisibleEntry;

extern "C" Datum bt_index_check(PG_FUNCTION_ARGS);
extern "C" Datum bt_index_parent_check(PG_FUNCTION_ARGS);

PG_FUNCTION_INFO_V1(bt_index_check);
PG_FUNCTION_INFO_V1(bt_index_parent_check);

static void bt_index_check_internal(Oid indrelid, bool parentcheck, bool heapallindexed, bool rootdescend,
                                    bool checkunique);
static inline void btree_index_checkable(Relation rel);
static inline void btree_heap_checkable(Relation heaprel, Relation indrel);
static inline bool btree_index_mainfork_expected(Relation rel);
static void bt_check_every_level(Relation rel, Relation heaprel, bool heapkeyspace, bool readonly,
                                 bool heapallindexed, bool rootdescend, bool checkunique);
static BtreeLevel bt_check_level_from_leftmost(BtreeCheckState *state, BtreeLevel level);
static bool bt_leftmost_ignoring_half_dead(BtreeCheckState *state, BlockNumber start,
                                           BTPageOpaqueInternal start_opaque);
static void bt_recheck_sibling_links(BtreeCheckState *state, BlockNumber btpo_prev_from_target,
                                     BlockNumber leftcurrent);
static bool heap_entry_is_visible(BtreeCheckState *state, ItemPointer tid);
static void bt_report_duplicate(BtreeCheckState *state, BtreeLastVisibleEntry *lVis, ItemPointer nexttid,
                                BlockNumber nblock, OffsetNumber noffset, int nposting);
static void bt_entry_unique_check(BtreeCheckState *state, IndexTuple itup, BlockNumber targetblock,
                                  OffsetNumber offset, BtreeLastVisibleEntry *lVis);
static void bt_target_page_check(BtreeCheckState *state);
static BTScanInsert bt_right_page_check_scankey(BtreeCheckState *state, OffsetNumber *rightfirstoffset);
static void bt_child_check(BtreeCheckState *state, BTScanInsert targetkey, OffsetNumber downlinkoffnum);
static void bt_child_highkey_check(BtreeCheckState *state, OffsetNumber target_downlinkoffnum, Page loaded_child,
                                   uint32 target_level);
static void bt_downlink_missing_check(BtreeCheckState *state, bool rightsplit, BlockNumber blkno, Page page);
static void bt_heap_fingerprint_probe(BtreeCheckState *state, Snapshot snapshot);
static void bt_heapscan_mvcc(BtreeCheckState *state, IndexInfo *indexinfo, Snapshot snapshot);
static void bt_tuple_present_callback(Relation index, HeapTuple htup, Datum *values, const bool *isnull,
                                      bool tupleIsAlive, void *checkstate);
static IndexTuple bt_normalize_tuple(BtreeCheckState *state, IndexTuple itup);
static inline IndexTuple bt_posting_plain_tuple(IndexTuple itup, int n);
static bool bt_rootdescend(BtreeCheckState *state, IndexTuple itup);
static inline bool offset_is_negative_infinity(BTPageOpaqueInternal opaque, OffsetNumber offset);
static inline bool invariant_l_offset(BtreeCheckState *state, BTScanInsert key, OffsetNumber upperbound);
static inline bool invariant_leq_offset(BtreeCheckState *state, BTScanInsert key, OffsetNumber upperbound);
static inline bool invariant_g_offset(BtreeCheckState *state, BTScanInsert key, OffsetNumber lowerbound);
static inline bool invariant_l_nontarget_offset(BtreeCheckState *state, BTScanInsert key,
                                                BlockNumber nontargetblock, Page nontarget,
                                                OffsetNumber upperbound);
static Page palloc_btree_page(BtreeCheckState *state, BlockNumber blocknum);
static inline BTScanInsert bt_mkscankey_pivotsearch(Relation rel, IndexTuple itup);
static ItemId PageGetItemIdCareful(BtreeCheckState *state, BlockNumber block, Page page, OffsetNumber offset);
static inline ItemPointer BTreeTupleGetHeapTIDCareful(BtreeCheckState *state, IndexTuple itup, bool nonpivot);
static inline ItemPointer BTreeTupleGetPointsToTID(IndexTuple itup);

/*
 * bt_index_check(index regclass, heapallindexed boolean, checkunique boolean)
 *
 * Verify integrity of B-Tree index.
 *
 * Acquires AccessShareLock on heap & index relations.  Does not consider
 * invariants that exist between parent/child pages.  Optionally verifies
 * that heap does not contain any unindexed or incorrectly indexed tuples.
 */
Datum bt_index_check(PG_FUNCTION_ARGS)
{
    Oid indrelid = PG_GETARG_OID(BT_CHECK_ARG_INDEX);
    bool heapallindexed = false;
    bool checkunique = false;

    if (PG_NARGS() > BT_CHECK_ARG_HEAPALLINDEXED) {
        heapallindexed = PG_GETARG_BOOL(BT_CHECK_ARG_HEAPALLINDEXED);
    }
    if (PG_NARGS() > BT_CHECK_ARG_CHECKUNIQUE) {
        checkunique = PG_GETARG_BOOL(BT_CHECK_ARG_CHECKUNIQUE);
    }

    bt_index_check_internal(indrelid, false, heapallindexed, false, checkunique);

    PG_RETURN_VOID();
}

/*
 * bt_index_parent_check(index regclass, heapallindexed boolean, rootdescend boolean, checkunique boolean)
 *
 * Verify integrity of B-Tree index.
 *
 * Acquires ShareLock on heap & index relations.  Verifies that downlinks in
 * parent pages are valid lower bounds on child pages.  Optionally verifies
 * that heap does not contain any unindexed or incorrectly indexed tuples.
 */
Datum bt_index_parent_check(PG_FUNCTION_ARGS)
{
    Oid indrelid = PG_GETARG_OID(BT_CHECK_ARG_INDEX);
    bool heapallindexed = false;
    bool rootdescend = false;
    bool checkunique = false;

    if (PG_NARGS() > BT_CHECK_ARG_HEAPALLINDEXED) {
        heapallindexed = PG_GETARG_BOOL(BT_CHECK_ARG_HEAPALLINDEXED);
    }
    if (PG_NARGS() > BT_PARENT_CHECK_ARG_ROOTDESCEND) {
        rootdescend = PG_GETARG_BOOL(BT_PARENT_CHECK_ARG_ROOTDESCEND);
    }
    if (PG_NARGS() > BT_PARENT_CHECK_ARG_CHECKUNIQUE) {
        checkunique = PG_GETARG_BOOL(BT_PARENT_CHECK_ARG_CHECKUNIQUE);
    }

    bt_index_check_internal(indrelid, true, heapallindexed, rootdescend, checkunique);

    PG_RETURN_VOID();
}

/*
 * Helper for bt_index_[parent_]check, coordinating the bulk of the work.
 */
static void bt_index_check_internal(Oid indrelid, bool parentcheck, bool heapallindexed, bool rootdescend,
                                    bool checkunique)
{
    Oid heapid;
    Relation indrel;
    Relation heaprel;
    LOCKMODE lockmode;
    Oid save_userid;
    int save_sec_context;
    int save_nestlevel;

    if (parentcheck) {
        lockmode = ShareLock;
    } else {
        lockmode = AccessShareLock;
    }

    /*
     * We must lock table before index to avoid deadlocks.  However, if the
     * passed indrelid isn't an index then IndexGetRelation() will fail.
     * Rather than emitting a not-very-helpful error message, postpone
     * complaining, expecting that the is-it-an-index test below will fail.
     *
     * In hot standby mode this will raise an error when parentcheck is true.
     */
    heapid = IndexGetRelation(indrelid, true);
    if (OidIsValid(heapid)) {
        heaprel = heap_open(heapid, lockmode);

        /*
         * Switch to the table owner's userid, so that any index functions are
         * run as that user.  Also lock down security-restricted operations,
         * restrict search_path and arrange to make GUC variable changes local
         * to this command.
         */
        GetUserIdAndSecContext(&save_userid, &save_sec_context);
        SetUserIdAndSecContext(heaprel->rd_rel->relowner, save_sec_context | SECURITY_RESTRICTED_OPERATION);
        save_nestlevel = NewGUCNestLevel();
        (void)set_config_option("search_path", "pg_catalog, pg_temp", PGC_USERSET, PGC_S_SESSION, GUC_ACTION_SAVE,
                                true, 0, false);
    } else {
        heaprel = NULL;
        /* Set these just to suppress "uninitialized variable" warnings */
        save_userid = InvalidOid;
        save_sec_context = -1;
        save_nestlevel = -1;
    }

    /*
     * Open the target index relations separately (like relation_openrv(), but
     * with heap relation locked first to prevent deadlocking).  In hot
     * standby mode this will raise an error when parentcheck is true.
     *
     * There is no need for the usual indcheckxmin usability horizon test
     * here, even in the heapallindexed case, because index undergoing
     * verification only needs to have entries for a new transaction snapshot.
     * (If this is a parentcheck verification, there is no question about
     * committed or recently dead heap tuples lacking index entries due to
     * concurrent activity.)
     */
    indrel = index_open(indrelid, lockmode);

    /*
     * Since we did the IndexGetRelation call above without any lock, it's
     * barely possible that a race against an index drop/recreation could have
     * netted us the wrong table.
     */
    if (heaprel == NULL || heapid != IndexGetRelation(indrelid, false)) {
        ereport(ERROR, (errcode(ERRCODE_UNDEFINED_TABLE),
                        errmsg("could not open parent table of index \"%s\"", RelationGetRelationName(indrel))));
    }

    /* Relation suitable for checking as B-Tree? */
    btree_index_checkable(indrel);
    btree_heap_checkable(heaprel, indrel);

    if (btree_index_mainfork_expected(indrel)) {
        bool heapkeyspace = false;
        bool allequalimage = false;

        RelationOpenSmgr(indrel);
        if (!smgrexists(indrel->rd_smgr, MAIN_FORKNUM)) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("index \"%s\" lacks a main relation fork", RelationGetRelationName(indrel))));
        }

        /* Extract metadata from metapage, and sanitize it in passing */
        btree_meta_version(indrel, &heapkeyspace, &allequalimage);
        if (allequalimage && !heapkeyspace) {
            ereport(ERROR,
                    (errcode(ERRCODE_INDEX_CORRUPTED),
                     errmsg("index \"%s\" metapage has equalimage field set on unsupported nbtree version",
                            RelationGetRelationName(indrel))));
        }
        if (allequalimage && !btree_allequalimage(indrel, false)) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("index \"%s\" metapage incorrectly indicates that deduplication is safe",
                                   RelationGetRelationName(indrel))));
        }

        /* Check index, possibly against table it is an index on */
        bt_check_every_level(indrel, heaprel, heapkeyspace, parentcheck, heapallindexed, rootdescend,
                             checkunique);
    }

    /* Roll back any GUC changes executed by index functions */
    AtEOXact_GUC(false, save_nestlevel);

    /* Restore userid and security context */
    SetUserIdAndSecContext(save_userid, save_sec_context);

    /*
     * Release locks early. That's ok here because nothing in the called
     * routines will trigger shared cache invalidations to be sent, so we can
     * relax the usual pattern of only releasing locks after commit.
     */
    index_close(indrel, lockmode);
    if (heaprel) {
        heap_close(heaprel, lockmode);
    }
}

/*
 * Basic checks about the suitability of a relation for checking as a B-Tree
 * index.
 *
 * NB: Intentionally not checking permissions, the function is normally not
 * callable by non-superusers. If granted, it's useful to be able to check a
 * whole cluster.
 */
static inline void btree_index_checkable(Relation rel)
{
    if (rel->rd_rel->relam == UBTREE_AM_OID) {
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                        errmsg("only B-Tree indexes are supported as targets for verification"),
                        errdetail("Relation \"%s\" is a UStore B-Tree index.", RelationGetRelationName(rel)),
                        errhint("Use gs_index_verify() to verify UStore indexes.")));
    }

    if (RelationIsGlobalIndex(rel)) {
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                        errmsg("cannot check index \"%s\"", RelationGetRelationName(rel)),
                        errdetail("Global partitioned indexes are not supported.")));
    }

    if (rel->rd_rel->relkind != RELKIND_INDEX || rel->rd_rel->relam != BTREE_AM_OID) {
        ereport(ERROR,
                (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                 errmsg("only B-Tree indexes are supported as targets for verification"),
                 errdetail("Relation \"%s\" is not a B-Tree index.", RelationGetRelationName(rel))));
    }

    if (RelationIsPartitioned(rel)) {
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                        errmsg("cannot check index \"%s\"", RelationGetRelationName(rel)),
                        errdetail("Indexes on partitioned tables are not supported.")));
    }

    if (RelationIsCrossBucketIndex(rel) || RELATION_OWN_BUCKET(rel)) {
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                        errmsg("cannot check index \"%s\"", RelationGetRelationName(rel)),
                        errdetail("Indexes on hash bucket tables are not supported.")));
    }

    if (RELATION_IS_OTHER_TEMP(rel)) {
        ereport(ERROR,
                (errcode(ERRCODE_FEATURE_NOT_SUPPORTED), errmsg("cannot access temporary tables of other sessions"),
                 errdetail("Index \"%s\" is associated with temporary relation.", RelationGetRelationName(rel))));
    }

    if (!rel->rd_index->indisvalid) {
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                        errmsg("cannot check index \"%s\"", RelationGetRelationName(rel)),
                        errdetail("Index is not valid.")));
    }
}

/*
 * The heapallindexed scan and uniqueness checks only understand astore heap
 * tuples, which is also the only kind of table an astore B-Tree can index.
 */
static inline void btree_heap_checkable(Relation heaprel, Relation indrel)
{
    if (RelationIsUstoreFormat(heaprel) || RelationIsColStore(heaprel) || RelationIsPartitioned(heaprel) ||
        RELATION_OWN_BUCKET(heaprel)) {
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                        errmsg("cannot check index \"%s\"", RelationGetRelationName(indrel)),
                        errdetail("Only indexes on non-partitioned astore tables are supported.")));
    }
}

/*
 * Check if B-Tree index relation should have a file for its main relation
 * fork.  Verification uses this to skip unlogged indexes when in hot standby
 * mode, where there is simply nothing to verify.  We behave as if the
 * relation is empty.
 *
 * NB: Caller should call btree_index_checkable() before calling here.
 */
static inline bool btree_index_mainfork_expected(Relation rel)
{
    if (rel->rd_rel->relpersistence != RELPERSISTENCE_UNLOGGED || !RecoveryInProgress()) {
        return true;
    }

    ereport(DEBUG1, (errcode(ERRCODE_READ_ONLY_SQL_TRANSACTION),
                     errmsg("cannot verify unlogged index \"%s\" during recovery, skipping",
                            RelationGetRelationName(rel))));

    return false;
}

/*
 * Main entry point for B-Tree SQL-callable functions. Walks the B-Tree in
 * logical order, verifying invariants as it goes.  Optionally, verification
 * checks if the heap relation contains any tuples that are not represented in
 * the index but should be.
 *
 * It is the caller's responsibility to acquire appropriate heavyweight lock on
 * the index relation, and advise us if extra checks are safe when a ShareLock
 * is held.  (A lock of the same type must also have been acquired on the heap
 * relation.)
 *
 * A ShareLock is generally assumed to prevent any kind of physical
 * modification to the index structure, including modifications that VACUUM may
 * make.  This does not include setting of the LP_DEAD bit by concurrent index
 * scans, although that is just metadata that is not able to directly affect
 * any check performed here.
 */
static void bt_check_every_level(Relation rel, Relation heaprel, bool heapkeyspace, bool readonly,
                                 bool heapallindexed, bool rootdescend, bool checkunique)
{
    BtreeCheckState *state;
    Page metapage;
    BTMetaPageData *metad;
    uint32 previouslevel;
    BtreeLevel current;
    Snapshot snapshot = SnapshotAny;

    if (!readonly) {
        elog(DEBUG1, "verifying consistency of tree structure for index \"%s\"", RelationGetRelationName(rel));
    } else {
        elog(DEBUG1, "verifying consistency of tree structure for index \"%s\" with cross-level checks",
             RelationGetRelationName(rel));
    }

    /*
     * Initialize state for entire verification operation
     */
    state = (BtreeCheckState *)palloc0(sizeof(BtreeCheckState));
    state->rel = rel;
    state->heaprel = heaprel;
    state->heapkeyspace = heapkeyspace;
    state->readonly = readonly;
    state->heapallindexed = heapallindexed;
    state->rootdescend = rootdescend;
    state->checkunique = checkunique;
    state->snapshot = InvalidSnapshot;

    if (state->heapallindexed) {
        int64 total_pages;
        int64 total_elems;
        uint64 seed;

        /*
         * Size Bloom filter based on estimated number of tuples in index,
         * while conservatively assuming that each block must contain at least
         * MAX_TIDS_PER_BTREE_PAGE / 3 "plain" tuples -- see
         * bt_posting_plain_tuple() for definition, and details of how posting
         * list tuples are handled.
         */
        total_pages = RelationGetNumberOfBlocks(rel);
        total_elems = Max(total_pages * (MAX_TIDS_PER_BTREE_PAGE / MIN_PLAIN_TUPLES_DIVISOR),
                          (int64)state->rel->rd_rel->reltuples);
        /* Generate a random seed to avoid repetition */
        seed = ((uint64)random() << UINT32_BITS) ^ (uint64)random() ^ (uint64)GetCurrentTimestamp();
        /* Create Bloom filter to fingerprint index */
        state->filter =
            amcheck_bloom_create(total_elems, u_sess->attr.attr_memory.maintenance_work_mem, seed);
        state->heaptuplespresent = 0;

        /*
         * Register our own snapshot in !readonly case.  This needs to happen
         * before index fingerprinting begins, so we can later be certain that
         * index fingerprinting should have reached all tuples returned by the
         * heap scan.
         */
        if (!state->readonly) {
            /*
             * GetTransactionSnapshot() always acquires a new MVCC snapshot in
             * READ COMMITTED mode.  A new snapshot is guaranteed to have all
             * the entries it requires in the index.
             *
             * We must defend against the possibility that an old xact
             * snapshot was returned at higher isolation levels when that
             * snapshot is not safe for index scans of the target index.  This
             * is possible when the snapshot sees tuples that are before the
             * index's indcheckxmin horizon.  Throwing an error here should be
             * very rare.  It doesn't seem worth using a secondary snapshot to
             * avoid this.
             */
            snapshot = RegisterSnapshot(GetTransactionSnapshot());
            if (IsolationUsesXactSnapshot() && rel->rd_index->indcheckxmin &&
                !TransactionIdPrecedes(HeapTupleGetRawXmin(rel->rd_indextuple), snapshot->xmin)) {
                ereport(ERROR, (errcode(ERRCODE_T_R_SERIALIZATION_FAILURE),
                                errmsg("index \"%s\" cannot be verified using transaction snapshot",
                                       RelationGetRelationName(rel))));
            }
        }
    }

    /*
     * We need a snapshot to check the uniqueness of the index. For better
     * performance take it once per index check. If snapshot already taken
     * reuse it.
     */
    if (state->checkunique) {
        state->indexinfo = BuildIndexInfo(state->rel);
        if (state->indexinfo->ii_Unique) {
            if (snapshot != SnapshotAny) {
                state->snapshot = snapshot;
            } else {
                state->snapshot = RegisterSnapshot(GetTransactionSnapshot());
            }
        }
    }

    Assert(!state->rootdescend || state->readonly);
    if (state->rootdescend && !state->heapkeyspace) {
        ereport(ERROR,
                (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                 errmsg("cannot verify that tuples from index \"%s\" can each be found by an independent index search",
                        RelationGetRelationName(rel)),
                 errhint("Only B-Tree version 3 indexes support rootdescend verification.")));
    }

    /* Create context for page */
    state->targetcontext = AllocSetContextCreate(CurrentMemoryContext, "amcheck context", ALLOCSET_DEFAULT_SIZES);
    state->checkstrategy = GetAccessStrategy(BAS_BULKREAD);

    /* Get true root block from meta-page */
    metapage = palloc_btree_page(state, BTREE_METAPAGE);
    /*
     * Certain deletion patterns can result in "skinny" B-Tree indexes, where
     * the fast root and true root differ.
     *
     * Start from the true root, not the fast root, unlike conventional index
     * scans.  This approach is more thorough, and removes the risk of
     * following a stale fast root from the meta page.
     */
    metad = BTPageGetMeta(metapage);
    if (metad->btm_fastroot != metad->btm_root) {
        ereport(DEBUG1, (errcode(ERRCODE_NO_DATA),
                         errmsg_internal("harmless fast root mismatch in index \"%s\"", RelationGetRelationName(rel)),
                         errdetail_internal("Fast root block %u (level %u) differs from true root block %u (level %u).",
                                            metad->btm_fastroot, metad->btm_fastlevel, metad->btm_root,
                                            metad->btm_level)));
    }

    /*
     * Starting at the root, verify every level.  Move left to right, top to
     * bottom.  Note that there may be no pages other than the meta page (meta
     * page can indicate that root is P_NONE when the index is totally empty).
     */
    previouslevel = InvalidBtreeLevel;
    current.level = metad->btm_level;
    current.leftmost = metad->btm_root;
    current.istruerootlevel = true;
    while (current.leftmost != P_NONE) {
        /*
         * Verify this level, and get left most page for next level down, if
         * not at leaf level
         */
        current = bt_check_level_from_leftmost(state, current);
        if (current.leftmost == InvalidBlockNumber) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("index \"%s\" has no valid pages on level below %u or first level",
                                   RelationGetRelationName(rel), previouslevel)));
        }

        previouslevel = current.level;
    }

    /*
     * * Check whether heap contains unindexed/malformed tuples *
     */
    if (state->heapallindexed) {
        bt_heap_fingerprint_probe(state, snapshot);

        if (snapshot != SnapshotAny) {
            UnregisterSnapshot(snapshot);
        }

        amcheck_bloom_free(state->filter);
    }

    /* Be tidy: */
    if (snapshot == SnapshotAny && state->snapshot != InvalidSnapshot) {
        UnregisterSnapshot(state->snapshot);
    }
    MemoryContextDelete(state->targetcontext);
}

/*
 * Probe the Bloom filter with every heap tuple that should have an index
 * entry.
 *
 * In readonly mode we hold ShareLock, so the regular index build scan with
 * SnapshotAny and its own time qual checks behaves like a CREATE INDEX.
 *
 * In !readonly mode the heap must be scanned with the MVCC snapshot that was
 * registered before index fingerprinting started.  openGauss'
 * IndexBuildHeapScan() always takes a fresh snapshot (or treats a supplied
 * scan as a parallel build scan with SnapshotAny), so we drive the scan
 * ourselves.
 */
static void bt_heap_fingerprint_probe(BtreeCheckState *state, Snapshot snapshot)
{
    IndexInfo *indexinfo = BuildIndexInfo(state->rel);

    /*
     * Don't wait for uncommitted tuple xact commit/abort when index is a
     * unique index on a catalog (or an index used by an exclusion
     * constraint).  This could otherwise happen in the readonly case.
     */
    indexinfo->ii_Unique = false;
    indexinfo->ii_ExclusionOps = NULL;
    indexinfo->ii_ExclusionProcs = NULL;
    indexinfo->ii_ExclusionStrats = NULL;
    indexinfo->ii_Concurrent = false;

    elog(DEBUG1, "verifying that tuples from index \"%s\" are present in \"%s\"", RelationGetRelationName(state->rel),
         RelationGetRelationName(state->heaprel));

    if (state->readonly) {
        (void)IndexBuildHeapScan(state->heaprel, state->rel, indexinfo, true, bt_tuple_present_callback,
                                 (void *)state, NULL);
    } else {
        bt_heapscan_mvcc(state, indexinfo, snapshot);
    }

    ereport(DEBUG1,
            (errmsg_internal("finished verifying presence of " INT64_FORMAT
                             " tuples from table \"%s\" with bitset %.2f%% set",
                             state->heaptuplespresent, RelationGetRelationName(state->heaprel),
                             100.0 * amcheck_bloom_prop_bits_set(state->filter))));
}

/*
 * Scan the heap with caller's MVCC snapshot, forming an index tuple for each
 * visible tuple the way CREATE INDEX CONCURRENTLY's first scan would.
 *
 * As in IndexBuildHeapScan(), heap-only tuples are reported under the TID of
 * their HOT chain's root, so index tuples with stale values for the latest
 * tuple in a HOT chain will be detected.
 */
static void bt_heapscan_mvcc(BtreeCheckState *state, IndexInfo *indexinfo, Snapshot snapshot)
{
    Relation heaprel = state->heaprel;
    Datum values[INDEX_MAX_KEYS];
    bool isnull[INDEX_MAX_KEYS];
    EState *estate = CreateExecutorState();
    ExprContext *econtext = GetPerTupleExprContext(estate);
    TupleTableSlot *slot = MakeSingleTupleTableSlot(RelationGetDescr(heaprel));
    List *predicate = NIL;
    TableScanDesc scan;
    HeapTuple heapTuple;
    BlockNumber root_blkno = InvalidBlockNumber;
    OffsetNumber root_offsets[MaxHeapTuplesPerPage];

    Assert(IsMVCCSnapshot(snapshot));

    econtext->ecxt_scantuple = slot;
    if (estate->es_is_flt_frame) {
        predicate = (List *)ExecPrepareQualByFlatten(indexinfo->ii_Predicate, estate);
    } else {
        predicate = (List *)ExecPrepareExpr((Expr *)indexinfo->ii_Predicate, estate);
    }

    scan = heap_beginscan_strat(heaprel, snapshot, 0, NULL, true, true);
    while ((heapTuple = (HeapTuple)heap_getnext(scan, ForwardScanDirection)) != NULL) {
        CHECK_FOR_INTERRUPTS();

        /* Build the map of HOT chain roots when we reach a new page */
        if (scan->rs_cblock != root_blkno) {
            Page page = BufferGetPage(scan->rs_cbuf);

            LockBuffer(scan->rs_cbuf, BUFFER_LOCK_SHARE);
            heap_get_root_tuples(page, root_offsets);
            LockBuffer(scan->rs_cbuf, BUFFER_LOCK_UNLOCK);

            root_blkno = scan->rs_cblock;
        }

        MemoryContextReset(econtext->ecxt_per_tuple_memory);
        (void)ExecStoreTuple(heapTuple, slot, InvalidBuffer, false);

        /* In a partial index, discard tuples that don't satisfy the predicate */
        if (predicate != NIL && !ExecQual(predicate, econtext)) {
            continue;
        }

        FormIndexDatum(indexinfo, slot, estate, values, isnull);

        if (HeapTupleIsHeapOnly(heapTuple)) {
            HeapTupleData rootTuple;
            OffsetNumber offnum = ItemPointerGetOffsetNumber(&heapTuple->t_self);
            if (offnum < FirstOffsetNumber || offnum > MaxHeapTuplesPerPage ||
                !OffsetNumberIsValid(root_offsets[offnum - 1])) {
                ereport(ERROR, (errcode(ERRCODE_DATA_CORRUPTED),
                                errmsg_internal("failed to find parent tuple for heap-only tuple at (%u,%u) in table "
                                                "\"%s\"",
                                                ItemPointerGetBlockNumber(&heapTuple->t_self), offnum,
                                                RelationGetRelationName(heaprel))));
            }

            rootTuple = *heapTuple;
            ItemPointerSetOffsetNumber(&rootTuple.t_self, root_offsets[offnum - 1]);
            bt_tuple_present_callback(state->rel, &rootTuple, values, isnull, true, state);
        } else {
            bt_tuple_present_callback(state->rel, heapTuple, values, isnull, true, state);
        }
    }

    heap_endscan(scan);
    ExecDropSingleTupleTableSlot(slot);
    FreeExecutorState(estate);

    /* These may have been pointing to the now-gone estate */
    indexinfo->ii_ExpressionsState = NIL;
    indexinfo->ii_PredicateState = NIL;
}

/*
 * Given a left-most block at some level, move right, verifying each page
 * individually (with more verification across pages for "readonly"
 * callers).  Caller should pass the true root page as the leftmost initially,
 * working their way down by passing what is returned for the last call here
 * until level 0 (leaf page level) was reached.
 *
 * Returns state for next call, if any.  This includes left-most block number
 * one level lower that should be passed on next level/call, which is set to
 * P_NONE on last call here (when leaf level is verified).  Level numbers
 * follow the nbtree convention: higher levels have higher numbers, because new
 * levels are added only due to a root page split.  Note that prior to the
 * first root page split, the root is also a leaf page, so there is always a
 * level 0 (leaf level), and it's always the last level processed.
 *
 * Note on memory management:  State's per-page context is reset here, between
 * each call to bt_target_page_check().
 */
static BtreeLevel bt_check_level_from_leftmost(BtreeCheckState *state, BtreeLevel level)
{
    /* State to establish early, concerning entire level */
    BTPageOpaqueInternal opaque;
    MemoryContext oldcontext;
    BtreeLevel nextleveldown;

    /* Variables for iterating across level using right links */
    BlockNumber leftcurrent = P_NONE;
    BlockNumber current = level.leftmost;

    /* Initialize return state */
    nextleveldown.leftmost = InvalidBlockNumber;
    nextleveldown.level = InvalidBtreeLevel;
    nextleveldown.istruerootlevel = false;

    /* Use page-level context for duration of this call */
    oldcontext = MemoryContextSwitchTo(state->targetcontext);

    elog(DEBUG1, "verifying level %u%s", level.level,
         level.istruerootlevel ? " (true root level)" : level.level == 0 ? " (leaf level)" : "");

    state->prevrightlink = InvalidBlockNumber;
    state->previncompletesplit = false;

    do {
        /* Don't rely on CHECK_FOR_INTERRUPTS() calls at lower level */
        CHECK_FOR_INTERRUPTS();

        /* Initialize state for this iteration */
        state->targetblock = current;
        state->target = palloc_btree_page(state, state->targetblock);
        state->targetlsn = PageGetLSN(state->target);

        opaque = BTPageGetOpaque(state->target);
        if (P_IGNORE(opaque)) {
            /*
             * Since there cannot be a concurrent VACUUM operation in readonly
             * mode, and since a page has no links within other pages
             * (siblings and parent) once it is marked fully deleted, it
             * should be impossible to land on a fully deleted page in
             * readonly mode. See bt_child_check() for further details.
             *
             * The bt_child_check() P_ISDELETED() check is repeated here so
             * that pages that are only reachable through sibling links get
             * checked.
             */
            if (state->readonly && P_ISDELETED(opaque)) {
                ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                                errmsg("downlink or sibling link points to deleted block in index \"%s\"",
                                       RelationGetRelationName(state->rel)),
                                errdetail_internal("Block=%u left block=%u left link from block=%u.", current,
                                                   leftcurrent, opaque->btpo_prev)));
            }

            if (P_RIGHTMOST(opaque)) {
                ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                                errmsg("block %u fell off the end of index \"%s\"", current,
                                       RelationGetRelationName(state->rel))));
            } else {
                ereport(DEBUG1, (errcode(ERRCODE_NO_DATA),
                                 errmsg_internal("block %u of index \"%s\" concurrently deleted", current,
                                                 RelationGetRelationName(state->rel))));
            }
            goto nextpage;
        } else if (nextleveldown.leftmost == InvalidBlockNumber) {
            /*
             * A concurrent page split could make the caller supplied leftmost
             * block no longer contain the leftmost page, or no longer be the
             * true root, but where that isn't possible due to heavyweight
             * locking, check that the first valid page meets caller's
             * expectations.
             */
            if (state->readonly) {
                if (!bt_leftmost_ignoring_half_dead(state, current, opaque)) {
                    ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                                    errmsg("block %u is not leftmost in index \"%s\"", current,
                                           RelationGetRelationName(state->rel))));
                }

                if (level.istruerootlevel && !P_ISROOT(opaque)) {
                    ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                                    errmsg("block %u is not true root in index \"%s\"", current,
                                           RelationGetRelationName(state->rel))));
                }
            }

            /*
             * Before beginning any non-trivial examination of level, prepare
             * state for next bt_check_level_from_leftmost() invocation for
             * the next level for the next level down (if any).
             *
             * There should be at least one non-ignorable page per level,
             * unless this is the leaf level, which is assumed by caller to be
             * final level.
             */
            if (!P_ISLEAF(opaque)) {
                IndexTuple itup;
                ItemId itemid;

                /* Internal page -- downlink gets leftmost on next level */
                itemid = PageGetItemIdCareful(state, state->targetblock, state->target, P_FIRSTDATAKEY(opaque));
                itup = (IndexTuple)PageGetItem(state->target, itemid);
                nextleveldown.leftmost = BTreeInnerTupleGetDownLink(itup);
                nextleveldown.level = opaque->btpo.level - 1;
            } else {
                /*
                 * Leaf page -- final level caller must process.
                 *
                 * Note that this could also be the root page, if there has
                 * been no root page split yet.
                 */
                nextleveldown.leftmost = P_NONE;
                nextleveldown.level = InvalidBtreeLevel;
            }

            /*
             * Finished setting up state for this call/level.  Control will
             * never end up back here in any future loop iteration for this
             * level.
             */
        }

        /*
         * Sibling links should be in mutual agreement.  There arises
         * leftcurrent == P_NONE && btpo_prev != P_NONE when the left sibling
         * of the parent's low-key downlink is half-dead.  (A half-dead page
         * has no downlink from its parent.)  Under heavyweight locking, the
         * last bt_leftmost_ignoring_half_dead() validated this btpo_prev.
         * Without heavyweight locking, validation of the P_NONE case remains
         * unimplemented.
         */
        if (opaque->btpo_prev != leftcurrent && leftcurrent != P_NONE) {
            bt_recheck_sibling_links(state, opaque->btpo_prev, leftcurrent);
        }

        /* Check level */
        if (level.level != opaque->btpo.level) {
            ereport(ERROR,
                    (errcode(ERRCODE_INDEX_CORRUPTED),
                     errmsg("leftmost down link for level points to block in index \"%s\" whose level is not one level "
                            "down",
                            RelationGetRelationName(state->rel)),
                     errdetail_internal("Block pointed to=%u expected level=%u level in pointed to block=%u.", current,
                                        level.level, opaque->btpo.level)));
        }

        /* Verify invariants for page */
        bt_target_page_check(state);

    nextpage:

        /* Try to detect circular links */
        if (current == leftcurrent || current == opaque->btpo_prev) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("circular link chain found in block %u of index \"%s\"", current,
                                   RelationGetRelationName(state->rel))));
        }

        leftcurrent = current;
        current = opaque->btpo_next;

        if (state->lowkey) {
            Assert(state->readonly);
            pfree(state->lowkey);
            state->lowkey = NULL;
        }

        /*
         * Copy current target high key as the low key of right sibling.
         * Allocate memory in upper level context, so it would be cleared
         * after reset of target context.
         *
         * We only need the low key in corner cases of checking child high
         * keys. We use high key only when incomplete split on the child level
         * falls to the boundary of pages on the target level.  See
         * bt_child_highkey_check() for details.  So, typically we won't end
         * up doing anything with low key, but it's simpler for general case
         * high key verification to always have it available.
         */
        if (state->readonly && !P_RIGHTMOST(opaque)) {
            IndexTuple itup;
            ItemId itemid;
            errno_t rc;

            itemid = PageGetItemIdCareful(state, state->targetblock, state->target, P_HIKEY);
            itup = (IndexTuple)PageGetItem(state->target, itemid);

            state->lowkey = (IndexTuple)MemoryContextAlloc(oldcontext, IndexTupleSize(itup));
            rc = memcpy_s(state->lowkey, IndexTupleSize(itup), itup, IndexTupleSize(itup));
            securec_check(rc, "\0", "\0");
        }

        /* Free page and associated memory for this iteration */
        MemoryContextReset(state->targetcontext);
    } while (current != P_NONE);

    if (state->lowkey) {
        Assert(state->readonly);
        pfree(state->lowkey);
        state->lowkey = NULL;
    }

    /* Don't change context for caller */
    MemoryContextSwitchTo(oldcontext);

    return nextleveldown;
}

/*
 * Check visibility of the table entry referenced by nbtree index.
 *
 * The HOT chain rooted at tid is followed, so an index entry whose root tuple
 * was HOT-updated still counts as visible when a later member of the chain is.
 */
static bool heap_entry_is_visible(BtreeCheckState *state, ItemPointer tid)
{
    ItemPointerData chain_tid = *tid;
    bool all_dead = false;

    return heap_hot_search(&chain_tid, state->heaprel, state->snapshot, &all_dead);
}

/*
 * Prepare an error message for unique constrain violation in
 * a btree index and report ERROR.
 */
static void bt_report_duplicate(BtreeCheckState *state, BtreeLastVisibleEntry *lVis, ItemPointer nexttid,
                                BlockNumber nblock, OffsetNumber noffset, int nposting)
{
    char *htid;
    char *nhtid;
    char *itid;
    char *nitid = (char *)"";
    char *pposting = (char *)"";
    char *pnposting = (char *)"";

    htid = psprintf("tid=(%u,%u)", ItemPointerGetBlockNumberNoCheck(lVis->tid),
                    ItemPointerGetOffsetNumberNoCheck(lVis->tid));
    nhtid =
        psprintf("tid=(%u,%u)", ItemPointerGetBlockNumberNoCheck(nexttid), ItemPointerGetOffsetNumberNoCheck(nexttid));
    itid = psprintf("tid=(%u,%u)", lVis->blkno, lVis->offset);

    if (nblock != lVis->blkno || noffset != lVis->offset) {
        nitid = psprintf(" tid=(%u,%u)", nblock, noffset);
    }

    if (lVis->postingIndex >= 0) {
        pposting = psprintf(" posting %u", lVis->postingIndex);
    }

    if (nposting >= 0) {
        pnposting = psprintf(" posting %u", nposting);
    }

    ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                    errmsg("index uniqueness is violated for index \"%s\"", RelationGetRelationName(state->rel)),
                    errdetail("Index %s%s and%s%s (point to heap %s and %s) page lsn=%X/%X.", itid, pposting, nitid,
                              pnposting, htid, nhtid, LSN_FORMAT_ARGS(state->targetlsn))));
}

/* Check if current nbtree leaf entry complies with UNIQUE constraint */
static void bt_entry_unique_check(BtreeCheckState *state, IndexTuple itup, BlockNumber targetblock,
                                  OffsetNumber offset, BtreeLastVisibleEntry *lVis)
{
    ItemPointer tid;
    bool has_visible_entry = false;

    Assert(targetblock != P_NONE);

    /*
     * Current tuple has posting list. Report duplicate if TID of any posting
     * list entry is visible and lVis->tid is valid.
     */
    if (btree_tuple_is_posting(itup)) {
        for (int i = 0; i < btree_tuple_get_nposting(itup); i++) {
            tid = btree_tuple_get_posting_n(itup, i);
            if (heap_entry_is_visible(state, tid)) {
                has_visible_entry = true;
                if (ItemPointerIsValid(lVis->tid)) {
                    bt_report_duplicate(state, lVis, tid, targetblock, offset, i);
                }

                /*
                 * Prevent double reporting unique constraint violation
                 * between the posting list entries of the first tuple on the
                 * page after cross-page check.
                 */
                if (lVis->blkno != targetblock && ItemPointerIsValid(lVis->tid)) {
                    return;
                }

                lVis->blkno = targetblock;
                lVis->offset = offset;
                lVis->postingIndex = i;
                lVis->tid = tid;
            }
        }
    } else {
        /*
         * Current tuple has no posting list. If TID is visible save info about
         * it for the next comparisons in the loop in bt_target_page_check().
         * Report duplicate if lVis->tid is already valid.
         */
        tid = btree_tuple_get_heap_tid(itup);
        if (heap_entry_is_visible(state, tid)) {
            has_visible_entry = true;
            if (ItemPointerIsValid(lVis->tid)) {
                bt_report_duplicate(state, lVis, tid, targetblock, offset, -1);
            }

            lVis->blkno = targetblock;
            lVis->offset = offset;
            lVis->tid = tid;
            lVis->postingIndex = -1;
        }
    }

    if (!has_visible_entry && lVis->blkno != InvalidBlockNumber && lVis->blkno != targetblock) {
        char *posting = (char *)"";

        if (lVis->postingIndex >= 0) {
            posting = psprintf(" posting %u", lVis->postingIndex);
        }
        ereport(DEBUG1,
                (errcode(ERRCODE_NO_DATA),
                 errmsg("index uniqueness can not be checked for index tid=(%u,%u) in index \"%s\"", targetblock,
                        offset, RelationGetRelationName(state->rel)),
                 errdetail("It doesn't have visible heap tids and key is equal to the tid=(%u,%u)%s (points to heap "
                           "tid=(%u,%u)).",
                           lVis->blkno, lVis->offset, posting, ItemPointerGetBlockNumberNoCheck(lVis->tid),
                           ItemPointerGetOffsetNumberNoCheck(lVis->tid)),
                 errhint("VACUUM the table and repeat the check.")));
    }
}

/*
 * Like P_LEFTMOST(start_opaque), but accept an arbitrarily-long chain of
 * half-dead, sibling-linked pages to the left.  If a half-dead page appears
 * under state->readonly, the database exited recovery between the first-stage
 * and second-stage WAL records of a deletion.
 */
static bool bt_leftmost_ignoring_half_dead(BtreeCheckState *state, BlockNumber start,
                                           BTPageOpaqueInternal start_opaque)
{
    BlockNumber reached = start_opaque->btpo_prev;
    BlockNumber reached_from = start;
    bool all_half_dead = true;

    /*
     * To handle the !readonly case, we'd need to accept BTP_DELETED pages and
     * potentially observe nbtree/README "Page deletion and backwards scans".
     */
    Assert(state->readonly);

    while (reached != P_NONE && all_half_dead) {
        Page page = palloc_btree_page(state, reached);
        BTPageOpaqueInternal reached_opaque = BTPageGetOpaque(page);

        CHECK_FOR_INTERRUPTS();

        /*
         * Try to detect btpo_prev circular links.  _bt_unlink_halfdead_page()
         * writes that side-links will continue to point to the siblings.
         * Check btpo_next for that property.
         */
        all_half_dead = P_ISHALFDEAD(reached_opaque) && reached != start && reached != reached_from &&
                        reached_opaque->btpo_next == reached_from;
        if (all_half_dead) {
            XLogRecPtr pagelsn = PageGetLSN(page);

            /* pagelsn should point to an XLOG_BTREE_MARK_PAGE_HALFDEAD */
            ereport(DEBUG1, (errcode(ERRCODE_NO_DATA),
                             errmsg_internal("harmless interrupted page deletion detected in index \"%s\"",
                                             RelationGetRelationName(state->rel)),
                             errdetail_internal("Block=%u right block=%u page lsn=%X/%X.", reached, reached_from,
                                                LSN_FORMAT_ARGS(pagelsn))));

            reached_from = reached;
            reached = reached_opaque->btpo_prev;
        }

        pfree(page);
    }

    return all_half_dead;
}

/*
 * Raise an error when target page's left link does not point back to the
 * previous target page, called leftcurrent here.  The leftcurrent page's
 * right link was followed to get to the current target page, and we expect
 * mutual agreement among leftcurrent and the current target page.  Make sure
 * that this condition has definitely been violated in the !readonly case,
 * where concurrent page splits are something that we need to deal with.
 *
 * Cross-page inconsistencies involving pages that don't agree about being
 * siblings are known to be a particularly good indicator of corruption
 * involving partial writes/lost updates.
 *
 * Note that this is the only place where amcheck will "couple" buffer locks
 * (and only for !readonly callers).  Control only reaches here with a
 * non-corrupt index when there is a concurrent page split at the instant
 * caller crossed over to target page from leftcurrent page.
 */
static void bt_recheck_sibling_links(BtreeCheckState *state, BlockNumber btpo_prev_from_target,
                                     BlockNumber leftcurrent)
{
    /* passing metapage to BTPageGetOpaque() would give irrelevant findings */
    Assert(leftcurrent != P_NONE);

    if (!state->readonly) {
        Buffer lbuf;
        Buffer newtargetbuf;
        Page page;
        BTPageOpaqueInternal opaque;
        BlockNumber newtargetblock;

        /* Couple locks in the usual order for nbtree:  Left to right */
        lbuf = ReadBufferExtended(state->rel, MAIN_FORKNUM, leftcurrent, RBM_NORMAL, state->checkstrategy);
        LockBuffer(lbuf, BT_READ);
        _bt_checkpage(state->rel, lbuf);
        page = BufferGetPage(lbuf);
        opaque = BTPageGetOpaque(page);
        if (P_ISDELETED(opaque)) {
            /*
             * Cannot reason about concurrently deleted page -- the left link
             * in the page to the right is expected to point to some other
             * page to the left (not leftcurrent page).
             *
             * Note that we deliberately don't give up with a half-dead page.
             */
            UnlockReleaseBuffer(lbuf);
            return;
        }

        newtargetblock = opaque->btpo_next;
        /* Avoid self-deadlock when newtargetblock == leftcurrent */
        if (newtargetblock != leftcurrent) {
            newtargetbuf =
                ReadBufferExtended(state->rel, MAIN_FORKNUM, newtargetblock, RBM_NORMAL, state->checkstrategy);
            LockBuffer(newtargetbuf, BT_READ);
            _bt_checkpage(state->rel, newtargetbuf);
            page = BufferGetPage(newtargetbuf);
            opaque = BTPageGetOpaque(page);
            /* btpo_prev_from_target may have changed; update it */
            btpo_prev_from_target = opaque->btpo_prev;
        } else {
            /*
             * leftcurrent right sibling points back to leftcurrent block.
             * Index is corrupt.  Easiest way to handle this is to pretend
             * that we actually read from a distinct page that has an invalid
             * block number in its btpo_prev.
             */
            newtargetbuf = InvalidBuffer;
            btpo_prev_from_target = InvalidBlockNumber;
        }

        /*
         * No need to check P_ISDELETED here, since new target block cannot be
         * marked deleted as long as we hold a lock on lbuf
         */
        if (BufferIsValid(newtargetbuf)) {
            UnlockReleaseBuffer(newtargetbuf);
        }
        UnlockReleaseBuffer(lbuf);

        if (btpo_prev_from_target == leftcurrent) {
            /* Report split in left sibling, not target (or new target) */
            ereport(DEBUG1, (errcode(ERRCODE_INTERNAL_ERROR),
                             errmsg_internal("harmless concurrent page split detected in index \"%s\"",
                                             RelationGetRelationName(state->rel)),
                             errdetail_internal("Block=%u new right sibling=%u original right sibling=%u.",
                                                leftcurrent, newtargetblock, state->targetblock)));
            return;
        }

        /*
         * Index is corrupt.  Make sure that we report correct target page.
         *
         * This could have changed in cases where there was a concurrent page
         * split, as well as index corruption (at least in theory).  Note that
         * btpo_prev_from_target was already updated above.
         */
        state->targetblock = newtargetblock;
    }

    ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                    errmsg("left link/right link pair in index \"%s\" not in agreement",
                           RelationGetRelationName(state->rel)),
                    errdetail_internal("Block=%u left block=%u left link from block=%u.", state->targetblock,
                                       leftcurrent, btpo_prev_from_target)));
}

/*
 * Function performs the following checks on target page, or pages ancillary to
 * target page:
 *
 * - That every "real" data item is less than or equal to the high key, which
 *	 is an upper bound on the items on the page.  Data items should be
 *	 strictly less than the high key when the page is an internal page.
 *
 * - That within the page, every data item is strictly less than the item
 *	 immediately to its right, if any (i.e., that the items are in order
 *	 within the page, so that the binary searches performed by index scans are
 *	 sane).
 *
 * - That the last data item stored on the page is strictly less than the
 *	 first data item on the page to the right (when such a first item is
 *	 available).
 *
 * - Various checks on the structure of tuples themselves.  For example, check
 *	 that non-pivot tuples have no truncated attributes.
 *
 * - For index with unique constraint make sure that only one of table entries
 *   for equal keys is visible.
 *
 * Furthermore, when state passed shows ShareLock held, function also checks:
 *
 * - That all child pages respect strict lower bound from parent's pivot
 *	 tuple.
 *
 * - That downlink to block was encountered in parent where that's expected.
 *
 * - That high keys of child pages matches corresponding pivot keys in parent.
 *
 * This is also where heapallindexed callers use their Bloom filter to
 * fingerprint IndexTuples for later heap scan verification.
 *
 * Note:  Memory allocated in this routine is expected to be released by caller
 * resetting state->targetcontext.
 */
static void bt_target_page_check(BtreeCheckState *state)
{
    OffsetNumber offset;
    OffsetNumber max;
    BTPageOpaqueInternal topaque;

    /* Last visible entry info for checking indexes with unique constraint */
    BtreeLastVisibleEntry lVis = {InvalidBlockNumber, InvalidOffsetNumber, -1, NULL};

    topaque = BTPageGetOpaque(state->target);
    max = PageGetMaxOffsetNumber(state->target);

    elog(DEBUG2, "verifying %u items on %s block %u", max, P_ISLEAF(topaque) ? "leaf" : "internal",
         state->targetblock);

    /*
     * Check the number of attributes in high key. Note, rightmost page
     * doesn't contain a high key, so nothing to check
     */
    if (!P_RIGHTMOST(topaque)) {
        ItemId itemid;
        IndexTuple itup;

        /* Verify line pointer before checking tuple */
        itemid = PageGetItemIdCareful(state, state->targetblock, state->target, P_HIKEY);
        if (!_bt_check_natts(state->rel, state->heapkeyspace, state->target, P_HIKEY)) {
            itup = (IndexTuple)PageGetItem(state->target, itemid);
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("wrong number of high key index tuple attributes in index \"%s\"",
                                   RelationGetRelationName(state->rel)),
                            errdetail_internal("Index block=%u natts=%u block type=%s page lsn=%X/%X.",
                                               state->targetblock, BTREE_TUPLE_GET_NUM_OF_ATTS(itup, state->rel),
                                               P_ISLEAF(topaque) ? "heap" : "index",
                                               LSN_FORMAT_ARGS(state->targetlsn))));
        }
    }

    /*
     * Loop over page items, starting from first non-highkey item, not high
     * key (if any).  Most tests are not performed for the "negative infinity"
     * real item (if any).
     */
    for (offset = P_FIRSTDATAKEY(topaque); offset <= max; offset = OffsetNumberNext(offset)) {
        ItemId itemid;
        IndexTuple itup;
        size_t tupsize;
        BTScanInsert skey;
        bool lowersizelimit;
        ItemPointer scantid;

        CHECK_FOR_INTERRUPTS();

        itemid = PageGetItemIdCareful(state, state->targetblock, state->target, offset);
        itup = (IndexTuple)PageGetItem(state->target, itemid);
        /*
         * lp_len should match the IndexTuple reported length exactly, since
         * lp_len is completely redundant in indexes, and both sources of
         * tuple length are MAXALIGN()'d.  nbtree does not use lp_len all that
         * frequently, and is surprisingly tolerant of corrupt lp_len fields.
         */
        tupsize = IndexTupleSize(itup);
        if (tupsize != ItemIdGetLength(itemid)) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("index tuple size does not equal lp_len in index \"%s\"",
                                   RelationGetRelationName(state->rel)),
                            errdetail_internal("Index tid=(%u,%u) tuple size=%zu lp_len=%u page lsn=%X/%X.",
                                               state->targetblock, offset, tupsize, ItemIdGetLength(itemid),
                                               LSN_FORMAT_ARGS(state->targetlsn)),
                            errhint("This could be a torn page problem.")));
        }

        /* Check the number of index tuple attributes */
        if (!_bt_check_natts(state->rel, state->heapkeyspace, state->target, offset)) {
            ItemPointer tid;
            char *itid;
            char *htid;

            itid = psprintf("(%u,%u)", state->targetblock, offset);
            tid = BTreeTupleGetPointsToTID(itup);
            htid = psprintf("(%u,%u)", ItemPointerGetBlockNumberNoCheck(tid), ItemPointerGetOffsetNumberNoCheck(tid));

            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("wrong number of index tuple attributes in index \"%s\"",
                                   RelationGetRelationName(state->rel)),
                            errdetail_internal("Index tid=%s natts=%u points to %s tid=%s page lsn=%X/%X.", itid,
                                               BTREE_TUPLE_GET_NUM_OF_ATTS(itup, state->rel),
                                               P_ISLEAF(topaque) ? "heap" : "index", htid,
                                               LSN_FORMAT_ARGS(state->targetlsn))));
        }

        /*
         * Don't try to generate scankey using "negative infinity" item on
         * internal pages. They are always truncated to zero attributes.
         */
        if (offset_is_negative_infinity(topaque, offset)) {
            /*
             * We don't call bt_child_check() for "negative infinity" items.
             * But if we're performing downlink connectivity check, we do it
             * for every item including "negative infinity" one.
             */
            if (!P_ISLEAF(topaque) && state->readonly) {
                bt_child_highkey_check(state, offset, NULL, topaque->btpo.level);
            }
            continue;
        }

        /*
         * Readonly callers may optionally verify that non-pivot tuples can
         * each be found by an independent search that starts from the root.
         * Note that we deliberately don't do individual searches for each
         * TID, since the posting list itself is validated by other checks.
         */
        if (state->rootdescend && P_ISLEAF(topaque) && !bt_rootdescend(state, itup)) {
            ItemPointer tid = BTreeTupleGetPointsToTID(itup);
            char *itid;
            char *htid;

            itid = psprintf("(%u,%u)", state->targetblock, offset);
            htid = psprintf("(%u,%u)", ItemPointerGetBlockNumber(tid), ItemPointerGetOffsetNumber(tid));

            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("could not find tuple using search from root page in index \"%s\"",
                                   RelationGetRelationName(state->rel)),
                            errdetail_internal("Index tid=%s points to heap tid=%s page lsn=%X/%X.", itid, htid,
                                               LSN_FORMAT_ARGS(state->targetlsn))));
        }

        /*
         * If tuple is a posting list tuple, make sure posting list TIDs are
         * in order
         */
        if (btree_tuple_is_posting(itup)) {
            ItemPointerData last;
            ItemPointer current;

            ItemPointerCopy(btree_tuple_get_heap_tid(itup), &last);

            for (int i = 1; i < btree_tuple_get_nposting(itup); i++) {
                current = btree_tuple_get_posting_n(itup, i);
                if (ItemPointerCompare(current, &last) <= 0) {
                    char *itid = psprintf("(%u,%u)", state->targetblock, offset);

                    ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                                    errmsg_internal("posting list contains misplaced TID in index \"%s\"",
                                                    RelationGetRelationName(state->rel)),
                                    errdetail_internal("Index tid=%s posting list offset=%d page lsn=%X/%X.", itid, i,
                                                       LSN_FORMAT_ARGS(state->targetlsn))));
                }

                ItemPointerCopy(current, &last);
            }
        }

        /* Build insertion scankey for current page offset */
        skey = bt_mkscankey_pivotsearch(state->rel, itup);

        /*
         * Make sure tuple size does not exceed the relevant BTREE_VERSION
         * specific limit.
         *
         * heapkeyspace indexes requisition a small amount of space from the
         * maximum item size in order to ensure that suffix truncation always
         * has enough space to add an explicit heap TID back to a tuple.  Since
         * the reclaimed space is reserved for that purpose, we must not
         * enforce the slightly lower limit when the extra space has been used
         * as intended.  Pivot tuples may only use the extra space for its
         * designated purpose, so enforce the lower limit for pivot tuples when
         * an explicit heap TID isn't actually present.
         */
        lowersizelimit = skey->heapkeyspace && (P_ISLEAF(topaque) || btree_tuple_get_heap_tid(itup) == NULL);
        if (tupsize >
            (lowersizelimit ? BTREE_MAX_ITEM_SIZE(state->target) : BTREE_MAX_ITEM_SIZE_NO_HEAP_TID(state->target))) {
            ItemPointer tid = BTreeTupleGetPointsToTID(itup);
            char *itid;
            char *htid;

            itid = psprintf("(%u,%u)", state->targetblock, offset);
            htid = psprintf("(%u,%u)", ItemPointerGetBlockNumberNoCheck(tid), ItemPointerGetOffsetNumberNoCheck(tid));

            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("index row size %zu exceeds maximum for index \"%s\"", tupsize,
                                   RelationGetRelationName(state->rel)),
                            errdetail_internal("Index tid=%s points to %s tid=%s page lsn=%X/%X.", itid,
                                               P_ISLEAF(topaque) ? "heap" : "index", htid,
                                               LSN_FORMAT_ARGS(state->targetlsn))));
        }

        /* Fingerprint leaf page tuples (those that point to the heap) */
        if (state->heapallindexed && P_ISLEAF(topaque) && !ItemIdIsDead(itemid)) {
            IndexTuple norm;

            if (btree_tuple_is_posting(itup)) {
                /* Fingerprint all elements as distinct "plain" tuples */
                for (int i = 0; i < btree_tuple_get_nposting(itup); i++) {
                    IndexTuple logtuple;

                    logtuple = bt_posting_plain_tuple(itup, i);
                    norm = bt_normalize_tuple(state, logtuple);
                    amcheck_bloom_add_element(state->filter, (unsigned char *)norm, IndexTupleSize(norm));
                    /* Be tidy */
                    if (norm != logtuple) {
                        pfree(norm);
                    }
                    pfree(logtuple);
                }
            } else {
                norm = bt_normalize_tuple(state, itup);
                amcheck_bloom_add_element(state->filter, (unsigned char *)norm, IndexTupleSize(norm));
                /* Be tidy */
                if (norm != itup) {
                    pfree(norm);
                }
            }
        }

        /*
         * * High key check *
         *
         * If there is a high key (if this is not the rightmost page on its
         * entire level), check that high key actually is upper bound on all
         * page items.  If this is a posting list tuple, we'll need to set
         * scantid to be highest TID in posting list.
         *
         * We prefer to check all items against high key rather than checking
         * just the last and trusting that the operator class obeys the
         * transitive law (which implies that all previous items also
         * respected the high key invariant if they pass the item order
         * check).
         *
         * On the leaf level, we check that the key is <= the highkey.
         * However, on non-leaf levels we check that the key is < the highkey,
         * because the high key is "just another separator" rather than a copy
         * of some existing key item; we expect it to be unique among all keys
         * on the same level.  (Suffix truncation will sometimes produce a
         * leaf highkey that is an untruncated copy of the lastleft item, but
         * never any other item, which necessitates weakening the leaf level
         * check to <=.)
         */
        scantid = skey->scantid;
        if (state->heapkeyspace && btree_tuple_is_posting(itup)) {
            skey->scantid = btree_tuple_get_max_heap_tid(itup);
        }

        if (!P_RIGHTMOST(topaque) && !(P_ISLEAF(topaque) ? invariant_leq_offset(state, skey, P_HIKEY)
                                                          : invariant_l_offset(state, skey, P_HIKEY))) {
            ItemPointer tid = BTreeTupleGetPointsToTID(itup);
            char *itid;
            char *htid;

            itid = psprintf("(%u,%u)", state->targetblock, offset);
            htid = psprintf("(%u,%u)", ItemPointerGetBlockNumberNoCheck(tid), ItemPointerGetOffsetNumberNoCheck(tid));

            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("high key invariant violated for index \"%s\"",
                                   RelationGetRelationName(state->rel)),
                            errdetail_internal("Index tid=%s points to %s tid=%s page lsn=%X/%X.", itid,
                                               P_ISLEAF(topaque) ? "heap" : "index", htid,
                                               LSN_FORMAT_ARGS(state->targetlsn))));
        }
        /* Reset, in case scantid was set to (itup) posting tuple's max TID */
        skey->scantid = scantid;

        /*
         * * Item order check *
         *
         * Check that items are stored on page in logical order, by checking
         * current item is strictly less than next item (if any).
         */
        if (OffsetNumberNext(offset) <= max && !invariant_l_offset(state, skey, OffsetNumberNext(offset))) {
            ItemPointer tid;
            char *itid;
            char *htid;
            char *nitid;
            char *nhtid;

            itid = psprintf("(%u,%u)", state->targetblock, offset);
            tid = BTreeTupleGetPointsToTID(itup);
            htid = psprintf("(%u,%u)", ItemPointerGetBlockNumberNoCheck(tid), ItemPointerGetOffsetNumberNoCheck(tid));
            nitid = psprintf("(%u,%u)", state->targetblock, OffsetNumberNext(offset));

            /* Reuse itup to get pointed-to heap location of second item */
            itemid = PageGetItemIdCareful(state, state->targetblock, state->target, OffsetNumberNext(offset));
            itup = (IndexTuple)PageGetItem(state->target, itemid);
            tid = BTreeTupleGetPointsToTID(itup);
            nhtid = psprintf("(%u,%u)", ItemPointerGetBlockNumberNoCheck(tid), ItemPointerGetOffsetNumberNoCheck(tid));

            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("item order invariant violated for index \"%s\"",
                                   RelationGetRelationName(state->rel)),
                            errdetail_internal("Lower index tid=%s (points to %s tid=%s) "
                                               "higher index tid=%s (points to %s tid=%s) "
                                               "page lsn=%X/%X.",
                                               itid, P_ISLEAF(topaque) ? "heap" : "index", htid, nitid,
                                               P_ISLEAF(topaque) ? "heap" : "index", nhtid,
                                               LSN_FORMAT_ARGS(state->targetlsn))));
        }

        /*
         * If the index is unique verify entries uniqueness by checking the
         * heap tuples visibility.
         */
        if (state->checkunique && state->indexinfo->ii_Unique && P_ISLEAF(topaque) && !skey->anynullkeys) {
            bt_entry_unique_check(state, itup, state->targetblock, offset, &lVis);
        }

        if (state->checkunique && state->indexinfo->ii_Unique && P_ISLEAF(topaque) && OffsetNumberNext(offset) <= max) {
            /* Save current scankey tid */
            scantid = skey->scantid;

            /*
             * Invalidate scankey tid to make _bt_compare compare only keys in
             * the item to report equality even if heap TIDs are different
             */
            skey->scantid = NULL;

            /*
             * If next key tuple is different, invalidate last visible entry
             * data (whole index tuple or last posting in index tuple). Key
             * containing null value does not violate unique constraint and
             * treated as different to any other key.
             */
            if (_bt_compare(state->rel, skey, state->target, OffsetNumberNext(offset)) != 0 || skey->anynullkeys) {
                lVis.blkno = InvalidBlockNumber;
                lVis.offset = InvalidOffsetNumber;
                lVis.postingIndex = -1;
                lVis.tid = NULL;
            }
            skey->scantid = scantid; /* Restore saved scan key state */
        }

        /*
         * * Last item check *
         *
         * Check last item against next/right page's first data item's when
         * last item on page is reached.  This additional check will detect
         * transposed pages iff the supposed right sibling page happens to
         * belong before target in the key space.  (Otherwise, a subsequent
         * heap verification will probably detect the problem.)
         *
         * This check is similar to the item order check that will have
         * already been performed for every other "real" item on target page
         * when last item is checked.  The difference is that the next item
         * (the item that is compared to target's last item) needs to come
         * from the next/sibling page.  There may not be such an item
         * available from sibling for various reasons, though (e.g., target is
         * the rightmost page on level).
         */
        if (offset == max) {
            BTScanInsert rightkey;

            /* first offset on a right index page (log only) */
            OffsetNumber rightfirstoffset = InvalidOffsetNumber;

            /* Get item in next/right page */
            rightkey = bt_right_page_check_scankey(state, &rightfirstoffset);
            if (rightkey && !invariant_g_offset(state, rightkey, max)) {
                /*
                 * As explained at length in bt_right_page_check_scankey(),
                 * there is a known !readonly race that could account for
                 * apparent violation of invariant, which we must check for
                 * before actually proceeding with raising error.  Our canary
                 * condition is that target page was deleted.
                 */
                if (!state->readonly) {
                    /* Get fresh copy of target page */
                    state->target = palloc_btree_page(state, state->targetblock);
                    /* Note that we deliberately do not update target LSN */
                    /*
                     * All !readonly checks now performed; just return
                     */
                    topaque = BTPageGetOpaque(state->target);
                    if (P_IGNORE(topaque)) {
                        return;
                    }
                }

                ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                                errmsg("cross page item order invariant violated for index \"%s\"",
                                       RelationGetRelationName(state->rel)),
                                errdetail_internal("Last item on page tid=(%u,%u) page lsn=%X/%X.", state->targetblock,
                                                   offset, LSN_FORMAT_ARGS(state->targetlsn))));
            }

            /*
             * If index has unique constraint make sure that no more than one
             * found equal items is visible.
             */
            if (state->checkunique && state->indexinfo->ii_Unique && rightkey && P_ISLEAF(topaque) &&
                !P_RIGHTMOST(topaque)) {
                BlockNumber rightblock_number = topaque->btpo_next;

                elog(DEBUG2, "check cross page unique condition");

                /*
                 * Make _bt_compare compare only index keys without heap TIDs.
                 * rightkey->scantid is modified destructively but it is ok
                 * for it is not used later.
                 */
                rightkey->scantid = NULL;

                /* The first key on the next page is the same */
                if (_bt_compare(state->rel, rightkey, state->target, max) == 0 && !rightkey->anynullkeys) {
                    Page rightpage;

                    elog(DEBUG2, "cross page equal keys");
                    rightpage = palloc_btree_page(state, rightblock_number);
                    topaque = BTPageGetOpaque(rightpage);
                    if (P_IGNORE(topaque)) {
                        pfree(rightpage);
                        break;
                    }

                    if (unlikely(!P_ISLEAF(topaque))) {
                        ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                                        errmsg("right block of leaf block is non-leaf for index \"%s\"",
                                               RelationGetRelationName(state->rel)),
                                        errdetail_internal("Block=%u page lsn=%X/%X.", state->targetblock,
                                                           LSN_FORMAT_ARGS(state->targetlsn))));
                    }

                    itemid = PageGetItemIdCareful(state, rightblock_number, rightpage, rightfirstoffset);
                    itup = (IndexTuple)PageGetItem(rightpage, itemid);

                    bt_entry_unique_check(state, itup, rightblock_number, rightfirstoffset, &lVis);

                    pfree(rightpage);
                }
            }
        }

        /*
         * * Downlink check *
         *
         * Additional check of child items iff this is an internal page and
         * caller holds a ShareLock.  This happens for every downlink (item)
         * in target excluding the negative-infinity downlink (again, this is
         * because it has no useful value to compare).
         */
        if (!P_ISLEAF(topaque) && state->readonly) {
            bt_child_check(state, skey, offset);
        }
    }

    /*
     * Special case bt_child_highkey_check() call
     *
     * We don't pass a real downlink, but we've to finish the level
     * processing. If condition is satisfied, we've already processed all the
     * downlinks from the target level.  But there still might be pages to the
     * right of the child page pointer to by our rightmost downlink.  And they
     * might have missing downlinks.  This final call checks for them.
     */
    if (!P_ISLEAF(topaque) && P_RIGHTMOST(topaque) && state->readonly) {
        bt_child_highkey_check(state, InvalidOffsetNumber, NULL, topaque->btpo.level);
    }
}

/*
 * Return a scankey for an item on page to right of current target (or the
 * first non-ignorable page), sufficient to check ordering invariant on last
 * item in current target page.  Returned scankey relies on local memory
 * allocated for the child page, which caller cannot pfree().  Caller's memory
 * context should be reset between calls here.
 *
 * This is the first data item, and so all adjacent items are checked against
 * their immediate sibling item (which may be on a sibling page, or even a
 * "cousin" page at parent boundaries where target's rightlink points to page
 * with different parent page).  If no such valid item is available, return
 * NULL instead.
 *
 * Note that !readonly callers must reverify that target page has not
 * been concurrently deleted.
 *
 * Save rightfirstoffset for detailed error message.
 */
static BTScanInsert bt_right_page_check_scankey(BtreeCheckState *state, OffsetNumber *rightfirstoffset)
{
    BTPageOpaqueInternal opaque;
    ItemId rightitem;
    IndexTuple firstitup;
    BlockNumber targetnext;
    Page rightpage;
    OffsetNumber nline;

    /* Determine target's next block number */
    /* If target is already rightmost, no right sibling; nothing to do here */
    opaque = BTPageGetOpaque(state->target);
    if (P_RIGHTMOST(opaque)) {
        return NULL;
    }

    /*
     * General notes on concurrent page splits and page deletion:
     *
     * Routines like _bt_search() don't require *any* page split interlock
     * when descending the tree, including something very light like a buffer
     * pin. That's why it's okay that we don't either.  This avoidance of any
     * need to "couple" buffer locks is the raison d' etre of the Lehman & Yao
     * algorithm, in fact.
     *
     * That leaves deletion.  A deleted page won't actually be recycled by
     * VACUUM early enough for us to fail to at least follow its right link
     * (or left link, or downlink) and find its sibling, because recycling
     * does not occur until no possible index scan could land on the page.
     * Index scans can follow links with nothing more than their snapshot as
     * an interlock and be sure of at least that much.
     *
     * Furthermore, it's okay if we follow a rightlink and find a half-dead or
     * dead (ignorable) page one or more times.  There will either be a
     * further right link to follow that leads to a live page before too long
     * (before passing by parent's rightmost child), or we will find the end
     * of the entire level instead (possible when parent page is itself the
     * rightmost on its level).
     */
    targetnext = opaque->btpo_next;
    for (;;) {
        CHECK_FOR_INTERRUPTS();

        rightpage = palloc_btree_page(state, targetnext);
        opaque = BTPageGetOpaque(rightpage);
        if (!P_IGNORE(opaque) || P_RIGHTMOST(opaque)) {
            break;
        }

        /*
         * We landed on a deleted or half-dead sibling page.  Step right until
         * we locate a live sibling page.  The level of a deleted page is not
         * reliable, so don't report it.
         */
        ereport(DEBUG2, (errcode(ERRCODE_NO_DATA),
                         errmsg_internal("sibling page in block %u of index \"%s\" was found deleted or half dead",
                                         targetnext, RelationGetRelationName(state->rel)),
                         errdetail_internal("Deleted page found when building scankey from right sibling.")));

        targetnext = opaque->btpo_next;

        /* Be slightly more pro-active in freeing this memory, just in case */
        pfree(rightpage);
    }

    /*
     * No ShareLock held case -- why it's safe to proceed.
     *
     * Problem:
     *
     * We must avoid false positive reports of corruption when caller treats
     * item returned here as an upper bound on target's last item.  In
     * general, false positives are disallowed.  Avoiding them here when
     * caller is !readonly is subtle.
     *
     * A concurrent page deletion by VACUUM of the target page can result in
     * the insertion of items on to this right sibling page that would
     * previously have been inserted on our target page.  There might have
     * been insertions that followed the target's downlink after it was made
     * to point to right sibling instead of target by page deletion's first
     * phase. The inserters insert items that would belong on target page.
     * This race is very tight, but it's possible.  This is our only problem.
     *
     * Solution:
     *
     * Caller knows that it should reverify that target is not ignorable
     * (half-dead or deleted) when cross-page sibling item comparison appears
     * to indicate corruption (invariant fails).  This detects the single race
     * condition that exists for caller.  This is correct because the
     * continued existence of target block as non-ignorable (not half-dead or
     * deleted) implies that target page was not merged into from the right by
     * deletion; the key space at or after target never moved left.
     */
    /*
     * Get first data item, if any
     */
    nline = PageGetMaxOffsetNumber(rightpage);
    if (P_ISLEAF(opaque) && nline >= P_FIRSTDATAKEY(opaque)) {
        /* Return first data item (if any) */
        rightitem = PageGetItemIdCareful(state, targetnext, rightpage, P_FIRSTDATAKEY(opaque));
        *rightfirstoffset = P_FIRSTDATAKEY(opaque);
    } else if (!P_ISLEAF(opaque) && nline >= OffsetNumberNext(P_FIRSTDATAKEY(opaque))) {
        /*
         * Return first item after the internal page's "negative infinity"
         * item
         */
        rightitem = PageGetItemIdCareful(state, targetnext, rightpage, OffsetNumberNext(P_FIRSTDATAKEY(opaque)));
    } else {
        /*
         * No first item.  Page is probably empty leaf page, but it's also
         * possible that it's an internal page with only a negative infinity
         * item.
         */
        ereport(DEBUG2, (errcode(ERRCODE_NO_DATA),
                         errmsg_internal("%s block %u of index \"%s\" has no first data item",
                                         P_ISLEAF(opaque) ? "leaf" : "internal", targetnext,
                                         RelationGetRelationName(state->rel))));
        return NULL;
    }

    /*
     * Return first real item scankey.  Note that this relies on right page
     * memory remaining allocated.
     */
    firstitup = (IndexTuple)PageGetItem(rightpage, rightitem);
    return bt_mkscankey_pivotsearch(state->rel, firstitup);
}

/*
 * Check if two tuples are binary identical except the block number.  So,
 * this function is capable to compare pivot keys on different levels.
 */
static bool bt_pivot_tuple_identical(bool heapkeyspace, IndexTuple itup1, IndexTuple itup2)
{
    if (IndexTupleSize(itup1) != IndexTupleSize(itup2)) {
        return false;
    }

    if (heapkeyspace) {
        /*
         * Offset number will contain important information in heapkeyspace
         * indexes: the number of attributes left in the pivot tuple following
         * suffix truncation.  Don't skip over it (compare it too).
         */
        if (memcmp(&itup1->t_tid.ip_posid, &itup2->t_tid.ip_posid,
                   IndexTupleSize(itup1) - offsetof(ItemPointerData, ip_posid)) != 0) {
            return false;
        }
    } else {
        /*
         * Cannot rely on offset number field having consistent value across
         * levels on !heapkeyspace indexes.  Compare contents of tuple
         * starting from just after item pointer (i.e. after block number and
         * offset number).
         */
        if (memcmp(&itup1->t_info, &itup2->t_info, IndexTupleSize(itup1) - offsetof(IndexTupleData, t_info)) != 0) {
            return false;
        }
    }

    return true;
}

/* ---
 * Check high keys on the child level.  Traverse rightlinks from previous
 * downlink to the current one.  Check that there are no intermediate pages
 * with missing downlinks.
 *
 * If 'loaded_child' is given, it's assumed to be the page pointed to by the
 * downlink referenced by 'downlinkoffnum' of the target page.
 *
 * Basically this function is called for each target downlink and checks two
 * invariants:
 *
 * 1) You can reach the next child from previous one via rightlinks;
 * 2) Each child high key have matching pivot key on target level.
 *
 * Consider the sample tree picture.
 *
 *               1
 *           /       \
 *        2     <->     3
 *      /   \        /     \
 *    4  <>  5  <> 6 <> 7 <> 8
 *
 * This function will be called for blocks 4, 5, 6 and 8.  Consider what is
 * happening for each function call.
 *
 * - The function call for block 4 initializes data structure and matches high
 *   key of block 4 to downlink's pivot key of block 2.
 * - The high key of block 5 is matched to the high key of block 2.
 * - The block 6 has an incomplete split flag set, so its high key isn't
 *   matched to anything.
 * - The function call for block 8 checks that block 8 can be found while
 *   following rightlinks from block 6.  The high key of block 7 will be
 *   matched to downlink's pivot key in block 3.
 *
 * There is also final call of this function, which checks that there is no
 * missing downlinks for children to the right of the child referenced by
 * rightmost downlink in target level.
 */
static void bt_child_highkey_check(BtreeCheckState *state, OffsetNumber target_downlinkoffnum, Page loaded_child,
                                   uint32 target_level)
{
    BlockNumber blkno = state->prevrightlink;
    Page page;
    BTPageOpaqueInternal opaque;
    bool rightsplit = state->previncompletesplit;
    bool first = true;
    ItemId itemid;
    IndexTuple itup;
    BlockNumber downlink;

    if (OffsetNumberIsValid(target_downlinkoffnum)) {
        itemid = PageGetItemIdCareful(state, state->targetblock, state->target, target_downlinkoffnum);
        itup = (IndexTuple)PageGetItem(state->target, itemid);
        downlink = BTreeInnerTupleGetDownLink(itup);
    } else {
        downlink = P_NONE;
    }

    /*
     * If no previous rightlink is memorized for current level just below
     * target page's level, we are about to start from the leftmost page. We
     * can't follow rightlinks from previous page, because there is no
     * previous page.  But we still can match high key.
     *
     * So we initialize variables for the loop above like there is previous
     * page referencing current child.  Also we imply previous page to not
     * have incomplete split flag, that would make us require downlink for
     * current child.  That's correct, because leftmost page on the level
     * should always have parent downlink.
     */
    if (!BlockNumberIsValid(blkno)) {
        blkno = downlink;
        rightsplit = false;
    }

    /* Move to the right on the child level */
    while (true) {
        /*
         * Did we traverse the whole tree level and this is check for pages to
         * the right of rightmost downlink?
         */
        if (blkno == P_NONE && downlink == P_NONE) {
            state->prevrightlink = InvalidBlockNumber;
            state->previncompletesplit = false;
            return;
        }

        /* Did we traverse the whole tree level and don't find next downlink? */
        if (blkno == P_NONE) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("can't traverse from downlink %u to downlink %u of index \"%s\"",
                                   state->prevrightlink, downlink, RelationGetRelationName(state->rel))));
        }

        /* Load page contents */
        if (blkno == downlink && loaded_child) {
            page = loaded_child;
        } else {
            page = palloc_btree_page(state, blkno);
        }

        /* The first page we visit at the level should be leftmost */
        opaque = BTPageGetOpaque(page);
        if (first && !BlockNumberIsValid(state->prevrightlink) &&
            !bt_leftmost_ignoring_half_dead(state, blkno, opaque)) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("the first child of leftmost target page is not leftmost of its level in index "
                                   "\"%s\"",
                                   RelationGetRelationName(state->rel)),
                            errdetail_internal("Target block=%u child block=%u target page lsn=%X/%X.",
                                               state->targetblock, blkno, LSN_FORMAT_ARGS(state->targetlsn))));
        }

        /* Do level sanity check (level is meaningless on deleted pages) */
        if (!P_ISDELETED(opaque) && opaque->btpo.level != target_level - 1) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("block found while following rightlinks from child of index \"%s\" has invalid "
                                   "level",
                                   RelationGetRelationName(state->rel)),
                            errdetail_internal("Block pointed to=%u expected level=%u level in pointed to block=%u.",
                                               blkno, target_level - 1, opaque->btpo.level)));
        }

        /* Try to detect circular links */
        if ((!first && blkno == state->prevrightlink) || blkno == opaque->btpo_prev) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("circular link chain found in block %u of index \"%s\"", blkno,
                                   RelationGetRelationName(state->rel))));
        }

        if (blkno != downlink && !P_IGNORE(opaque)) {
            /* blkno probably has missing parent downlink */
            bt_downlink_missing_check(state, rightsplit, blkno, page);
        }

        /*
         * If we visit page with high key, check that it is equal to the
         * target key next to corresponding downlink.
         */
        rightsplit = P_INCOMPLETE_SPLIT(opaque);
        if (!rightsplit && !P_RIGHTMOST(opaque)) {
            BTPageOpaqueInternal topaque;
            IndexTuple highkey;
            OffsetNumber pivotkey_offset;

            /* Get high key */
            itemid = PageGetItemIdCareful(state, blkno, page, P_HIKEY);
            highkey = (IndexTuple)PageGetItem(page, itemid);

            /*
             * There might be two situations when we examine high key.  If
             * current child page is referenced by given target downlink, we
             * should look to the next offset number for matching key from
             * target page.
             *
             * Alternatively, we're following rightlinks somewhere in the
             * middle between page referenced by previous target's downlink
             * and the page referenced by current target's downlink.  If
             * current child page hasn't incomplete split flag set, then its
             * high key should match to the target's key of current offset
             * number. This happens when a previous call here (to
             * bt_child_highkey_check()) found an incomplete split, and we
             * reach a right sibling page without a downlink -- the right
             * sibling page's high key still needs to be matched to a
             * separator key on the parent/target level.
             *
             * Don't apply OffsetNumberNext() to target_downlinkoffnum when we
             * already had to step right on the child level. Our traversal of
             * the child level must try to move in perfect lockstep behind (to
             * the left of) the target/parent level traversal.
             */
            if (blkno == downlink) {
                pivotkey_offset = OffsetNumberNext(target_downlinkoffnum);
            } else {
                pivotkey_offset = target_downlinkoffnum;
            }

            topaque = BTPageGetOpaque(state->target);
            if (!offset_is_negative_infinity(topaque, pivotkey_offset)) {
                /*
                 * If we're looking for the next pivot tuple in target page,
                 * but there is no more pivot tuples, then we should match to
                 * high key instead.
                 */
                if (pivotkey_offset > PageGetMaxOffsetNumber(state->target)) {
                    if (P_RIGHTMOST(topaque)) {
                        ereport(ERROR,
                                (errcode(ERRCODE_INDEX_CORRUPTED),
                                 errmsg("child high key is greater than rightmost pivot key on target level in index "
                                        "\"%s\"",
                                        RelationGetRelationName(state->rel)),
                                 errdetail_internal("Target block=%u child block=%u target page lsn=%X/%X.",
                                                    state->targetblock, blkno, LSN_FORMAT_ARGS(state->targetlsn))));
                    }
                    pivotkey_offset = P_HIKEY;
                }
                itemid = PageGetItemIdCareful(state, state->targetblock, state->target, pivotkey_offset);
                itup = (IndexTuple)PageGetItem(state->target, itemid);
            } else {
                /*
                 * We cannot try to match child's high key to a negative
                 * infinity key in target, since there is nothing to compare.
                 * However, it's still possible to match child's high key
                 * outside of target page.  The reason why we're are is that
                 * bt_child_highkey_check() was previously called for the
                 * cousin page of 'loaded_child', which is incomplete split.
                 * So, now we traverse to the right of that cousin page and
                 * current child level page under consideration still belongs
                 * to the subtree of target's left sibling.  Thus, we need to
                 * match child's high key to it's left uncle page high key.
                 * Thankfully we saved it, it's called a "low key" of target
                 * page.
                 */
                if (!state->lowkey) {
                    ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                                    errmsg("can't find left sibling high key in index \"%s\"",
                                           RelationGetRelationName(state->rel)),
                                    errdetail_internal("Target block=%u child block=%u target page lsn=%X/%X.",
                                                       state->targetblock, blkno, LSN_FORMAT_ARGS(state->targetlsn))));
                }
                itup = state->lowkey;
            }

            if (!bt_pivot_tuple_identical(state->heapkeyspace, highkey, itup)) {
                ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                                errmsg("mismatch between parent key and child high key in index \"%s\"",
                                       RelationGetRelationName(state->rel)),
                                errdetail_internal("Target block=%u child block=%u target page lsn=%X/%X.",
                                                   state->targetblock, blkno, LSN_FORMAT_ARGS(state->targetlsn))));
            }
        }

        /* Exit if we already found next downlink */
        if (blkno == downlink) {
            state->prevrightlink = opaque->btpo_next;
            state->previncompletesplit = rightsplit;
            return;
        }

        /* Traverse to the next page using rightlink */
        blkno = opaque->btpo_next;

        /* Free page contents if it's allocated by us */
        if (page != loaded_child) {
            pfree(page);
        }
        first = false;
    }
}

/*
 * Checks one of target's downlink against its child page.
 *
 * Conceptually, the target page continues to be what is checked here.  The
 * target block is still blamed in the event of finding an invariant violation.
 * The downlink insertion into the target is probably where any problem raised
 * here arises, and there is no such thing as a parent link, so doing the
 * verification this way around is much more practical.
 *
 * This function visits child page and it's sequentially called for each
 * downlink of target page.  Assuming this we also check downlink connectivity
 * here in order to save child page visits.
 */
static void bt_child_check(BtreeCheckState *state, BTScanInsert targetkey, OffsetNumber downlinkoffnum)
{
    ItemId itemid;
    IndexTuple itup;
    BlockNumber childblock;
    OffsetNumber offset;
    OffsetNumber maxoffset;
    Page child;
    BTPageOpaqueInternal copaque;
    BTPageOpaqueInternal topaque;

    itemid = PageGetItemIdCareful(state, state->targetblock, state->target, downlinkoffnum);
    itup = (IndexTuple)PageGetItem(state->target, itemid);
    childblock = BTreeInnerTupleGetDownLink(itup);

    /*
     * Caller must have ShareLock on target relation, because of
     * considerations around page deletion by VACUUM.
     *
     * NB: In general, page deletion deletes the right sibling's downlink, not
     * the downlink of the page being deleted; the deleted page's downlink is
     * reused for its sibling.  The key space is thereby consolidated between
     * the deleted page and its right sibling.  (We cannot delete a parent
     * page's rightmost child unless it is the last child page, and we intend
     * to also delete the parent itself.)
     *
     * If this verification happened without a ShareLock, a concurrent page
     * deletion of the child's left sibling followed by an insertion into the
     * newly expanded key space of the child could make the stale downlink we
     * followed cease to be a lower bound, giving a false positive.
     */
    Assert(state->readonly);

    /*
     * Verify child page has the downlink key from target page (its parent) as
     * a lower bound; downlink must be strictly less than all keys on the
     * page.
     *
     * Check all items, rather than checking just the first and trusting that
     * the operator class obeys the transitive law.
     */
    topaque = BTPageGetOpaque(state->target);
    child = palloc_btree_page(state, childblock);
    copaque = BTPageGetOpaque(child);
    maxoffset = PageGetMaxOffsetNumber(child);

    /*
     * Since we've already loaded the child block, combine this check with
     * check for downlink connectivity.
     */
    bt_child_highkey_check(state, downlinkoffnum, child, topaque->btpo.level);

    /*
     * Since there cannot be a concurrent VACUUM operation in readonly mode,
     * and since a page has no links within other pages (siblings and parent)
     * once it is marked fully deleted, it should be impossible to land on a
     * fully deleted page.
     *
     * We go ahead with our checks if the child page is half-dead.  It's safe
     * to do so because we do not test the child's high key, so it does not
     * matter that the original high key will have been replaced by a dummy
     * truncated high key within _bt_mark_page_halfdead().  All other page
     * items are left intact on a half-dead page, so there is still something
     * to test.
     */
    if (P_ISDELETED(copaque)) {
        ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                        errmsg("downlink to deleted page found in index \"%s\"", RelationGetRelationName(state->rel)),
                        errdetail_internal("Parent block=%u child block=%u parent page lsn=%X/%X.", state->targetblock,
                                           childblock, LSN_FORMAT_ARGS(state->targetlsn))));
    }

    for (offset = P_FIRSTDATAKEY(copaque); offset <= maxoffset; offset = OffsetNumberNext(offset)) {
        /*
         * Skip comparison of target page key against "negative infinity"
         * item, if any.  Checking it would indicate that it's not a strict
         * lower bound, but that's only because of the hard-coding for
         * negative infinity items within _bt_compare().
         *
         * Negative infinity items can be thought of as a strict lower bound
         * that works transitively, with the last non-negative-infinity pivot
         * followed during a descent from the root as its "true" strict lower
         * bound.  See also: bt_rootdescend(), which can even detect
         * transitive inconsistencies on cousin leaf pages.
         */
        if (offset_is_negative_infinity(copaque, offset)) {
            continue;
        }

        if (!invariant_l_nontarget_offset(state, targetkey, childblock, child, offset)) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("down-link lower bound invariant violated for index \"%s\"",
                                   RelationGetRelationName(state->rel)),
                            errdetail_internal("Parent block=%u child index tid=(%u,%u) parent page lsn=%X/%X.",
                                               state->targetblock, childblock, offset,
                                               LSN_FORMAT_ARGS(state->targetlsn))));
        }
    }

    pfree(child);
}

/*
 * Checks if page is missing a downlink that it should have.
 *
 * A page that lacks a downlink/parent may indicate corruption.  However, we
 * must account for the fact that a missing downlink can occasionally be
 * encountered in a non-corrupt index.  This can be due to an interrupted page
 * split, or an interrupted multi-level page deletion (i.e. there was a hard
 * crash or an error during a page split, or while VACUUM was deleting a
 * multi-level chain of pages).
 *
 * Note that this can only be called in readonly mode, so there is no need to
 * be concerned about concurrent page splits or page deletions.
 */
static void bt_downlink_missing_check(BtreeCheckState *state, bool rightsplit, BlockNumber blkno, Page page)
{
    BTPageOpaqueInternal opaque = BTPageGetOpaque(page);
    ItemId itemid;
    IndexTuple itup;
    Page child;
    BTPageOpaqueInternal copaque;
    uint32 level;
    BlockNumber childblk;
    XLogRecPtr pagelsn;

    Assert(state->readonly);
    Assert(!P_IGNORE(opaque));

    /* No next level up with downlinks to fingerprint from the true root */
    if (P_ISROOT(opaque)) {
        return;
    }

    pagelsn = PageGetLSN(page);

    /*
     * Incomplete (interrupted) page splits can account for the lack of a
     * downlink.  Some inserting transaction should eventually complete the
     * page split in passing, when it notices that the left sibling page is
     * P_INCOMPLETE_SPLIT().
     *
     * In general, VACUUM is not prepared for there to be no downlink to a
     * page that it deletes.  This is the main reason why the lack of a
     * downlink can be reported as corruption here.
     */
    if (rightsplit) {
        ereport(DEBUG1, (errcode(ERRCODE_NO_DATA),
                         errmsg_internal("harmless interrupted page split detected in index \"%s\"",
                                         RelationGetRelationName(state->rel)),
                         errdetail_internal("Block=%u level=%u left sibling=%u page lsn=%X/%X.", blkno,
                                            opaque->btpo.level, opaque->btpo_prev, LSN_FORMAT_ARGS(pagelsn))));
        return;
    }

    /*
     * Page under check is probably the "top parent" of a multi-level page
     * deletion.  We'll need to descend the subtree to make sure that
     * descendant pages are consistent with that, though.
     *
     * If the page (which must be non-ignorable) is a leaf page, then clearly
     * it can't be the top parent.  The lack of a downlink is probably a
     * symptom of a broad problem that could just as easily cause
     * inconsistencies anywhere else.
     */
    if (P_ISLEAF(opaque)) {
        ereport(ERROR,
                (errcode(ERRCODE_INDEX_CORRUPTED),
                 errmsg("leaf index block lacks downlink in index \"%s\"", RelationGetRelationName(state->rel)),
                 errdetail_internal("Block=%u page lsn=%X/%X.", blkno, LSN_FORMAT_ARGS(pagelsn))));
    }

    /* Descend from the given page, which is an internal page */
    elog(DEBUG1, "checking for interrupted multi-level deletion due to missing downlink in index \"%s\"",
         RelationGetRelationName(state->rel));

    level = opaque->btpo.level;
    itemid = PageGetItemIdCareful(state, blkno, page, P_FIRSTDATAKEY(opaque));
    itup = (IndexTuple)PageGetItem(page, itemid);
    childblk = BTreeInnerTupleGetDownLink(itup);
    for (;;) {
        CHECK_FOR_INTERRUPTS();

        child = palloc_btree_page(state, childblk);
        copaque = BTPageGetOpaque(child);
        if (P_ISLEAF(copaque)) {
            break;
        }

        /* Do an extra sanity check in passing on internal pages */
        if (copaque->btpo.level != level - 1) {
            ereport(ERROR,
                    (errcode(ERRCODE_INDEX_CORRUPTED),
                     errmsg_internal("downlink points to block in index \"%s\" whose level is not one level down",
                                     RelationGetRelationName(state->rel)),
                     errdetail_internal("Top parent/under check block=%u block pointed to=%u expected level=%u level "
                                        "in pointed to block=%u.",
                                        blkno, childblk, level - 1, copaque->btpo.level)));
        }

        level = copaque->btpo.level;
        itemid = PageGetItemIdCareful(state, childblk, child, P_FIRSTDATAKEY(copaque));
        itup = (IndexTuple)PageGetItem(child, itemid);
        childblk = BTreeInnerTupleGetDownLink(itup);
        /* Be slightly more pro-active in freeing this memory, just in case */
        pfree(child);
    }

    /*
     * Since there cannot be a concurrent VACUUM operation in readonly mode,
     * and since a page has no links within other pages (siblings and parent)
     * once it is marked fully deleted, it should be impossible to land on a
     * fully deleted page.  See bt_child_check() for further details.
     *
     * If this error is raised, it might be due to a previous multi-level page
     * deletion that failed to realize that it wasn't yet safe to mark the
     * leaf page as fully dead.  A "dangling downlink" will still remain when
     * this happens.  The fact that the dangling downlink's page (the leaf's
     * parent/ancestor page) lacked a downlink is incidental.
     */
    if (P_ISDELETED(copaque)) {
        ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                        errmsg_internal("downlink to deleted leaf page found in index \"%s\"",
                                        RelationGetRelationName(state->rel)),
                        errdetail_internal("Top parent/target block=%u leaf block=%u top parent/under check lsn=%X/%X.",
                                           blkno, childblk, LSN_FORMAT_ARGS(pagelsn))));
    }

    /*
     * Iff leaf page is half-dead, its high key top parent link should point
     * to what VACUUM considered to be the top parent page at the instant it
     * was interrupted.  Provided the high key link actually points to the
     * page under check, the missing downlink we detected is consistent with
     * there having been an interrupted multi-level page deletion.  This means
     * that the subtree with the page under check at its root (a page deletion
     * chain) is in a consistent state, enabling VACUUM to resume deleting the
     * entire chain the next time it encounters the half-dead leaf page.
     */
    if (P_ISHALFDEAD(copaque) && !P_RIGHTMOST(copaque)) {
        itemid = PageGetItemIdCareful(state, childblk, child, P_HIKEY);
        itup = (IndexTuple)PageGetItem(child, itemid);
        if (btree_tuple_get_top_parent(itup) == blkno) {
            return;
        }
    }

    ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                    errmsg("internal index block lacks downlink in index \"%s\"", RelationGetRelationName(state->rel)),
                    errdetail_internal("Block=%u level=%u page lsn=%X/%X.", blkno, opaque->btpo.level,
                                       LSN_FORMAT_ARGS(pagelsn))));
}

/*
 * Per-tuple callback from the heap scan, used to determine if index has
 * all the entries that definitely should have been observed in leaf pages of
 * the target index (that is, all IndexTuples that were fingerprinted by our
 * Bloom filter).  All heapallindexed checks occur here.
 *
 * The redundancy between an index and the table it indexes provides a good
 * opportunity to detect corruption, especially corruption within the table.
 * The high level principle behind the verification performed here is that any
 * IndexTuple that should be in an index following a fresh CREATE INDEX (based
 * on the same index definition) should also have been in the original,
 * existing index, which should have used exactly the same representation.
 *
 * Since the overall structure of the index has already been verified, the most
 * likely explanation for error here is a corrupt heap page (could be logical
 * or physical corruption).  Index corruption may still be detected here,
 * though.  Only readonly callers will have verified that left links and right
 * links are in agreement, and so it's possible that a leaf page transposition
 * within index is actually the source of corruption detected here (for
 * !readonly callers).  The !readonly ERROR message raised here includes a HINT
 * about retrying with readonly verification, just in case it's a cross-page
 * invariant issue, though that isn't particularly likely.
 */
static void bt_tuple_present_callback(Relation index, HeapTuple htup, Datum *values, const bool *isnull,
                                      bool tupleIsAlive, void *checkstate)
{
    BtreeCheckState *state = (BtreeCheckState *)checkstate;
    IndexTuple itup;
    IndexTuple norm;

    Assert(state->heapallindexed);

    /* Generate a normalized index tuple for fingerprinting */
    itup = index_form_tuple(RelationGetDescr(index), values, isnull);
    itup->t_tid = htup->t_self;
    /* Probe Bloom filter -- tuple should be present */
    norm = bt_normalize_tuple(state, itup);
    if (amcheck_bloom_lacks_element(state->filter, (unsigned char *)norm, IndexTupleSize(norm))) {
        ereport(ERROR,
                (errcode(ERRCODE_DATA_CORRUPTED),
                 errmsg("heap tuple (%u,%u) from table \"%s\" lacks matching index tuple within index \"%s\"",
                        ItemPointerGetBlockNumber(&(itup->t_tid)), ItemPointerGetOffsetNumber(&(itup->t_tid)),
                        RelationGetRelationName(state->heaprel), RelationGetRelationName(state->rel)),
                 !state->readonly
                     ? errhint("Retrying verification using the function bt_index_parent_check() might provide a more "
                               "specific error.")
                     : 0));
    }

    state->heaptuplespresent++;
    pfree(itup);
    /* Cannot leak memory here */
    if (norm != itup) {
        pfree(norm);
    }
}

/*
 * Normalize an index tuple for fingerprinting.
 *
 * In general, index tuple formation is assumed to be deterministic by
 * heapallindexed verification, and IndexTuples are assumed immutable.  While
 * the LP_DEAD bit is mutable in leaf pages, that's ItemId metadata, which is
 * not fingerprinted.  Normalization is required to compensate for corner
 * cases where the determinism assumption doesn't quite work.
 *
 * There is currently one such case: index_form_tuple() does not try to hide
 * the source TOAST state of input datums.  The executor applies TOAST
 * compression for heap tuples based on different criteria to the compression
 * applied within btinsert()'s call to index_form_tuple(): it sometimes
 * compresses more aggressively, resulting in compressed heap tuple datums but
 * uncompressed corresponding index tuple datums.  A subsequent heapallindexed
 * verification will get a logically equivalent though bitwise unequal tuple
 * from index_form_tuple().  False positive heapallindexed corruption reports
 * could occur without normalizing away the inconsistency.
 *
 * Returned tuple is often caller's own original tuple.  Otherwise, it is a
 * new representation of caller's original index tuple, palloc()'d in caller's
 * memory context.
 *
 * Note: This routine is not concerned with distinctions about the
 * representation of tuples beyond those that might break heapallindexed
 * verification.  In particular, it won't try to normalize opclass-equal
 * datums with potentially distinct representations (e.g., btree/numeric_ops
 * index datums will not get their display scale normalized-away here).
 * Caller does normalization for non-pivot tuples that have a posting list,
 * since dummy CREATE INDEX callback code generates new tuples with the same
 * normalized representation.
 */
static IndexTuple bt_normalize_tuple(BtreeCheckState *state, IndexTuple itup)
{
    TupleDesc tupleDescriptor = RelationGetDescr(state->rel);
    Datum normalized[INDEX_MAX_KEYS];
    bool isnull[INDEX_MAX_KEYS];
    bool need_free[INDEX_MAX_KEYS];
    bool formnewtup = false;
    IndexTuple reformed;
    int i;

    /* Caller should only pass "logical" non-pivot tuples here */
    Assert(!btree_tuple_is_posting(itup) && !btree_tuple_is_pivot(itup));

    /* Easy case: It's immediately clear that tuple has no varlena datums */
    if (!IndexTupleHasVarwidths(itup)) {
        return itup;
    }

    for (i = 0; i < tupleDescriptor->natts; i++) {
        Form_pg_attribute att;

        att = TupleDescAttr(tupleDescriptor, i);

        /* Assume untoasted/already normalized datum initially */
        need_free[i] = false;
        normalized[i] = index_getattr(itup, att->attnum, tupleDescriptor, &isnull[i]);
        if (att->attbyval || att->attlen != -1 || isnull[i]) {
            continue;
        }

        /*
         * Callers always pass a tuple that could safely be inserted into the
         * index without further processing, so an external varlena header
         * should never be encountered here
         */
        if (VARATT_IS_EXTERNAL(DatumGetPointer(normalized[i]))) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("external varlena datum in tuple that references heap row (%u,%u) in index \"%s\"",
                                   ItemPointerGetBlockNumber(&(itup->t_tid)),
                                   ItemPointerGetOffsetNumber(&(itup->t_tid)), RelationGetRelationName(state->rel))));
        } else if (!VARATT_IS_COMPRESSED(DatumGetPointer(normalized[i])) &&
                 VARSIZE(DatumGetPointer(normalized[i])) > TOAST_INDEX_TARGET &&
                 (att->attstorage == 'x' || att->attstorage == 'm')) {
            /*
             * This value will be compressed by index_form_tuple() with the
             * current storage settings.  We may be here because this tuple
             * was formed with different storage settings.  So, force forming.
             */
            formnewtup = true;
        } else if (VARATT_IS_COMPRESSED(DatumGetPointer(normalized[i]))) {
            formnewtup = true;
            normalized[i] = PointerGetDatum(PG_DETOAST_DATUM(normalized[i]));
            need_free[i] = true;
        } else if (VARATT_CAN_MAKE_SHORT(DatumGetPointer(normalized[i]))) {
            /*
             * Short tuples may have 1B or 4B header. Convert 4B header of
             * short tuples to 1B
             */
            Size len = VARATT_CONVERTED_SHORT_SIZE(DatumGetPointer(normalized[i]));
            char *data = (char *)palloc(len);
            errno_t rc;

            SET_VARSIZE_SHORT(data, len);
            rc = memcpy_s(data + 1, len - 1, VARDATA(DatumGetPointer(normalized[i])), len - 1);
            securec_check(rc, "\0", "\0");

            formnewtup = true;
            normalized[i] = PointerGetDatum(data);
            need_free[i] = true;
        }
    }

    /*
     * Easier case: Tuple has varlena datums, none of which are compressed or
     * short with 4B header
     */
    if (!formnewtup) {
        return itup;
    }

    /*
     * Hard case: Tuple had compressed varlena datums that necessitate
     * creating normalized version of the tuple from uncompressed input datums
     * (normalized input datums).  This is rather naive, but shouldn't be
     * necessary too often.
     *
     * In the heap, tuples may contain short varlena datums with both 1B
     * header and 4B headers.  But the corresponding index tuple should always
     * have such varlena's with 1B headers.  So, if there is a short varlena
     * with 4B header, we need to convert it for fingerprinting.
     *
     * Note that we rely on deterministic index_form_tuple() TOAST compression
     * of normalized input.
     */
    reformed = index_form_tuple(tupleDescriptor, normalized, isnull);
    reformed->t_tid = itup->t_tid;

    /* Cannot leak memory here */
    for (i = 0; i < tupleDescriptor->natts; i++) {
        if (need_free[i]) {
            pfree(DatumGetPointer(normalized[i]));
        }
    }

    return reformed;
}

/*
 * Produce palloc()'d "plain" tuple for nth posting list entry/TID.
 *
 * In general, deduplication is not supposed to change the logical contents of
 * an index.  Multiple index tuples are merged together into one equivalent
 * posting list index tuple when convenient.
 *
 * heapallindexed verification must normalize-away this variation in
 * representation by converting posting list tuples into two or more "plain"
 * tuples.  Each tuple must be fingerprinted separately -- there must be one
 * tuple for each corresponding Bloom filter probe during the heap scan.
 *
 * Note: Caller still needs to call bt_normalize_tuple() with returned tuple.
 */
static inline IndexTuple bt_posting_plain_tuple(IndexTuple itup, int n)
{
    Assert(btree_tuple_is_posting(itup));

    /* Returns non-posting-list tuple */
    return btree_dedup_form_posting(itup, btree_tuple_get_posting_n(itup, n), 1);
}

/*
 * Search for itup in index, starting from fast root page.  itup must be a
 * non-pivot tuple.  This is only supported with heapkeyspace indexes, since
 * we rely on having fully unique keys to find a match with only a single
 * visit to a leaf page, barring an interrupted page split, where we may have
 * to move right.  (A concurrent page split is impossible because caller must
 * be readonly caller.)
 *
 * This routine can detect very subtle transitive consistency issues across
 * more than one level of the tree.  Leaf pages all have a high key (even the
 * rightmost page has a conceptual positive infinity high key), but not a low
 * key.  Their downlink in parent is a lower bound, which along with the high
 * key is almost enough to detect every possible inconsistency.  A downlink
 * separator key value won't always be available from parent, though, because
 * the first items of internal pages are negative infinity items, truncated
 * down to zero attributes during internal page splits.  Starting a search
 * from the root for every existing leaf tuple detects small inconsistencies
 * in upper levels of the tree that cannot be detected any other way.
 */
static bool bt_rootdescend(BtreeCheckState *state, IndexTuple itup)
{
    BTScanInsert key;
    BTStack stack;
    Buffer lbuf = InvalidBuffer;
    bool exists;

    key = _bt_mkscankey(state->rel, itup);
    Assert(key->heapkeyspace && key->scantid != NULL);

    /*
     * Search from root.
     *
     * Ideally, we would arrange to only move right within _bt_search() when
     * an interrupted page split is detected (i.e. when the incomplete split
     * bit is found to be set), but for now we accept the possibility that
     * that could conceal an inconsistency.
     */
    Assert(state->readonly && state->rootdescend);
    exists = false;
    stack = _bt_search(state->rel, key, &lbuf, BT_READ);

    if (BufferIsValid(lbuf)) {
        BTCheckElement element = {};
        Page page;

        element.itup = itup;
        element.itemsz = MAXALIGN(IndexTupleSize(itup));
        element.itup_key = key;
        element.posting_off = 0;
        element.bounds_valid = false;
        element.buffer = lbuf;

        /* Get matching tuple on leaf page */
        _bt_binsrch_insert(state->rel, &element);
        /* Compare first >= matching item on leaf page, if any */
        /* Should match on first heap TID when tuple has a posting list */
        page = BufferGetPage(lbuf);
        if (element.offset <= PageGetMaxOffsetNumber(page) && element.posting_off <= 0 &&
            _bt_compare(state->rel, key, page, element.offset) == 0) {
            exists = true;
        }
        _bt_relbuf(state->rel, lbuf);
    }

    _bt_freestack(stack);
    pfree(key);

    return exists;
}

/*
 * Is particular offset within page (whose special state is passed by caller)
 * the page negative-infinity item?
 *
 * As noted in comments above _bt_compare(), there is special handling of the
 * first data item as a "negative infinity" item.  The hard-coding within
 * _bt_compare() makes comparing this item for the purposes of verification
 * pointless at best, since the IndexTuple only contains a valid TID (a
 * reference TID to child page).
 */
static inline bool offset_is_negative_infinity(BTPageOpaqueInternal opaque, OffsetNumber offset)
{
    /*
     * For internal pages only, the first item after high key, if any, is
     * negative infinity item.  Internal pages always have a negative infinity
     * item, whereas leaf pages never have one.  This implies that negative
     * infinity item is either first or second line item, or there is none
     * within page.
     *
     * Negative infinity items are a special case among pivot tuples.  They
     * always have zero attributes, while all other pivot tuples always have
     * nkeyatts attributes.
     *
     * Right-most pages don't have a high key, but could be said to
     * conceptually have a "positive infinity" high key.  Thus, there is a
     * symmetry between down link items in parent pages, and high keys in
     * children.  Together, they represent the part of the key space that
     * belongs to each page in the index.
     */
    return !P_ISLEAF(opaque) && offset == P_FIRSTDATAKEY(opaque);
}

/*
 * Does the invariant hold that the key is strictly less than a given upper
 * bound offset item?
 *
 * Verifies line pointer on behalf of caller.
 *
 * If this function returns false, convention is that caller throws error due
 * to corruption.
 */
static inline bool invariant_l_offset(BtreeCheckState *state, BTScanInsert key, OffsetNumber upperbound)
{
    ItemId itemid;
    int32 cmp;

    Assert(!key->nextkey && key->pivotsearch);

    /* Verify line pointer before checking tuple */
    itemid = PageGetItemIdCareful(state, state->targetblock, state->target, upperbound);
    /* !heapkeyspace indexes may legally have equal sibling tuples */
    if (!key->heapkeyspace) {
        return invariant_leq_offset(state, key, upperbound);
    }

    /*
     * _bt_compare() is capable of determining that a scankey with a
     * filled-out attribute is greater than pivot tuples where the comparison
     * is resolved at a truncated attribute (value of attribute in pivot is
     * minus infinity).  However, it is not capable of determining that a
     * scankey is _less than_ a tuple on the basis of a comparison resolved at
     * _scankey_ minus infinity attribute.  Complete an extra step to simulate
     * having minus infinity values for omitted scankey attribute(s).
     */
    cmp = _bt_compare(state->rel, key, state->target, upperbound);
    if (cmp == 0) {
        BTPageOpaqueInternal topaque;
        IndexTuple ritup;
        int uppnkeyatts;
        ItemPointer rheaptid;
        bool nonpivot;

        ritup = (IndexTuple)PageGetItem(state->target, itemid);
        topaque = BTPageGetOpaque(state->target);
        nonpivot = P_ISLEAF(topaque) && upperbound >= P_FIRSTDATAKEY(topaque);

        /* Get number of keys + heap TID for item to the right */
        uppnkeyatts = BTreeTupleGetNKeyAtts(ritup, state->rel);
        rheaptid = BTreeTupleGetHeapTIDCareful(state, ritup, nonpivot);

        /* Heap TID is tiebreaker key attribute */
        if (key->keysz == uppnkeyatts) {
            return key->scantid == NULL && rheaptid != NULL;
        }

        return key->keysz < uppnkeyatts;
    }

    return cmp < 0;
}

/*
 * Does the invariant hold that the key is less than or equal to a given upper
 * bound offset item?
 *
 * Caller should have verified that upperbound's line pointer is consistent
 * using PageGetItemIdCareful() call.
 *
 * If this function returns false, convention is that caller throws error due
 * to corruption.
 */
static inline bool invariant_leq_offset(BtreeCheckState *state, BTScanInsert key, OffsetNumber upperbound)
{
    int32 cmp;

    Assert(!key->nextkey && key->pivotsearch);

    cmp = _bt_compare(state->rel, key, state->target, upperbound);

    return cmp <= 0;
}

/*
 * Does the invariant hold that the key is strictly greater than a given lower
 * bound offset item?
 *
 * Caller should have verified that lowerbound's line pointer is consistent
 * using PageGetItemIdCareful() call.
 *
 * If this function returns false, convention is that caller throws error due
 * to corruption.
 */
static inline bool invariant_g_offset(BtreeCheckState *state, BTScanInsert key, OffsetNumber lowerbound)
{
    int32 cmp;

    Assert(!key->nextkey && key->pivotsearch);

    cmp = _bt_compare(state->rel, key, state->target, lowerbound);

    /* !heapkeyspace indexes may legally have equal sibling tuples */
    if (!key->heapkeyspace) {
        return cmp >= 0;
    }

    /*
     * No need to consider the possibility that scankey has attributes that we
     * need to force to be interpreted as negative infinity.  _bt_compare() is
     * able to determine that scankey is greater than negative infinity.  The
     * distinction between "==" and "<" isn't interesting here, since
     * corruption is indicated either way.
     */
    return cmp > 0;
}

/*
 * Does the invariant hold that the key is strictly less than a given upper
 * bound offset item, with the offset relating to a caller-supplied page that
 * is not the current target page?
 *
 * Caller's non-target page is a child page of the target, checked as part of
 * checking a property of the target page (i.e. the key comes from the
 * target).  Verifies line pointer on behalf of caller.
 *
 * If this function returns false, convention is that caller throws error due
 * to corruption.
 */
static inline bool invariant_l_nontarget_offset(BtreeCheckState *state, BTScanInsert key,
                                                BlockNumber nontargetblock, Page nontarget,
                                                OffsetNumber upperbound)
{
    ItemId itemid;
    int32 cmp;

    Assert(!key->nextkey && key->pivotsearch);

    /* Verify line pointer before checking tuple */
    itemid = PageGetItemIdCareful(state, nontargetblock, nontarget, upperbound);
    cmp = _bt_compare(state->rel, key, nontarget, upperbound);

    /* !heapkeyspace indexes may legally have equal sibling tuples */
    if (!key->heapkeyspace) {
        return cmp <= 0;
    }

    /* See invariant_l_offset() for an explanation of this extra step */
    if (cmp == 0) {
        IndexTuple child;
        int uppnkeyatts;
        ItemPointer childheaptid;
        BTPageOpaqueInternal copaque;
        bool nonpivot;

        child = (IndexTuple)PageGetItem(nontarget, itemid);
        copaque = BTPageGetOpaque(nontarget);
        nonpivot = P_ISLEAF(copaque) && upperbound >= P_FIRSTDATAKEY(copaque);

        /* Get number of keys + heap TID for child/non-target item */
        uppnkeyatts = BTreeTupleGetNKeyAtts(child, state->rel);
        childheaptid = BTreeTupleGetHeapTIDCareful(state, child, nonpivot);

        /* Heap TID is tiebreaker key attribute */
        if (key->keysz == uppnkeyatts) {
            return key->scantid == NULL && childheaptid != NULL;
        }

        return key->keysz < uppnkeyatts;
    }

    return cmp < 0;
}

/*
 * Given a block number of a B-Tree page, return page in palloc()'d memory.
 * While at it, perform some basic checks of the page.
 *
 * There is never an attempt to get a consistent view of multiple pages using
 * multiple concurrent buffer locks; in general, we only acquire a single pin
 * and buffer lock at a time, which is often all that the nbtree code requires.
 * (Actually, bt_recheck_sibling_links couples buffer locks, which is the only
 * exception to this general rule.)
 *
 * Operating on a copy of the page is useful because it prevents control
 * getting stuck in an uninterruptible state when an underlying operator class
 * misbehaves.
 */
static Page palloc_btree_page(BtreeCheckState *state, BlockNumber blocknum)
{
    Buffer buffer;
    Page page;
    BTPageOpaqueInternal opaque;
    OffsetNumber maxoffset;
    errno_t rc;

    page = (Page)palloc(BLCKSZ);

    /*
     * We copy the page into local storage to avoid holding pin on the buffer
     * longer than we must.
     */
    buffer = ReadBufferExtended(state->rel, MAIN_FORKNUM, blocknum, RBM_NORMAL, state->checkstrategy);
    LockBuffer(buffer, BT_READ);

    /*
     * Perform the same basic sanity checking that nbtree itself performs for
     * every page:
     */
    _bt_checkpage(state->rel, buffer);

    /* Only use copy of page in palloc()'d memory */
    rc = memcpy_s(page, BLCKSZ, BufferGetPage(buffer), BLCKSZ);
    securec_check(rc, "\0", "\0");
    UnlockReleaseBuffer(buffer);

    opaque = BTPageGetOpaque(page);
    if (P_ISMETA(opaque) && blocknum != BTREE_METAPAGE) {
        ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED), errmsg("invalid meta page found at block %u in index \"%s\"",
                                                                 blocknum, RelationGetRelationName(state->rel))));
    }

    /* Check page from block that ought to be meta page */
    if (blocknum == BTREE_METAPAGE) {
        BTMetaPageData *metad = BTPageGetMeta(page);
        if (!P_ISMETA(opaque) || metad->btm_magic != BTREE_MAGIC) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("index \"%s\" meta page is corrupt", RelationGetRelationName(state->rel))));
        }

        if (metad->btm_version < BTREE_MIN_VERSION || metad->btm_version > BTREE_VERSION) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg("version mismatch in index \"%s\": file version %d, "
                                   "current version %d, minimum supported version %d",
                                   RelationGetRelationName(state->rel), metad->btm_version, BTREE_VERSION,
                                   BTREE_MIN_VERSION)));
        }

        /* Finished with metapage checks */
        return page;
    }

    /*
     * Deleted pages type pun the level field with the 32-bit xact, so they
     * have no sane "level" field, but all other pages have a valid value.
     */
    if (!P_ISDELETED(opaque)) {
        /* Okay, no reason not to trust btpo.level field from page */

        if (P_ISLEAF(opaque) && opaque->btpo.level != 0) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg_internal("invalid leaf page level %u for block %u in index \"%s\"",
                                            opaque->btpo.level, blocknum, RelationGetRelationName(state->rel))));
        }

        if (!P_ISLEAF(opaque) && opaque->btpo.level == 0) {
            ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                            errmsg_internal("invalid internal page level 0 for block %u in index \"%s\"", blocknum,
                                            RelationGetRelationName(state->rel))));
        }
    }

    /*
     * Sanity checks for number of items on page.
     *
     * As noted at the beginning of _bt_binsrch(), an internal page must have
     * children, since there must always be a negative infinity downlink
     * (there may also be a highkey).  In the case of non-rightmost leaf
     * pages, there must be at least a highkey.  The exceptions are deleted
     * pages, which contain no items.
     *
     * This is correct when pages are half-dead, since internal pages are
     * never half-dead, and leaf pages must have a high key when half-dead
     * (the rightmost page can never be deleted).  It's also correct with
     * fully deleted pages: _bt_unlink_halfdead_page() doesn't change anything
     * about the target page other than setting the page as fully dead, and
     * setting its xact field.  In particular, it doesn't change the sibling
     * links in the deletion target itself, since they're required when index
     * scans land on the deletion target, and then need to move right (or need
     * to move left, in the case of backward index scans).
     */
    maxoffset = PageGetMaxOffsetNumber(page);
    if (maxoffset > MaxIndexTuplesPerPage) {
        ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                        errmsg("Number of items on block %u of index \"%s\" exceeds MaxIndexTuplesPerPage (%u)",
                               blocknum, RelationGetRelationName(state->rel), (uint32)MaxIndexTuplesPerPage)));
    }

    if (!P_ISLEAF(opaque) && !P_ISDELETED(opaque) && maxoffset < P_FIRSTDATAKEY(opaque)) {
        ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                        errmsg("internal block %u in index \"%s\" lacks high key and/or at least one downlink",
                               blocknum, RelationGetRelationName(state->rel))));
    }

    if (P_ISLEAF(opaque) && !P_ISDELETED(opaque) && !P_RIGHTMOST(opaque) && maxoffset < P_HIKEY) {
        ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                        errmsg("non-rightmost leaf block %u in index \"%s\" lacks high key item", blocknum,
                               RelationGetRelationName(state->rel))));
    }

    /*
     * In general, internal pages are never marked half-dead.  This state is
     * treated as corruption by VACUUM, so do the same here.  See _bt_pagedel()
     * for full details.
     */
    if (!P_ISLEAF(opaque) && P_ISHALFDEAD(opaque)) {
        ereport(ERROR,
                (errcode(ERRCODE_INDEX_CORRUPTED),
                 errmsg("internal page block %u in index \"%s\" is half-dead", blocknum,
                        RelationGetRelationName(state->rel)),
                 errhint("This can be caused by an interrupted VACUUM in version 9.3 or older, before upgrade. Please "
                         "REINDEX it.")));
    }

    /*
     * Check that internal pages have no garbage items, and that no page has
     * an invalid combination of deletion-related page level flags
     */
    if (!P_ISLEAF(opaque) && P_HAS_GARBAGE(opaque)) {
        ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                        errmsg_internal("internal page block %u in index \"%s\" has garbage items", blocknum,
                                        RelationGetRelationName(state->rel))));
    }

    if (P_ISDELETED(opaque) && P_ISHALFDEAD(opaque)) {
        ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                        errmsg_internal("deleted page block %u in index \"%s\" is half-dead", blocknum,
                                        RelationGetRelationName(state->rel))));
    }

    return page;
}

/*
 * _bt_mkscankey() wrapper that automatically prevents insertion scankey from
 * being considered greater than the pivot tuple that its values originated
 * from (or some other identical pivot tuple) in the common case where there
 * are truncated/minus infinity attributes.  Without this extra step, there
 * are forms of corruption that amcheck could theoretically fail to report.
 *
 * For example, invariant_g_offset() might miss a cross-page invariant failure
 * on an internal level if the scankey built from the first item on the
 * target's right sibling page happened to be equal to (not greater than) the
 * last item on target page.  The !pivotsearch tiebreaker in _bt_compare()
 * might otherwise cause amcheck to assume (rather than actually verify) that
 * the scankey is greater.
 */
static inline BTScanInsert bt_mkscankey_pivotsearch(Relation rel, IndexTuple itup)
{
    BTScanInsert skey;

    skey = _bt_mkscankey(rel, itup);
    skey->pivotsearch = true;

    return skey;
}

/*
 * PageGetItemId() wrapper that validates returned line pointer.
 *
 * Buffer page/page item access macros generally trust that line pointers are
 * not corrupt, which might cause problems for verification itself.  For
 * example, there is no bounds checking in PageGetItem().  Passing it a
 * corrupt line pointer can cause it to return a tuple/pointer that is unsafe
 * to dereference.
 *
 * Validating line pointers before tuples avoids undefined behavior and
 * assertion failures with corrupt indexes, making the verification process
 * more robust and predictable.
 */
static ItemId PageGetItemIdCareful(BtreeCheckState *state, BlockNumber block, Page page, OffsetNumber offset)
{
    ItemId itemid = PageGetItemId(page, offset);
    if ((Size)ItemIdGetOffset(itemid) + ItemIdGetLength(itemid) > BLCKSZ - MAXALIGN(sizeof(BTPageOpaqueData))) {
        ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                        errmsg("line pointer points past end of tuple space in index \"%s\"",
                               RelationGetRelationName(state->rel)),
                        errdetail_internal("Index tid=(%u,%u) lp_off=%u, lp_len=%u lp_flags=%u.", block, offset,
                                           ItemIdGetOffset(itemid), ItemIdGetLength(itemid),
                                           ItemIdGetFlags(itemid))));
    }

    /*
     * Verify that line pointer isn't LP_REDIRECT or LP_UNUSED, since nbtree
     * never uses either.  Verify that line pointer has storage, too, since
     * even LP_DEAD items should within nbtree.
     */
    if (ItemIdIsRedirected(itemid) || !ItemIdIsUsed(itemid) || ItemIdGetLength(itemid) == 0) {
        ereport(ERROR, (errcode(ERRCODE_INDEX_CORRUPTED),
                        errmsg("invalid line pointer storage in index \"%s\"", RelationGetRelationName(state->rel)),
                        errdetail_internal("Index tid=(%u,%u) lp_off=%u, lp_len=%u lp_flags=%u.", block, offset,
                                           ItemIdGetOffset(itemid), ItemIdGetLength(itemid),
                                           ItemIdGetFlags(itemid))));
    }

    return itemid;
}

/*
 * btree_tuple_get_heap_tid() wrapper that enforces that a heap TID is present
 * in cases where that is mandatory (i.e. for non-pivot tuples)
 */
static inline ItemPointer BTreeTupleGetHeapTIDCareful(BtreeCheckState *state, IndexTuple itup, bool nonpivot)
{
    ItemPointer htid;

    /*
     * Caller determines whether this is supposed to be a pivot or non-pivot
     * tuple using page type and item offset number.  Verify that tuple
     * metadata agrees with this.
     */
    Assert(state->heapkeyspace);
    if (btree_tuple_is_pivot(itup) && nonpivot) {
        ereport(ERROR,
                (errcode(ERRCODE_INDEX_CORRUPTED),
                 errmsg_internal("block %u or its right sibling block or child block in index \"%s\" has unexpected "
                                 "pivot tuple",
                                 state->targetblock, RelationGetRelationName(state->rel))));
    }

    if (!btree_tuple_is_pivot(itup) && !nonpivot) {
        ereport(ERROR,
                (errcode(ERRCODE_INDEX_CORRUPTED),
                 errmsg_internal("block %u or its right sibling block or child block in index \"%s\" has unexpected "
                                 "non-pivot tuple",
                                 state->targetblock, RelationGetRelationName(state->rel))));
    }

    htid = btree_tuple_get_heap_tid(itup);
    if (nonpivot && (htid == NULL || !ItemPointerIsValid(htid))) {
        ereport(ERROR,
                (errcode(ERRCODE_INDEX_CORRUPTED),
                 errmsg("block %u or its right sibling block or child block in index \"%s\" contains non-pivot tuple "
                        "that lacks a heap TID",
                        state->targetblock, RelationGetRelationName(state->rel))));
    }

    return htid;
}

/*
 * Return the "pointed to" TID for itup, which is used to generate a
 * descriptive error message.  itup must be a "data item" tuple (it wouldn't
 * make much sense to call here with a high key tuple, since there won't be a
 * valid downlink/block number to display).
 *
 * Returns either a heap TID (which will be the first heap TID in posting list
 * if itup is posting list tuple), or a TID that contains downlink block
 * number, plus some encoded metadata (e.g., the number of attributes present
 * in itup).
 */
static inline ItemPointer BTreeTupleGetPointsToTID(IndexTuple itup)
{
    /*
     * Rely on the assumption that !heapkeyspace internal page data items will
     * correctly return TID with downlink here -- btree_tuple_get_heap_tid()
     * won't recognize it as a pivot tuple, but everything still works out
     * because the t_tid field is still returned
     */
    if (!btree_tuple_is_pivot(itup)) {
        return btree_tuple_get_heap_tid(itup);
    }

    /* Pivot tuple returns TID with downlink block (heapkeyspace variant) */
    return &itup->t_tid;
}
