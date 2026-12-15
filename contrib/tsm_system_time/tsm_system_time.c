/*-------------------------------------------------------------------------
 *
 * tsm_system_time.c
 *	  support routines for SYSTEM_TIME tablesample method
 *
 * The desire here is to produce a random sample with as many rows as possible
 * in no more than the specified amount of time.  We use a block-sampling
 * approach.  To ensure that the whole relation will be visited if necessary,
 * we start at a randomly chosen block and then advance with a stride that
 * is randomly chosen but is relatively prime to the relation's nblocks.
 *
 * Because of the time dependence, this method is necessarily unrepeatable.
 * However, we do what we can to reduce surprising behavior by selecting
 * the sampling pattern just once per query, much as in tsm_system_rows.
 *
 * Portions Copyright (c) 1996-2024, PostgreSQL Global Development Group
 * Portions Copyright (c) 1994, Regents of the University of California
 *
 * IDENTIFICATION
 *	  contrib/tsm_system_time/tsm_system_time.c
 *
 *-------------------------------------------------------------------------
 */

#include "postgres.h"

#include <math.h>

#include "access/relscan.h"
#ifdef TSM_OPENGAUSS
/* openGauss adapter for the PostgreSQL 17 sampling callbacks.
 * This is private plugin ABI, not a kernel TABLESAMPLE API.
 */
#ifndef TSM_OPENGAUSS_COMPAT_H
#define TSM_OPENGAUSS_COMPAT_H
#include "knl/knl_variable.h"
#include "nodes/relation.h"
#include "optimizer/clauses.h"
#include "optimizer/cost.h"
#include "access/datavec/pg_prng.h"
/* PG17 sampling.c uses these exact PRNG operations. */
static inline void sampler_random_init_state(uint32 seed, pg_prng_state *state)
{
    pg_prng_seed(state, (uint64) seed);
}
static inline double sampler_random_fract(pg_prng_state *state)
{
    double result;
    do { result = pg_prng_double(state); } while (result == 0.0);
    return result;
}
#include "portability/instr_time.h"

typedef struct SampleScanState {
    void *tsm_state;
    int64 donetuples;
    bool use_pagemode;
} SampleScanState;

typedef struct TsmRoutine {
    List *parameterTypes;
    bool repeatable_across_queries;
    bool repeatable_across_scans;
    void (*SampleScanGetSampleSize)(PlannerInfo *, RelOptInfo *, List *, BlockNumber *, double *);
    void (*InitSampleScan)(SampleScanState *, int);
    void (*BeginSampleScan)(SampleScanState *, Datum *, int, uint32);
    BlockNumber (*NextSampleBlock)(SampleScanState *, BlockNumber);
    OffsetNumber (*NextSampleTuple)(SampleScanState *, BlockNumber, OffsetNumber);
    void (*EndSampleScan)(SampleScanState *);
} TsmRoutine;
#endif
#else
#include "access/tsmapi.h"
#endif
#include "catalog/pg_type.h"
#include "miscadmin.h"
#ifndef TSM_OPENGAUSS
#include "optimizer/optimizer.h"
#include "utils/sampling.h"
#endif
#include "utils/spccache.h"

PG_MODULE_MAGIC;

PG_FUNCTION_INFO_V1(tsm_system_time_handler);
#ifdef TSM_OPENGAUSS
extern "C" Datum tsm_system_time_handler(PG_FUNCTION_ARGS);
#endif


/* Private state */
typedef struct
{
	uint32		seed;			/* random seed */
	double		millis;			/* time limit for sampling */
	instr_time	start_time;		/* scan start time */
	OffsetNumber lt;			/* last tuple returned from current block */
	BlockNumber doneblocks;		/* number of already-scanned blocks */
	BlockNumber lb;				/* last block visited */
	/* these three values are not changed during a rescan: */
	BlockNumber nblocks;		/* number of blocks in relation */
	BlockNumber firstblock;		/* first block to sample from */
	BlockNumber step;			/* step size, or 0 if not set yet */
} SystemTimeSamplerData;

