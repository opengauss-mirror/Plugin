/*
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * openGauss-server is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

/* -------------------------------------------------------------------------
 *
 * parser.h
 *		Definitions for the "raw" parser (flex and bison phases only)
 *
 * This is the external API for the raw lexing/parsing functions.
 *
 * Portions Copyright (c) 1996-2012, PostgreSQL Global Development Group
 * Portions Copyright (c) 1994, Regents of the University of California
 *
 * src/include/parser/parser.h
 *
 * -------------------------------------------------------------------------
 */
#ifndef PARSER_H
#define PARSER_H

#ifndef FRONTEND_PARSER
#include "nodes/parsenodes.h"
#else
#include "plugin_nodes/parsenodes_common.h"
#endif /* FRONTEND_PARSER */

#include "parser/backslash_quotes.h"

#define UPSERT_TO_MERGE_VERSION_NUM 92022
#define GS_SHOW_CREATE_TABLE 0
#define GS_SHOW_CREATE_VIEW 1
#define GS_SHOW_CREATE_FUNCTION 0
#define GS_SHOW_CREATE_PROCEDURE 1

/* Primary entry point for the raw parsing functions */
extern List* raw_parser(const char* str, List** query_string_locationlist = NULL);

#if defined(DOLPHIN) && !defined(FRONTEND_PARSER)
extern Bitmapset* DolphinDirectResultParams(Node* raw, const char* sql, const Oid* types, int count);
#endif

#ifdef FRONTEND_PARSER

class PGClientLogic;

extern List *fe_raw_parser(PGClientLogic*, const char *str, List **query_string_locationlist = NULL);
#endif /* FRONTEND_PARSER */

/* Utility functions exported by gram.y (perhaps these should be elsewhere) */
extern List* SystemFuncName(char* name);
extern TypeName* SystemTypeName(char* name);
extern Node* makeBoolAConst(bool state, int location);
extern char** get_next_snippet(
    char** query_string_single, const char* query_string, List* query_string_locationlist, int* stmt_num);

extern void fixResTargetNameWithAlias(List* clause_list, const char* aliasname);
extern char* EscapeQuotes(const char* src);
extern Oid get_func_oid(const char* funcname, Oid funcnamespace, Expr* expr, bool noPkg);
#ifdef DOLPHIN
enum CmpType {CMP_STRING_TYPE, CMP_REAL_TYPE, CMP_INT_TYPE, CMP_DECIMAL_TYPE, CMP_UNKNOWN_TYPE};
CmpType map_oid_to_cmp_type(Oid oid, bool *unsigned_flag, bool *is_temporal_type = NULL);
SelectStmt *checkTableExistence(RangeVar *classrel);
SelectStmt* makeShowProcesslistQuery(bool isFull);
SelectStmt* makeShowColumnsDirectQuery(char* schemaname, char* tablename,
                                       bool fullmode, bool smallcase, Node* likeWhereOpt = NULL);
SelectStmt* makeShowColumnsQuery(char* schemaName, char* tableName, char* dbname,
                                 bool fullMode, bool isLikeExpr, Node* likeWhereOpt = NULL);
SelectStmt *makeShowCreateDatabaseQuery(bool ifexists, char *databaseName);
SelectStmt* makeChecksumsTablesQuery(List *tablelist, bool isExtendMode, bool doFastChksum);
SelectStmt* makeShowTablesQuery(bool fullmode, char* optDbName, Node* likeWhereOpt, bool isLikeExpr);
SelectStmt* makeShowPluginsQuery(void);
SelectStmt* makeShowPrivilegesQuery(void);
SelectStmt* makeShowDatabasesQuery(Node* likeNode, Node* whereExpr);
SelectStmt* makeShowMasterStatusQuery(void);
SelectStmt* makeShowSlaveHostsQuery(void);

SelectStmt *MakeShowTriggersQuery(List *args, Node *likeWhereOpt, bool isLikeExpr);
SelectStmt *MakeShowFuncProQuery(List *args, Node *likeWhereOpt, bool isLikeExpr);
SelectStmt *MakeShowCharacterQuery(List *args, Node *likeWhereOpt, bool isLikeExpr);
SelectStmt *MakeShowCollationQuery(List *args, Node *likeWhereOpt, bool isLikeExpr);

/* Hooks for sharks */
typedef List* (*RewriteTypmodExprHookType) (List *exprList);
typedef bool (*CheckIsMssqlHexHookType) (char *str);
typedef Oid (*GetVarbinaryOidHookType) ();
typedef bool (*preTransformTargetHookType) (ResTarget *res, ParseState* pstate, int exprKind);

SelectStmt* makeShowIndexQuery(char *schemaName, char *tableName, Node *whereClause);
SelectStmt *makeShowVariablesQuery(bool globalMode, Node *likeWhereOpt, bool isLikeExpr);
SelectStmt *makeShowStatusQuery(bool globalMode, Node *likeWhereOpt, bool isLikeExpr);
SelectStmt *findCreateClass(RangeVar *classrel, int mode);
SelectStmt *findCreateProc(char *schemaName, char *name, int model);
SelectStmt *findCreateTrigger(RangeVar *trel);

SelectStmt* makeShowTableStatusQuery(char* schemaName, Node* likeWhereOpt, bool isLikeExpr);
SelectStmt* makeFlushBinaryLogsQuery(void);

SelectStmt* makeShowOpenTablesQuery(char* schemaName, Node* likeWhereOpt, bool isLikeExpr);
SelectStmt* makeShowSlaveStatusQuery(char* channel);
SelectStmt* makeShowEnginesQuery(void);
extern int16 semtc_get_ignore_keyword_token(const char *item);
#endif

#endif /* PARSER_H */
