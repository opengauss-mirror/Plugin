/*-------------------------------------------------------------------------
 *
 * hypopg.c: Implementation of hypothetical indexes for PostgreSQL
 *
 * Some functions are imported from PostgreSQL source code, theses are present
 * in hypopg_import.* files.
 *
 * This program is open source, licensed under the PostgreSQL license.
 * For license terms, see the LICENSE file.
 *
 * Copyright (C) 2015-2024: Julien Rouhaud
 *
 *-------------------------------------------------------------------------
 */


#include "postgres.h"
#include "fmgr.h"

#if PG_VERSION_NUM < 120000
#include "access/sysattr.h"
#endif
#include "access/transam.h"
#if PG_VERSION_NUM < 140000
#include "catalog/indexing.h"
#endif
#if PG_VERSION_NUM >= 110000
#include "catalog/partition.h"
#include "nodes/pg_list.h"
#include "utils/lsyscache.h"
#endif
#include "executor/spi.h"
#include "miscadmin.h"
#include "utils/elog.h"
#include "utils/plancache.h"
#include "commands/extension.h"

#ifdef HYPOPG_OPENGAUSS
#include "include/og_compat.h"
#endif
#include "include/hypopg.h"
#include "include/hypopg_import.h"
#include "include/hypopg_index.h"

PG_MODULE_MAGIC;

/* The kernel rendezvous table and allocation context are session-owned. */
HypoSessionState *hypo_session_state(void)
{
    void **slot = find_rendezvous_variable("hypopg.session");
    if (*slot == NULL)
        *slot = MemoryContextAllocZero(u_sess->top_mem_cxt, sizeof(HypoSessionState));
    return (HypoSessionState *)*slot;
}

#define hypo_use_real_oids (hypo_session_state()->realOids)
#define last_oid (hypo_session_state()->lastOid)
#define min_fake_oid (hypo_session_state()->minOid)
#define oid_wraparound (hypo_session_state()->wrapped)
#define extension_identity (hypo_session_state()->extensionOid)
#define original_core_enable (hypo_session_state()->coreEnabled)
#define prev_utility_hook ((ProcessUtility_hook_type)hypo_session_state()->previousUtility)

/*--- Functions --- */

extern "C" PGDLLEXPORT void _PG_init(void);

extern "C" PGDLLEXPORT Datum hypopg_reset(PG_FUNCTION_ARGS);

PG_FUNCTION_INFO_V1(hypopg_reset);

static void hypo_utility_hook(processutility_context *ctx, DestReceiver *dest,
 bool sentToRemote, char *completionTag, ProcessUtilityContext context, bool isCtas);


static Oid hypo_get_min_fake_oid(void);
static void hypo_get_relation_info_hook(PlannerInfo *root,
										Oid relationObjectId,
										bool inhparent,
										RelOptInfo *rel);
static THR_LOCAL get_relation_info_hook_type prev_get_relation_info_hook = NULL;

static bool hypo_index_match_table(hypoIndex *entry, Oid relid);
static bool hypo_is_simple_explain(Node *node);

void
_PG_init(void)
{
    if (g_instance.attr.attr_common.enable_global_plancache)
        ereport(ERROR, (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
            errmsg("hypopg requires enable_global_plancache=off")));

    /* Only the session-owned utility hook persists between statements.
     * Thread-owned planner/explain hooks are installed around each utility
     * invocation and restored even when EXPLAIN raises an error. */
    hypo_session_state()->previousUtility = u_sess->hook_cxt.standardProcessUtilityHook;
    u_sess->hook_cxt.standardProcessUtilityHook = (void *)hypo_utility_hook;

	extension_identity = get_extension_oid("hypopg", true);
	isExplain = false;
	hypoIndexes = NIL;
	hypoHiddenIndexes = NIL;

	HypoMemoryContext = AllocSetContextCreate(u_sess->top_mem_cxt,
											  "HypoPG context",
#if PG_VERSION_NUM >= 90600
											  ALLOCSET_DEFAULT_SIZES
#else
											  ALLOCSET_DEFAULT_MINSIZE,
											  ALLOCSET_DEFAULT_INITSIZE,
											  ALLOCSET_DEFAULT_MAXSIZE
#endif
		);

	DefineCustomBoolVariable("hypopg.enabled",
							 "Enable / Disable hypopg",
							 NULL,
							 &hypo_is_enabled,
							 true,
							 PGC_USERSET,
							 0,
							 NULL,
							 NULL,
							 NULL);

	DefineCustomBoolVariable("hypopg.use_real_oids",
							 "Use real oids rather than the range < 16384",
							 NULL,
							 &hypo_use_real_oids,
							 false,
							 PGC_USERSET,
							 0,
							 NULL,
							 NULL,
							 NULL);

	EmitWarningsOnPlaceholders("hypopg");
}