static void system_time_samplescangetsamplesize(PlannerInfo *root,
												RelOptInfo *baserel,
												List *paramexprs,
												BlockNumber *pages,
												double *tuples);
static void system_time_initsamplescan(SampleScanState *node,
									   int eflags);
static void system_time_beginsamplescan(SampleScanState *node,
										Datum *params,
										int nparams,
										uint32 seed);
static BlockNumber system_time_nextsampleblock(SampleScanState *node, BlockNumber nblocks);
static OffsetNumber system_time_nextsampletuple(SampleScanState *node,
												BlockNumber blockno,
												OffsetNumber maxoffset);
static uint32 random_relative_prime(uint32 n, pg_prng_state *randstate);


/*
 * Create a TsmRoutine descriptor for the SYSTEM_TIME method.
 */
Datum
tsm_system_time_handler(PG_FUNCTION_ARGS)
{
#ifdef TSM_OPENGAUSS
	TsmRoutine *tsm = (TsmRoutine *) palloc0(sizeof(TsmRoutine));
#else
	TsmRoutine *tsm = makeNode(TsmRoutine);
#endif

	tsm->parameterTypes = list_make1_oid(FLOAT8OID);

	/* See notes at head of file */
	tsm->repeatable_across_queries = false;
	tsm->repeatable_across_scans = false;

	tsm->SampleScanGetSampleSize = system_time_samplescangetsamplesize;
	tsm->InitSampleScan = system_time_initsamplescan;
	tsm->BeginSampleScan = system_time_beginsamplescan;
	tsm->NextSampleBlock = system_time_nextsampleblock;
	tsm->NextSampleTuple = system_time_nextsampletuple;
	tsm->EndSampleScan = NULL;

	PG_RETURN_POINTER(tsm);
}

/*
 * Sample size estimation.
 */
static void
system_time_samplescangetsamplesize(PlannerInfo *root,
									RelOptInfo *baserel,
									List *paramexprs,
									BlockNumber *pages,
									double *tuples)
{
	Node	   *limitnode;
	double		millis;
	double		spc_random_page_cost;
	double		npages;
	double		ntuples;

	/* Try to extract an estimate for the limit time spec */
	limitnode = (Node *) linitial(paramexprs);
	limitnode = estimate_expression_value(root, limitnode);

	if (IsA(limitnode, Const) &&
		!((Const *) limitnode)->constisnull)
	{
		millis = DatumGetFloat8(((Const *) limitnode)->constvalue);
		if (millis < 0 || isnan(millis))
		{
			/* Default millis if the value is bogus */
			millis = 1000;
		}
	}
	else
	{
		/* Default millis if we didn't obtain a non-null Const */
		millis = 1000;
	}

	/* Get the planner's idea of cost per page read */
	get_tablespace_page_costs(baserel->reltablespace,
							  &spc_random_page_cost,
							  NULL);

	/*
	 * Estimate the number of pages we can read by assuming that the cost
	 * figure is expressed in milliseconds.  This is completely, unmistakably
	 * bogus, but we have to do something to produce an estimate and there's
	 * no better answer.
	 */
	if (spc_random_page_cost > 0)
		npages = millis / spc_random_page_cost;
	else
		npages = millis;		/* even more bogus, but whatcha gonna do? */

	/* Clamp to sane value */
	npages = clamp_row_est(Min((double) baserel->pages, npages));

	if (baserel->tuples > 0 && baserel->pages > 0)
	{
		/* Estimate number of tuples returned based on tuple density */
		double		density = baserel->tuples / (double) baserel->pages;

		ntuples = npages * density;
	}
	else
	{
		/* For lack of data, assume one tuple per page */
		ntuples = npages;
	}

	/* Clamp to the estimated relation size */
	ntuples = clamp_row_est(Min(baserel->tuples, ntuples));

	*pages = npages;
	*tuples = ntuples;
}

/*
 * Initialize during executor setup.
 */
