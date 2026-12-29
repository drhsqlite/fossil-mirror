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
  signed char sort = -1;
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

  blob_append_sql(&sql,
/*0*/   "SELECT b.uuid AS unused,"
/*1*/   "   ci.uuid AS checkin,"
/*2*/   "   (SELECT uuid FROM blob WHERE rid=mlink.fid) AS uuid,"/* Current file uuid */
/*3*/   "   cast(strftime('%%s',event.mtime) AS INTEGER) AS timestamp,"
/*4*/   "   coalesce(event.euser, event.user) AS user,"
/*5*/   "   coalesce(event.ecomment, event.comment) AS comment,"
/*6*/   " (SELECT uuid FROM blob WHERE rid=mlink.pid) AS parent,"  /* Parent file uuid */
/*7*/   "   event.bgcolor AS bgColor,"
/*8*/   " b.size AS size,"
/*9*/   " (mlink.pid<=0) AS isNew,"
/*10*/  " (mlink.fid==0) AS isDel"
        "  FROM filename, event, blob ci,"
        "       mlink LEFT JOIN blob b ON b.rid=mlink.fid"
        " WHERE filename.name=%Q"
        "   AND mlink.fnid=filename.fnid"
        /* A deletion, but not one relative to the other parent of a merge */
        "   AND (b.rid IS NOT NULL OR (mlink.fid=0 AND NOT mlink.isaux))"
        "   AND event.objid=mlink.mid"
        "   AND event.objid=ci.rid",
        zFilename
               );

  if( zCheckin && *zCheckin ){
    char * zU = NULL;
    int rc = name_to_uuid2( zCheckin, "ci", &zU );
    /*printf("zCheckin=[%s], zU=[%s]", zCheckin, zU);*/
    if(rc<=0){
      json_set_err((rc<0) ? FSL_JSON_E_AMBIGUOUS_UUID :
                            FSL_JSON_E_RESOURCE_NOT_FOUND,
                   "Check-in hash %s.", (rc<0) ? "is ambiguous" : "not found");
      blob_reset(&sql);
      return;
    }
    blob_append_sql(&sql, " AND ci.uuid='%q'", zU);
    free(zU);
  }else{
    if( zAfter && *zAfter ){
      blob_append_sql(&sql, " AND event.mtime>=julianday('%q')", zAfter);
      sort = 1;
    }else if( zBefore && *zBefore ){
      blob_append_sql(&sql, " AND event.mtime<=julianday('%q')", zBefore);
    }
  }

  blob_append_sql(&sql," ORDER BY event.mtime %s /*sort*/",
                        (sort>0 ? "ASC" : "DESC"));
  if( limit > 0 ){
    blob_append_sql(&sql, " LIMIT %d", limit);
  }
  /*printf("SQL=\n%s\n",blob_str(&sql));*/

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