/*---------------------------------
 * Return a new OID for an hypothetical index.
 *
 * To avoid locking on pg_class (required to safely call GetNewOidWithIndex or
 * similar) and to be usable on a standby node, use the oids unused in the
 * FirstBootstrapObjectId / FirstNormalObjectId range rather than real oids.
 * For performance, always start with the biggest oid lesser than
 * FirstNormalObjectId.  This way the loop to find an unused oid will only
 * happens once a single backend has created more than ~2.5k hypothetical
 * indexes.
 *
 * For people needing to have thousands of hypothetical indexes at the same
 * time, we also allow to use the initial implementation that relies on real
 * oids, which comes with all the limitations mentioned above.
 */
Oid
hypo_getNewOid(Oid relid)
{
	Oid			newoid = InvalidOid;

	if (hypo_use_real_oids)
	{
		Relation	pg_class;
		Relation	relation;

		/* Open the relation on which we want a new OID */
		relation = table_open(relid, AccessShareLock);

		/* Close the relation and release the lock now */
		table_close(relation, AccessShareLock);

		/* Open pg_class to aks a new OID */
		pg_class = table_open(RelationRelationId, RowExclusiveLock);

		/* ask for a new Oid */
		newoid = GetNewOidWithIndex(pg_class, ClassOidIndexId,
#if PG_VERSION_NUM < 120000
									ObjectIdAttributeNumber
#else
									Anum_pg_class_oid
#endif
									);

		/* Close pg_class and release the lock now */
		table_close(pg_class, RowExclusiveLock);
	}
	else
	{
		/*
		 * First, make sure we know what is the biggest oid smaller than
		 * FirstNormalObjectId present in pg_class.  This can never change so
		 * we cache the value.
		 */
		if (!OidIsValid(min_fake_oid))
			min_fake_oid = hypo_get_min_fake_oid();

		Assert(OidIsValid(min_fake_oid));

		/* Make sure there's enough room to get one more Oid */
		if (list_length(hypoIndexes) >= (FirstNormalObjectId - min_fake_oid))
		{
			ereport(ERROR,
					(errmsg("hypopg: not more oid available"),
					errhint("Remove hypothetical indexes "
						"or enable hypopg.use_real_oids")));
		}

		while(!OidIsValid(newoid))
		{
			CHECK_FOR_INTERRUPTS();

			if (!OidIsValid(last_oid))
				newoid = last_oid = min_fake_oid;
			else
				newoid = ++last_oid;

			/* Check if we just exceeded the fake oids range */
			if (newoid >= FirstNormalObjectId)
			{
				newoid = min_fake_oid;
				last_oid = InvalidOid;
				oid_wraparound = true;
			}

			/*
			 * If we already used all available fake oids, we have to make sure
			 * that the oid isn't used anymore.
			 */
			if (oid_wraparound)
			{
				if (hypo_get_index(newoid) != NULL)
				{
					/* We can't use this oid.  Reset newoid and start again */
					newoid = InvalidOid;
				}
			}
		}
	}

	Assert(OidIsValid(newoid));
	return newoid;
}

/* Reset the state of the fake oid generator. */
void
hypo_reset_fake_oids(void)
{
	Assert(hypoIndexes == NIL);
	last_oid = InvalidOid;
	oid_wraparound = false;
}

/* A library stays loaded after DROP, including DROP in another session.
 * On removal/recreation, never carry hypothetical state across identities. */
void hypo_ensure_extension(void)
{
    Oid current = get_extension_oid("hypopg", true);
    if (current != extension_identity)
    {
        hypoIndexes = NIL;
        hypoHiddenIndexes = NIL;
        MemoryContextReset(HypoMemoryContext);
        hypo_reset_fake_oids();
        extension_identity = current;
    }
}