static void
system_time_initsamplescan(SampleScanState *node, int eflags)
{
	node->tsm_state = palloc0(sizeof(SystemTimeSamplerData));
	/* Note the above leaves tsm_state->step equal to zero */
}

/*
 * Examine parameters and prepare for a sample scan.
 */
static void
system_time_beginsamplescan(SampleScanState *node,
							Datum *params,
							int nparams,
							uint32 seed)
{
	SystemTimeSamplerData *sampler = (SystemTimeSamplerData *) node->tsm_state;
	double		millis = DatumGetFloat8(params[0]);

	if (millis < 0 || isnan(millis))
		ereport(ERROR,
				(errcode(ERRCODE_INVALID_TABLESAMPLE_ARGUMENT),
				 errmsg("sample collection time must not be negative")));

	sampler->seed = seed;
	sampler->millis = millis;
	sampler->lt = InvalidOffsetNumber;
	sampler->doneblocks = 0;
	/* start_time, lb will be initialized during first NextSampleBlock call */
	/* we intentionally do not change nblocks/firstblock/step here */
}

/*
 * Select next block to sample.
 *
 * Uses linear probing algorithm for picking next block.
 */
static BlockNumber
system_time_nextsampleblock(SampleScanState *node, BlockNumber nblocks)
{
	SystemTimeSamplerData *sampler = (SystemTimeSamplerData *) node->tsm_state;
	instr_time	cur_time;

	/* First call within scan? */
	if (sampler->doneblocks == 0)
	{
		/* First scan within query? */
		if (sampler->step == 0)
		{
			/* Initialize now that we have scan descriptor */
			pg_prng_state randstate;

			/* If relation is empty, there's nothing to scan */
			if (nblocks == 0)
				return InvalidBlockNumber;

			/* We only need an RNG during this setup step */
			sampler_random_init_state(sampler->seed, &randstate);

			/* Compute nblocks/firstblock/step only once per query */
			sampler->nblocks = nblocks;

			/* Choose random starting block within the relation */
			/* (Actually this is the predecessor of the first block visited) */
			sampler->firstblock = sampler_random_fract(&randstate) *
				sampler->nblocks;

			/* Find relative prime as step size for linear probing */
			sampler->step = random_relative_prime(sampler->nblocks, &randstate);
		}

		/* Reinitialize lb and start_time */
		sampler->lb = sampler->firstblock;
		INSTR_TIME_SET_CURRENT(sampler->start_time);
	}

	/* If we've read all blocks in relation, we're done */
	if (++sampler->doneblocks > sampler->nblocks)
		return InvalidBlockNumber;

	/* If we've used up all the allotted time, we're done */
	INSTR_TIME_SET_CURRENT(cur_time);
	INSTR_TIME_SUBTRACT(cur_time, sampler->start_time);
	if (INSTR_TIME_GET_MILLISEC(cur_time) >= sampler->millis)
		return InvalidBlockNumber;

	/*
	 * It's probably impossible for scan->rs_nblocks to decrease between scans
	 * within a query; but just in case, loop until we select a block number
	 * less than scan->rs_nblocks.  We don't care if scan->rs_nblocks has
	 * increased since the first scan.
	 */
	do
	{
		/* Advance lb, using uint64 arithmetic to forestall overflow */
		sampler->lb = ((uint64) sampler->lb + sampler->step) % sampler->nblocks;
	} while (sampler->lb >= nblocks);

	return sampler->lb;
}

/*
 * Select next sampled tuple in current block.
 *
 * In block sampling, we just want to sample all the tuples in each selected
 * block.
 *
 * When we reach end of the block, return InvalidOffsetNumber which tells
 * SampleScan to go to next block.
 */
static OffsetNumber
system_time_nextsampletuple(SampleScanState *node,
							BlockNumber blockno,
							OffsetNumber maxoffset)
{
	SystemTimeSamplerData *sampler = (SystemTimeSamplerData *) node->tsm_state;
	OffsetNumber tupoffset = sampler->lt;

	/* Advance to next possible offset on page */
	if (tupoffset == InvalidOffsetNumber)
		tupoffset = FirstOffsetNumber;
	else
		tupoffset++;

	/* Done? */
	if (tupoffset > maxoffset)
		tupoffset = InvalidOffsetNumber;

	sampler->lt = tupoffset;

	return tupoffset;
}

