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
#include "json_finfo.h"

#if INTERFACE
#include "json_detail.h"
#endif

/*
** Implements the /json/finfo page/command.
**
*/
void json_page_finfo(Json *pPay){
  char const * zFilename = NULL;
  Blob sql = empty_blob;
  char const * zAfter = NULL;
  char const * zBefore = NULL;
  int limit = -1;
  char const * zCheckin = NULL;
  if(!g.perm.Read){
    json_set_err(FSL_JSON_E_DENIED,"Requires 'o' privileges.");
    return;
  }
  json_warn( FSL_JSON_W_UNKNOWN,
             "Achtung: the output of the finfo command is up for change.");

  /* For the "name" argument we have to jump through some hoops to make sure
     that we don't get the fossil-internally-assigned "name" option.
  */
  zFilename = json_find_option_cstr2("name",NULL,NULL, g.json.dispatchDepth+1);
  if(!zFilename || !*zFilename){
    json_set_err(FSL_JSON_E_MISSING_ARGS, "Missing 'name' parameter.");
    return;
  }

  if(0==db_int(0,"SELECT 1 FROM filename WHERE name=%Q",zFilename)){
    json_set_err(FSL_JSON_E_RESOURCE_NOT_FOUND, "File entry not found.");
    return;
  }

  zBefore = json_find_option_cstr("before",NULL,"b");
  zAfter = json_find_option_cstr("after",NULL,"a");
  limit = json_find_option_int("limit",NULL,"n", -1);
  zCheckin = json_find_option_cstr("checkin",NULL,"ci");

  if( zCheckin && *zCheckin ){
    char * zU = NULL;
    int rc = name_to_uuid2( zCheckin, "ci", &zU );
    if(rc<=0){
      json_set_err((rc<0) ? FSL_JSON_E_AMBIGUOUS_UUID :
                            FSL_JSON_E_RESOURCE_NOT_FOUND,
                   "Check-in hash %s.", (rc<0) ? "is ambiguous" : "not found");
      return;
    }
    finfo_history_sql(&sql, zFilename,
                      FINFO_HIST_DELETIONS|FINFO_HIST_JSON,
                      zU, 0, 0, limit, 0);
    free(zU);
  }else{
    finfo_history_sql(&sql, zFilename,
                      FINFO_HIST_DELETIONS|FINFO_HIST_JSON,
                      0, zAfter, zBefore, limit, 0);
  }

  json_open_object(pPay, 0);
  json_add_str(pPay, "name", zFilename);
  if( limit > 0 ){
    json_add_int(pPay, "limit", limit);
  }
  /* On deletion, uuid and size stay omitted.  An empty history is []. */
  if( !json_add_sql(pPay, "checkins",
        "SELECT json_group_array(json(obj)) FROM ("
        "  SELECT json_patch(json_patch(json_object("
        "    'checkin', checkin,"
        "    'timestamp', timestamp,"
        "    'user', CAST(user AS TEXT),"
        "    'comment', CAST(comment AS TEXT),"
        "    'state', CASE WHEN isNew THEN 'added'"
        "                  WHEN isDel THEN 'removed'"
        "                  ELSE 'modified' END"
        "  ), CASE WHEN uuid IS NULL THEN '{}'"
        "          ELSE json_object('uuid', uuid) END),"
        "    CASE WHEN isDel THEN '{}'"
        "         ELSE json_object('size', size) END) AS obj"
        "  FROM (%s)"
        ")",
        blob_sql_text(&sql))
  ){
    json_open_array(pPay, "checkins");
    json_close(pPay);
  }
  blob_reset(&sql);
  json_close(pPay);
}
