/*
** Copyright (c) 2011 D. Richard Hipp
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the Simplified BSD License (also
** known as the "2-Clause License" or "FreeBSD License".)
**
** This program is distributed in the hope that it will be useful,
** but without any warranty; without even the implied warranty of
** merchantability or fitness for a particular purpose.
**
** Author contact information:
**   drh@hwaci.com
**   http://www.hwaci.com/drh/
**
*/
#include "VERSION.h"
#include "config.h"
#include "json_branch.h"

#if INTERFACE
#include "json_detail.h"
#endif


static void json_branch_list(Json *pPay);
static void json_branch_create(Json *pPay);
/*
** Mapping of /json/branch/XXX commands/paths to callbacks.
*/
static const JsonPageDef JsonPageDefs_Branch[] = {
{"create", json_branch_create, 0},
{"list", json_branch_list, 0},
{"new", json_branch_create, -1}, /* for compat with non-JSON branch command.*/
/* Last entry MUST have a NULL name. */
{NULL,NULL,0}
};

/*
** Implements the /json/branch family of pages/commands. Far from
** complete.
**
*/
void json_page_branch(Json *pPay){
  json_page_dispatch_helper(JsonPageDefs_Branch, pPay);
}

/*
** Impl for /json/branch/list
**
**
** CLI mode options:
**
**  -r|--range X, where X is one of (open,closed,all)
**    (only the first letter is significant, default=open)
**  -a (same as --range a)
**  -c (same as --range c)
**
** HTTP mode options:
**
** "range" GET/POST.payload parameter. FIXME: currently we also use
** POST, but really want to restrict this to POST.payload.
*/
static void json_branch_list(Json *pPay){
  char const * range = NULL;
  int branchListFlags = BRL_OPEN_ONLY;
  Stmt q = empty_Stmt;
  if( !g.perm.Read ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'o' permissions.");
    return;
  }
  if(fossil_has_json()){
    range = json_getenv_cstr("range");
  }

  range = json_find_option_cstr("range",NULL,"r");
  if((!range||!*range) && !g.isHTTP){
    range = find_option("all","a",0);
    if(range && *range){
      range = "a";
    }else{
      range = find_option("closed","c",0);
      if(range&&*range){
        range = "c";
      }
    }
  }

  if(!range || !*range){
    range = "o";
  }
  /* Normalize range values... */
  switch(*range){
    case 'c':
      range = "closed";
      branchListFlags = BRL_CLOSED_ONLY;
      break;
    case 'a':
      range = "all";
      branchListFlags = BRL_BOTH;
      break;
    default:
      range = "open";
      branchListFlags = BRL_OPEN_ONLY;
      break;
  };
  json_open_object(pPay, 0);
  json_add_str(pPay, "range", range);

  if( g.localOpen ){ /* add "current" property (branch name). */
    int vid = db_lget_int("checkout", 0);
    char *zCurrent = vid
      ? db_text(0, "SELECT value FROM tagxref"
                " WHERE rid=%d AND tagid=%d",
                vid, TAG_BRANCH)
      : 0;
    json_add_str(pPay, "current", zCurrent);
    fossil_free(zCurrent);
  }

  branch_prepare_list_query(&q, branchListFlags, 0, 0, 0); /* Allow a user? */
  /* The prepared SELECT already orders by name.  json_group_array() keeps
  ** that order, and an empty list is []. */
  if( !json_add_sql(pPay, "branches",
        "SELECT json_group_array(name) FROM (%s)",
        sqlite3_sql(q.pStmt))
  ){
    json_open_array(pPay, "branches");
    json_close(pPay);
  }
  json_close(pPay);
  db_finalize(&q);
}

/*
** Parameters for the create-branch operation.
*/
typedef struct BranchCreateOptions{
  char const * zName;
  char const * zBasis;
  char const * zColor;
  int isPrivate;
  /**
     Might be set to an error string by
     json_branch_new().
   */
  char const * rcErrMsg;
} BranchCreateOptions;