/*
 * Compute greatest common divisor of two uint32's.
 */
static uint32
gcd(uint32 a, uint32 b)
{
	uint32		c;

	while (a != 0)
	{
		c = a;
		a = b % a;
		b = c;
	}

	return b;
}

/*
 * Pick a random value less than and relatively prime to n, if possible
 * (else return 1).
 */
static uint32
random_relative_prime(uint32 n, pg_prng_state *randstate)
{
	uint32		r;

	/* Safety check to avoid infinite loop or zero result for small n. */
	if (n <= 1)
		return 1;

	/*
	 * This should only take 2 or 3 iterations as the probability of 2 numbers
	 * being relatively prime is ~61%; but just in case, we'll include a
	 * CHECK_FOR_INTERRUPTS in the loop.
	 */
	do
	{
		CHECK_FOR_INTERRUPTS();
		r = (uint32) (sampler_random_fract(randstate) * n);
	} while (r == 0 || gcd(r, n) > 1);

	return r;
}

#ifdef TSM_OPENGAUSS
/* Plugin-only openGauss bridge for this sampling module.
 * Keep PG's block-selection callbacks in the original .c files; implement
 * relation/MVCC access and the optional SQL syntax bridge here.
 * The function materializes its sample, so SYSTEM_TIME measures production
 * of the sample, not consumption by the caller's plan.
 */
#include "access/heapam.h"
#include "access/reloptions.h"
#include "catalog/namespace.h"
#include "commands/extension.h"
#include "executor/executor.h"
#include "funcapi.h"
#include "nodes/makefuncs.h"
#include "nodes/nodeFuncs.h"
#include "parser/analyze.h"
#include "pgxc/pgxc.h"
#include "storage/buf/bufmgr.h"
#include "utils/acl.h"
#include "utils/lsyscache.h"
#include "utils/rel.h"
#include "utils/rel_gs.h"
#include "utils/snapmgr.h"
#include "utils/tuplestore.h"

#ifdef TSM_ROWS
#define TSM_EXTENSION "tsm_system_rows"
#define TSM_METHOD "system_rows"
#define TSM_ENTRY opengauss_system_rows
#define TSM_HANDLER tsm_system_rows_handler
#define TSM_INIT opengauss_tsm_system_rows_init
#else
#define TSM_EXTENSION "tsm_system_time"
#define TSM_METHOD "system_time"
#define TSM_ENTRY opengauss_system_time
#define TSM_HANDLER tsm_system_time_handler
#define TSM_INIT opengauss_tsm_system_time_init
#endif

PG_FUNCTION_INFO_V1(TSM_ENTRY);
PG_FUNCTION_INFO_V1(TSM_INIT);
extern "C" {
Datum TSM_ENTRY(PG_FUNCTION_ARGS);
Datum TSM_INIT(PG_FUNCTION_ARGS);
void _PG_init(void);
void _PG_fini(void);
}

/* The transform hook belongs to the logical session, including in a pool. */
static transformStmtFunc *tsm_previous_hook_slot(void)
{
    return (transformStmtFunc *)find_rendezvous_variable(TSM_EXTENSION ".previous_transform");
}
#define tsm_previous_hook (*tsm_previous_hook_slot())