/* This function setup the "isExplain" flag for next hooks.
 * If this flag is setup, we can add hypothetical indexes.
 */
void hypo_utility_hook(processutility_context *ctx, DestReceiver *dest, bool sentToRemote,
                       char *completionTag, ProcessUtilityContext context, bool isCtas)
{
    hypo_ensure_extension();
    get_relation_info_hook_type saved_relation_hook = get_relation_info_hook;
    explain_get_index_name_hook_type saved_explain_hook = explain_get_index_name_hook;
    get_relation_info_hook_type saved_previous_relation = prev_get_relation_info_hook;
    explain_get_index_name_hook_type saved_previous_explain = prev_explain_get_index_name_hook;
    prev_get_relation_info_hook = saved_relation_hook;
    prev_explain_get_index_name_hook = saved_explain_hook;
    get_relation_info_hook = hypo_get_relation_info_hook;
    explain_get_index_name_hook = hypo_explain_get_index_name_hook;
    u_sess->hook_cxt.standardProcessUtilityHook = (void *)prev_utility_hook;
    bool saved_explain = isExplain;
    bool saved_enable = u_sess->attr.attr_sql.enable_hypo_index;
    bool saved_core_enable = original_core_enable;
    original_core_enable = saved_enable;
    bool planning_hypotheticals = hypo_is_simple_explain(ctx->parse_tree) && hypo_is_enabled &&
                                  (hypoIndexes != NIL || hypoHiddenIndexes != NIL);
    isExplain = hypo_is_simple_explain(ctx->parse_tree) && hypo_is_enabled;
    if (isExplain)
        u_sess->attr.attr_sql.enable_hypo_index = true;
    PG_TRY();
    {
        /* Replan prepared statements under the current hypothetical state.  Such
         * plans must never be reused by a later EXECUTE (including after errors). */
        if (planning_hypotheticals)
            ResetPlanCache();
        standard_ProcessUtility(ctx, dest, sentToRemote, completionTag, context, isCtas);
        if (IsA(ctx->parse_tree, DropStmt))
            hypo_ensure_extension();
    }
    PG_CATCH();
    {
        get_relation_info_hook = saved_relation_hook;
        explain_get_index_name_hook = saved_explain_hook;
        prev_get_relation_info_hook = saved_previous_relation;
        prev_explain_get_index_name_hook = saved_previous_explain;
        u_sess->hook_cxt.standardProcessUtilityHook = (void *)hypo_utility_hook;
        original_core_enable = saved_core_enable;
        isExplain = saved_explain;
        u_sess->attr.attr_sql.enable_hypo_index = saved_enable;
        if (planning_hypotheticals)
            ResetPlanCache();
        PG_RE_THROW();
    }
    PG_END_TRY();
    get_relation_info_hook = saved_relation_hook;
    explain_get_index_name_hook = saved_explain_hook;
    prev_get_relation_info_hook = saved_previous_relation;
    prev_explain_get_index_name_hook = saved_previous_explain;
    u_sess->hook_cxt.standardProcessUtilityHook = (void *)hypo_utility_hook;
    original_core_enable = saved_core_enable;
    isExplain = saved_explain;
    u_sess->attr.attr_sql.enable_hypo_index = saved_enable;
    if (planning_hypotheticals)
        ResetPlanCache();
}

static bool
hypo_index_match_table(hypoIndex *entry, Oid relid)
{
	/* Hypothetical index on the exact same relation, use it. */
	if (entry->relid == relid)
		return true;
#if PG_VERSION_NUM >= 110000
	/*
	 * If the table is a partition, see if the hypothetical index belongs to
	 * one of the partition parent.
	 */
	if (get_rel_relispartition(relid))
	{
		List *parents = get_partition_ancestors(relid);
		ListCell *lc;

		foreach(lc, parents)
		{
			Oid oid = lfirst_oid(lc);

			if (oid == entry->relid)
				return true;
		}
	}
#endif

	return false;
}

/* Detect if the current utility command is compatible with hypothetical indexes
 * i.e. an EXPLAIN, no ANALYZE
 */