/*
** Tries to create a new branch based on the options set in zOpt.
** Existence of a live sym-NAME tag is refused here; CLI branch new
** refuses only an open branch.  The check-in itself is built and
** stored by branch_prepare_checkin() / branch_store_checkin().
**
** On success 0 is returned and if zNewRid is not NULL then the rid of
** the new branch is assigned to it.
**
** If zOpt->isPrivate is 0 but the parent branch is private,
** zOpt->isPrivate will be set to a non-zero value and the new branch
** will be private.
*/
static int json_branch_new(BranchCreateOptions * zOpt,
                           int *zNewRid){
  char const * zBranch = zOpt->zName;
  char const * zBasis = zOpt->zBasis;
  char const * zColor = zOpt->zColor;
  int rootid = 0;
  int brid = 0;
  int rc;
  char *zComment;
  Blob branch = empty_blob;
  const char *zErr = 0;

  if( zBranch==0 || zBranch[0]==0 ){
    zOpt->rcErrMsg = "Branch name may not be null/empty.";
    return FSL_JSON_E_INVALID_ARGS;
  }
  if( db_exists(
        "SELECT 1 FROM tagxref"
        " WHERE tagtype>0"
        "   AND tagid=(SELECT tagid FROM tag WHERE tagname='sym-%q')",
        zBranch)!=0 ){
    zOpt->rcErrMsg = "Branch already exists.";
    return FSL_JSON_E_RESOURCE_ALREADY_EXISTS;
  }

  zComment = mprintf("Create new branch named \"%s\" "
                     "from \"%s\".", zBranch, zBasis);
  rc = branch_prepare_checkin(zBranch, zBasis, zColor, zComment, 0,
                              g.zLogin, &zOpt->isPrivate, &rootid,
                              &branch, &zErr);
  fossil_free(zComment);
  if( rc==BRANCH_CREATE_AMBIGUOUS ){
    zOpt->rcErrMsg = "Basis check-in is ambiguous.";
    return FSL_JSON_E_AMBIGUOUS_UUID;
  }else if( rc==BRANCH_CREATE_UNRESOLVED ){
    zOpt->rcErrMsg = "Basis check-in not found.";
    return FSL_JSON_E_UNRESOLVED_UUID;
  }else if( rc==BRANCH_CREATE_BAD_MANIFEST ){
    zOpt->rcErrMsg = "Could not read parent manifest.";
    return FSL_JSON_E_MANIFEST_READ_FAILED;
  }else if( rc ){
    zOpt->rcErrMsg = zErr ? zErr : "Could not create branch.";
    return FSL_JSON_E_INVALID_ARGS;
  }

  rc = branch_store_checkin(&branch, rootid, zOpt->isPrivate, &brid, &zErr);
  if( rc ){
    zOpt->rcErrMsg = zErr ? zErr : "Could not store branch check-in.";
    return FSL_JSON_E_UNKNOWN;
  }
  if( zNewRid ){
    *zNewRid = brid;
  }
  return 0;
}


/*
** Impl of /json/branch/create.
*/
static void json_branch_create(Json *pPay){
  int rc = 0;
  BranchCreateOptions opt;
  char * zUuid = NULL;
  const char *zMainBranch = db_main_branch();
  int rid = 0;
  if( !g.perm.Write ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'i' permissions.");
    return;
  }
  memset(&opt,0,sizeof(BranchCreateOptions));
  if(fossil_has_json()){
    opt.zName = json_getenv_cstr("name");
  }

  if(!opt.zName){
    opt.zName = json_command_arg(g.json.dispatchDepth+1);
  }

  if(!opt.zName){
    json_set_err(FSL_JSON_E_MISSING_ARGS,
                 "'name' parameter was not specified." );
    return;
  }

  opt.zColor = json_find_option_cstr("bgColor","bgcolor",NULL);
  opt.zBasis = json_find_option_cstr("basis",NULL,NULL);
  if(!opt.zBasis && !g.isHTTP){
    opt.zBasis = json_command_arg(g.json.dispatchDepth+2);
  }
  if(!opt.zBasis){
    opt.zBasis = fossil_strdup(zMainBranch);
  }
  opt.isPrivate = json_find_option_bool("private",NULL,NULL,-1);
  if(-1==opt.isPrivate){
    if(!g.isHTTP){
      opt.isPrivate = (NULL != find_option("private","",0));
    }else{
      opt.isPrivate = 0;
    }
  }

  rc = json_branch_new( &opt, &rid );
  if(rc){
    json_set_err(rc, "%s", opt.rcErrMsg);
    return;
  }
  assert(0 != rid);
  json_open_object(pPay, 0);
  json_add_str(pPay, "name", opt.zName);
  json_add_str(pPay, "basis", opt.zBasis);
  json_add_int(pPay, "rid", rid);
  zUuid = db_text(0, "SELECT uuid FROM blob WHERE rid=%d", rid);
  json_add_str(pPay, "uuid", zUuid);
  free(zUuid);
  json_add_bool(pPay, "isPrivate", opt.isPrivate);
  json_add_str(pPay, "bgColor", opt.zColor);
  json_close(pPay);
}