static void tsm_check_relation(Relation rel)
{
    StdRdOptions *opts = (StdRdOptions *) rel->rd_options;
    if (!RelationIsRelation(rel) || !RelationIsRowFormat(rel) ||
        !RelationIsAstoreFormat(rel) || !RelationIsNonpartitioned(rel) ||
        RelationIsSegmentTable(rel) || RELATION_OWN_BUCKET(rel) ||
        RelationIsInternal(rel) || rel->rd_rel->relhassubclass ||
        rel->rd_rel->relpersistence != RELPERSISTENCE_PERMANENT ||
        rel->rd_rel->relcmprs > REL_CMPRS_PAGE_PLAIN || RelationisEncryptEnable(rel) ||
        (opts && opts->compress.compressType != COMPRESS_TYPE_NONE))
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
            errmsg("%s supports only ordinary permanent Astore heap tables without inheritance", TSM_METHOD)));
    /* Raw heap access must never bypass row security policies. */
    if (opts && (opts->enable_rowsecurity || opts->force_rowsecurity))
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
            errmsg("%s does not support tables with row level security enabled", TSM_METHOD)));
    AclResult acl = pg_class_aclcheck(RelationGetRelid(rel), GetUserId(), ACL_SELECT);
    if (acl != ACLCHECK_OK)
        aclcheck_error(acl, ACL_KIND_CLASS, RelationGetRelationName(rel));
}

typedef struct TsmCallState {
    TsmRoutine *routine;
    SampleScanState sample;
    uint32 seed;
} TsmCallState;

Datum TSM_ENTRY(PG_FUNCTION_ARGS)
{
    ReturnSetInfo *rsinfo = (ReturnSetInfo *) fcinfo->resultinfo;
    if (rsinfo == NULL || !IsA(rsinfo, ReturnSetInfo) ||
        !(rsinfo->allowedModes & SFRM_Materialize))
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
            errmsg("%s must be called in a context accepting a set", TSM_METHOD)));
    if (PG_ARGISNULL(1))
        ereport(ERROR, (errcode(ERRCODE_INVALID_TABLESAMPLE_ARGUMENT),
            errmsg("TABLESAMPLE parameter cannot be null")));
    Oid rowtype = get_fn_expr_argtype(fcinfo->flinfo, 0);
    Oid relid = get_typ_typrelid(rowtype);
    if (!OidIsValid(relid))
        ereport(ERROR, (errcode(ERRCODE_DATATYPE_MISMATCH),
            errmsg("first argument must have a table's composite row type"),
            errhint("For example: SELECT * FROM %s(NULL::public.my_table, 10)", TSM_METHOD)));
    Relation rel = heap_open(relid, AccessShareLock);
    tsm_check_relation(rel);
    MemoryContext old = MemoryContextSwitchTo(rsinfo->econtext->ecxt_per_query_memory);
    TupleDesc desc = CreateTupleDescCopy(RelationGetDescr(rel));
    Tuplestorestate *store = tuplestore_begin_heap(
        rsinfo->allowedModes & SFRM_Materialize_Random, false, u_sess->attr.attr_memory.work_mem);
    MemoryContextSwitchTo(old);

    /* Retain the block walk across rescans of this expression, as upstream
     * requires. FmgrInfo belongs to the executor expression, not the session.
     */
    TsmCallState *call = (TsmCallState *) fcinfo->flinfo->fn_extra;
    if (call == NULL) {
        old = MemoryContextSwitchTo(fcinfo->flinfo->fn_mcxt);
        call = (TsmCallState *) palloc0(sizeof(TsmCallState));
        call->routine = (TsmRoutine *) DatumGetPointer(TSM_HANDLER(fcinfo));
        call->routine->InitSampleScan(&call->sample, 0);
        call->seed = (uint32) random();
        fcinfo->flinfo->fn_extra = call;
        MemoryContextSwitchTo(old);
    }
    TsmRoutine *routine = call->routine;
    SampleScanState &state = call->sample;
    state.donetuples = 0;
    Datum param = PG_GETARG_DATUM(1);
    routine->BeginSampleScan(&state, &param, 1, call->seed);
    TableScanDesc scan = heap_beginscan_sampling(rel, GetActiveSnapshot(), 0, NULL,
                                               true, false, {false, 0, 0});
    if (!scan->rs_pageatatime)
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
            errmsg("%s requires an MVCC snapshot with page visibility checking", TSM_METHOD)));
    BlockNumber block;
    while ((block = routine->NextSampleBlock(&state, scan->rs_nblocks)) != InvalidBlockNumber) {
        CHECK_FOR_INTERRUPTS();
        heapgetpage(scan, block);
        Page page = BufferGetPage(scan->rs_cbuf);
        /* Visible offsets were computed under the buffer lock by heapgetpage.
         * Use that stable list instead of inspecting changing line pointers.
         */
        OffsetNumber maxoffset = scan->rs_ntuples ? scan->rs_vistuples[scan->rs_ntuples - 1] : 0;
        int visible_index = 0;
        OffsetNumber offset;
        while ((offset = routine->NextSampleTuple(&state, block, maxoffset)) != InvalidOffsetNumber) {
            CHECK_FOR_INTERRUPTS();
            while (visible_index < scan->rs_ntuples && scan->rs_vistuples[visible_index] < offset)
                ++visible_index;
            if (visible_index == scan->rs_ntuples || scan->rs_vistuples[visible_index] != offset)
                continue;
            ItemId item = PageGetItemId(page, offset);
            HeapTupleData tuple;
            tuple.t_data = (HeapTupleHeader) PageGetItem(page, item);
            tuple.t_len = ItemIdGetLength(item);
            tuple.t_tableOid = relid;
            tuple.t_bucketId = InvalidBktId;
            HeapTupleCopyBaseFromPage(&tuple, page);
            ItemPointerSet(&tuple.t_self, block, offset);
            tuplestore_puttuple(store, &tuple);
            ++state.donetuples;
        }
    }
    heap_endscan(scan);
    heap_close(rel, AccessShareLock);
    if (routine->EndSampleScan)
        routine->EndSampleScan(&state);
    tuplestore_donestoring(store);
    rsinfo->returnMode = SFRM_Materialize;
    rsinfo->setResult = store;
    rsinfo->setDesc = desc;
    PG_RETURN_NULL();
}

