/*
** Copyright (c) 2013 D. Richard Hipp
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

#include "config.h"
#include "json_status.h"

#if INTERFACE
#include "json_detail.h"
#endif

/*
** Implementation of the /json/status page.
**
*/
void json_page_status(Json *pPay){
  Stmt q = empty_Stmt;
  int vid, nErr = 0;
  char * zTmp;
  i64 iMtime;

  if(!db_open_local(0)){
    json_set_err(FSL_JSON_E_DB_NEEDS_CHECKOUT, NULL);
    return;
  }
  json_open_object(pPay, 0);
  json_add_str(pPay, "repository", db_repository_filename());
  json_add_str(pPay, "localRoot", g.zLocalRoot);
  vid = db_lget_int("checkout", 0);
  if(!vid){
      json_set_err( FSL_JSON_E_UNKNOWN, "Can this even happen?" );
      return;
  }
  vfile_check_signature(vid, 0);
  status_stage_for_json();
  /* TODO: dupe show_common_info() state */
  json_open_object(pPay, "checkout");

  zTmp = db_text(0, "SELECT uuid FROM blob WHERE rid=%d", vid);
  json_add_str(pPay, "uuid", zTmp);
  free(zTmp);

  json_add_tags(pPay, "tags", vid);

  /* FIXME: optimize the datetime/timestamp queries into 1 query. */
  zTmp = db_text(0, "SELECT datetime(mtime) || "
                 "' UTC' FROM event WHERE objid=%d",
                 vid);
  json_add_str(pPay, "datetime", zTmp);
  free(zTmp);
  iMtime = db_int64(0, "SELECT CAST(strftime('%%s',mtime) AS INTEGER) "
                    "FROM event WHERE objid=%d", vid);
  json_add_int(pPay, "timestamp", iMtime);
  /* TODO: add parent artifact info */
  json_close(pPay);

  /* Now get the list of non-pristine files... */
  json_open_array(pPay, "files");

  db_prepare(&q,
    "SELECT pathname, origname, renamed, jsonChange, jsonErr"
    "  FROM status_change ORDER BY pathname"
  );
  while( db_step(&q)==SQLITE_ROW ){
    const char *zPathname = db_column_text(&q,0);
    int isRenamed = db_column_int(&q,2);
    char const * zStatus = db_column_text(&q,3);
    nErr += db_column_int(&q, 4);
    json_open_object(pPay, 0);
    if( isRenamed ) json_add_column(pPay, "priorName", q.pStmt, 1);
    json_add_str(pPay, "name", zPathname);
    if( isRenamed && zStatus[0]!='?' ){
      json_open_array(pPay, "status");
      json_add_str(pPay, 0, zStatus);
      json_add_str(pPay, 0, "renamed");
      json_close(pPay);
    }else{
      json_add_str(pPay, "status", isRenamed ? "renamed" : zStatus);
    }
    json_close(pPay);
  }
  db_finalize(&q);
  json_close(pPay);
  json_add_int(pPay, "errorCount", nErr);
  json_close(pPay);

#if 0
  /* TODO: add "merged with" status.  First need (A) to decide on a
     structure and (B) to set up some tests for the multi-merge
     case.*/
  db_prepare(&q, "SELECT mhash, id FROM vmerge WHERE id<=0");
  while( db_step(&q)==SQLITE_ROW ){
    const char *zLabel = "MERGED_WITH";
    switch( db_column_int(&q, 1) ){
      case -1:  zLabel = "CHERRYPICK ";  break;
      case -2:  zLabel = "BACKOUT    ";  break;
      case -4:  zLabel = "INTEGRATE  ";  break;
    }
    blob_append(report, zPrefix, nPrefix);
    blob_appendf(report, "%s %s\n", zLabel, db_column_text(&q, 0));
  }
  db_finalize(&q);
  if( nErr ){
    fossil_fatal("aborting due to prior errors");
  }
#endif
}