static bool
hypo_is_simple_explain(Node *parsetree)
{
	if (parsetree == NULL)
		return false;

#if PG_VERSION_NUM >= 100000
	parsetree = ((PlannedStmt *) parsetree)->utilityStmt;
	if (parsetree == NULL)
		return false;
#endif

	switch (nodeTag(parsetree))
	{
		case T_ExplainStmt:
			{
				ListCell   *lc;

				foreach(lc, ((ExplainStmt *) parsetree)->options)
				{
					DefElem    *opt = (DefElem *) lfirst(lc);

					if (strcmp(opt->defname, "analyze") == 0)
						return false;
				}
			}
			return true;
			break;
		default:
			return false;
	}
	return false;
}


/*
 * Return the minmum usable oid in the FirstBootstrapObjectId -
 * FirstNormalObjectId range.
 */
static Oid
hypo_get_min_fake_oid(void)
{
	int			ret, nb;
	Oid			oid = InvalidOid;

	/*
	 * Connect to SPI manager
	 */
	if ((ret = SPI_connect()) < 0)
		/* internal error */
		elog(ERROR, "SPI connect failure - returned %d", ret);

	ret = SPI_execute("SELECT max(oid)"
			" FROM pg_catalog.pg_class"
			" WHERE oid < " CppAsString2(FirstNormalObjectId),
			true, 1);
	nb = SPI_processed;

	if (ret != SPI_OK_SELECT || nb == 0)
	{
		SPI_finish();
		elog(ERROR, "hypopg: could not find the minimum fake oid");
	}

	oid = atooid(SPI_getvalue(SPI_tuptable->vals[0],
				 SPI_tuptable->tupdesc,
				 1)) + 1;

	/* release SPI related resources (and return to caller's context) */
	SPI_finish();

	Assert(OidIsValid(oid));
	return oid;
}

/*
 * This function will execute the "hypo_injectHypotheticalIndex" for every
 * hypothetical index found for each relation if the isExplain flag is setup.
 */
static void
hypo_get_relation_info_hook(PlannerInfo *root,
							Oid relationObjectId,
							bool inhparent,
							RelOptInfo *rel)
{
	if (isExplain && hypo_is_enabled)
	{
		Relation	relation;

		/* Open the current relation */
		relation = table_open(relationObjectId, AccessShareLock);

		if (relation->rd_rel->relkind == RELKIND_RELATION
#if PG_VERSION_NUM >= 90300
			|| relation->rd_rel->relkind == RELKIND_MATVIEW
#endif
			)
		{
			ListCell   *lc;

			foreach(lc, hypoIndexes)
			{
				hypoIndex  *entry = (hypoIndex *) lfirst(lc);

				if (hypo_index_match_table(entry, RelationGetRelid(relation)))
				{
					/*
					 * hypothetical index found, add it to the relation's
					 * indextlist
					 */
					hypo_injectHypotheticalIndex(root, relationObjectId,
												 inhparent, rel, relation, entry);
				}
			}

			/* Check if we need to hide any existing index. */
			hypo_hideIndexes(rel);
		}

		/* Close the relation release the lock now */
		table_close(relation, AccessShareLock);
	}

    /* enable_hypo_index is temporarily needed for planner bookkeeping.
     * The built-in hook must still see the caller's original setting, so
     * globally registered kernel hypothetical indexes are not activated by us. */
    if (prev_get_relation_info_hook)
    {
        bool saved_enable = u_sess->attr.attr_sql.enable_hypo_index;
        if (isExplain)
            u_sess->attr.attr_sql.enable_hypo_index = original_core_enable;
        PG_TRY();
        {
            prev_get_relation_info_hook(root, relationObjectId, inhparent, rel);
        }
        PG_CATCH();
        {
            u_sess->attr.attr_sql.enable_hypo_index = saved_enable;
            PG_RE_THROW();
        }
        PG_END_TRY();
        u_sess->attr.attr_sql.enable_hypo_index = saved_enable;
    }
}

/*
 * Reset statistics.
 */
PGDLLEXPORT Datum
hypopg_reset(PG_FUNCTION_ARGS)
{
    hypo_ensure_extension();
	hypo_index_reset();
	PG_RETURN_VOID();
}