/* Resolve the exact extension schema, independently of search_path. */
static List *tsm_function_name()
{
    Oid ext = get_extension_oid(TSM_EXTENSION, false);
    return list_make2(makeString(get_namespace_name(get_extension_schema(ext))),
                      makeString(pstrdup(TSM_METHOD)));
}

static Node *tsm_rewrite_from(Node *node, List *ctenames)
{
    if (node == NULL)
        return NULL;
    check_stack_depth();
    if (IsA(node, JoinExpr)) {
        JoinExpr *join = (JoinExpr *) node;
        join->larg = tsm_rewrite_from(join->larg, ctenames);
        join->rarg = tsm_rewrite_from(join->rarg, ctenames);
    } else if (IsA(node, RangeTableSample)) {
        RangeTableSample *sample = (RangeTableSample *) node;
        if (strcmp(strVal(llast(sample->method)), TSM_METHOD) != 0)
            return node;
        /* Upstream extensions do not support user-supplied REPEATABLE. */
        if (sample->repeatable)
            ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                errmsg("TABLESAMPLE %s does not support REPEATABLE", TSM_METHOD)));
        if (list_length(sample->args) != 1)
            ereport(ERROR, (errcode(ERRCODE_SYNTAX_ERROR),
                errmsg("TABLESAMPLE %s requires exactly one argument", TSM_METHOD)));
        if (!IsA(sample->relation, RangeVar))
            ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                errmsg("TABLESAMPLE %s requires a table", TSM_METHOD)));
        RangeVar *rv = (RangeVar *) sample->relation;
        ListCell *cell;
        foreach (cell, ctenames) {
            if (rv->schemaname == NULL && strcmp(rv->relname, (char *) lfirst(cell)) == 0)
                ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                    errmsg("TABLESAMPLE %s does not support CTE names; qualify the physical table with its schema", TSM_METHOD)));
        }
        if (list_length(sample->method) > 1) {
            List *expected = tsm_function_name();
            if (list_length(sample->method) != 2 ||
                strcmp(strVal(linitial(sample->method)), strVal(linitial(expected))) != 0)
                ereport(ERROR, (errcode(ERRCODE_UNDEFINED_OBJECT),
                    errmsg("sampling method must be qualified by the installed extension schema")));
        }
        Oid relid = RangeVarGetRelid(rv, AccessShareLock, false);
        TypeCast *typecast = makeNode(TypeCast);
        typecast->arg = makeNullAConst(-1);
        typecast->typname = makeTypeNameFromOid(get_rel_type_id(relid), -1);
        typecast->location = -1;
        RangeFunction *result = makeNode(RangeFunction);
        result->funccallnode = (Node *) makeFuncCall(tsm_function_name(),
            list_make2(typecast, linitial(sample->args)), sample->location);
        result->alias = rv->alias ? rv->alias : makeAlias(pstrdup(rv->relname), NIL);
        return (Node *) result;
    }
    return node;
}

static bool tsm_collect_ctes(Node *node, List **names)
{
    if (node == NULL)
        return false;
    if (IsA(node, CommonTableExpr))
        *names = lappend(*names, ((CommonTableExpr *) node)->ctename);
    return raw_expression_tree_walker(node, (bool (*)()) tsm_collect_ctes, names);
}

static bool tsm_rewrite_walker(Node *node, List *ctenames)
{
    if (node == NULL)
        return false;
    List *from = NIL;
    if (IsA(node, SelectStmt))
        from = ((SelectStmt *) node)->fromClause;
    else if (IsA(node, UpdateStmt))
        from = ((UpdateStmt *) node)->fromClause;
    else if (IsA(node, DeleteStmt))
        from = ((DeleteStmt *) node)->usingClause;
    ListCell *cell;
    foreach (cell, from)
        lfirst(cell) = tsm_rewrite_from((Node *) lfirst(cell), ctenames);
    return raw_expression_tree_walker(node, (bool (*)()) tsm_rewrite_walker, ctenames);
}

static void tsm_rewrite_statement(Node *tree)
{
    if (tree == NULL)
        return;
    check_stack_depth();
    switch (nodeTag(tree)) {
        case T_SelectStmt:
        case T_InsertStmt:
        case T_UpdateStmt:
        case T_DeleteStmt: {
            List *ctenames = NIL;
            tsm_collect_ctes(tree, &ctenames);
            tsm_rewrite_walker(tree, ctenames);
            break;
        }
        case T_ExplainStmt:
            tsm_rewrite_statement(((ExplainStmt *) tree)->query);
            break;
        case T_CreateTableAsStmt:
            tsm_rewrite_statement(((CreateTableAsStmt *) tree)->query);
            break;
        case T_ViewStmt:
            tsm_rewrite_statement(((ViewStmt *) tree)->query);
            break;
        case T_PrepareStmt:
            tsm_rewrite_statement(((PrepareStmt *) tree)->query);
            break;
        default:
            break;
    }
}

static Query *tsm_transform(ParseState *pstate, Node *tree, bool first, bool view)
{
    tsm_rewrite_statement(tree);
    if (tsm_previous_hook)
        return tsm_previous_hook(pstate, tree, first, view);
    return transformStmt(pstate, tree, first, view);
}

void _PG_init(void)
{
    if (!IS_SINGLE_NODE)
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
            errmsg("%s currently requires single-node openGauss", TSM_EXTENSION)));
    if (u_sess->hook_cxt.transformStmtHook != (void *) tsm_transform) {
        tsm_previous_hook = (transformStmtFunc) u_sess->hook_cxt.transformStmtHook;
        u_sess->hook_cxt.transformStmtHook = (void *) tsm_transform;
    }
}

void _PG_fini(void)
{
    if (u_sess->hook_cxt.transformStmtHook == (void *) tsm_transform)
        u_sess->hook_cxt.transformStmtHook = (void *) tsm_previous_hook;
}

Datum TSM_INIT(PG_FUNCTION_ARGS)
{
    /* No LOAD SQL command is available in openGauss. Loading this function
     * initializes the module in this session; repeated calls are harmless.
     */
    PG_RETURN_VOID();
}
#endif
