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
#include "json_tag.h"

#if INTERFACE
#include "json_detail.h"
#endif


static void json_tag_add(Json *pPay);
static void json_tag_cancel(Json *pPay);
static void json_tag_find(Json *pPay);
static void json_tag_list(Json *pPay);
static const char *json_tag_prefix(const char *zCheckin, int fRaw);
/*
** Mapping of /json/tag/XXX commands/paths to callbacks.
*/
static const JsonPageDef JsonPageDefs_Tag[] = {
{"add", json_tag_add, 0},
{"cancel", json_tag_cancel, 0},
{"find", json_tag_find, 0},
{"list", json_tag_list, 0},
/* Last entry MUST have a NULL name. */
{NULL,NULL,0}
};

/*
** Implements the /json/tag family of pages/commands.
**
*/
void json_page_tag(Json *pPay){
  json_page_dispatch_helper(JsonPageDefs_Tag, pPay);
}

/*
** CLI "tag add" and "tag cancel" prefix "sym-" only on check-ins.
** Wiki, ticket, and event tags keep the name the client sent, unless
** --raw stores every name as given.
*/
static const char *json_tag_prefix(const char *zCheckin, int fRaw){
  int rid;
  if( fRaw ) return "";
  rid = symbolic_name_to_rid(zCheckin, "*");
  if( rid>0 && whatis_rid_type(rid)==CFTYPE_MANIFEST ) return "sym-";
  return "";
}


/*
** Impl of /json/tag/add.
*/
static void json_tag_add(Json *pPay){
  char const * zName = NULL;
  char const * zCheckin = NULL;
  char fRaw = 0;
  char fPropagate = 0;
  char const * zValue = NULL;
  const char *zPrefix = NULL;

  if( !g.perm.Write ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'i' permissions.");
    return;
  }
  fRaw = json_find_option_bool("raw",NULL,NULL,0);
  fPropagate = json_find_option_bool("propagate",NULL,NULL,0);
  zName = json_find_option_cstr("name",NULL,NULL);
  if(!zName || !*zName){
    if(!fossil_has_json()){
      zName = json_command_arg(3);
    }
    if(!zName || !*zName){
      json_set_err(FSL_JSON_E_MISSING_ARGS,
                   "'name' parameter is missing.");
      return;
    }
  }

  zCheckin = json_find_option_cstr("checkin",NULL,NULL);
  if( !zCheckin ){
    if(!fossil_has_json()){
      zCheckin = json_command_arg(4);
    }
    if(!zCheckin || !*zCheckin){
      json_set_err(FSL_JSON_E_MISSING_ARGS,
                   "'checkin' parameter is missing.");
      return;
    }
  }


  zValue = json_find_option_cstr("value",NULL,NULL);
  if(!zValue && !fossil_has_json()){
    zValue = json_command_arg(5);
  }

  zPrefix = json_tag_prefix(zCheckin, fRaw);
  db_begin_transaction();
  tag_add_artifact(zPrefix, zName, zCheckin, zValue,
                   1+fPropagate,NULL/*DateOvrd*/,NULL/*UserOvrd*/);
  db_end_transaction(0);

  json_open_object(pPay, 0);
  json_add_str(pPay, "name", zName);
  json_add_str_or_null(pPay, "value", zValue && zValue[0] ? zValue : 0);
  json_add_bool(pPay, "propagate", fPropagate);
  json_add_bool(pPay, "raw", fRaw);
  {
    Blob uu = empty_blob;
    blob_append(&uu, zName, -1);
    if( name_to_uuid(&uu, 9, "*")!=0 ){
      json_set_err(FSL_JSON_E_UNKNOWN,
                   "Could not convert name back to artifact hash!");
    }else{
      json_add_str(pPay, "appliedTo", blob_str(&uu));
    }
    blob_reset(&uu);
  }
  json_close(pPay);
}


/*
** Impl of /json/tag/cancel.
*/
static void json_tag_cancel(Json *pPay){
  char const * zName = NULL;
  char const * zCheckin = NULL;
  char fRaw = 0;
  const char *zPrefix = NULL;

  if( !g.perm.Write ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'i' permissions.");
    return;
  }

  fRaw = json_find_option_bool("raw",NULL,NULL,0);
  zName = json_find_option_cstr("name",NULL,NULL);
  if(!zName || !*zName){
    if(!fossil_has_json()){
      zName = json_command_arg(3);
    }
    if(!zName || !*zName){
      json_set_err(FSL_JSON_E_MISSING_ARGS,
                   "'name' parameter is missing.");
      return;
    }
  }

  zCheckin = json_find_option_cstr("checkin",NULL,NULL);
  if( !zCheckin ){
    if(!fossil_has_json()){
      zCheckin = json_command_arg(4);
    }
    if(!zCheckin || !*zCheckin){
      json_set_err(FSL_JSON_E_MISSING_ARGS,
                   "'checkin' parameter is missing.");
      return;
    }
  }
  /* FIXME?: verify that the tag is currently active. We have no real
     error case unless we do that.
  */
  zPrefix = json_tag_prefix(zCheckin, fRaw);
  db_begin_transaction();
  tag_add_artifact(zPrefix, zName, zCheckin, NULL, 0, 0, 0);
  db_end_transaction(0);
}


/*
** Impl of /json/tag/find.
*/
static void json_tag_find(Json *pPay){
  char const * zName = NULL;
  char const * zType = NULL;
  char const * zType2 = NULL;
  char fRaw = 0;
  Blob sql = empty_blob;
  int limit = 0;
  int tagid = 0;

  if( !g.perm.Read ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'o' permissions.");
    return;
  }
  zName = json_find_option_cstr("name",NULL,NULL);
  if(!zName || !*zName){
    if(!fossil_has_json()){
      zName = json_command_arg(3);
    }
    if(!zName || !*zName){
      json_set_err(FSL_JSON_E_MISSING_ARGS,
                   "'name' parameter is missing.");
      return;
    }
  }
  zType = json_find_option_cstr("type",NULL,"t");
  if(!zType || !*zType){
    zType = "*";
    zType2 = zType;
  }else{
    switch(*zType){
      case 'c': zType = "ci"; zType2 = "checkin"; break;
      case 'e': zType = "e"; zType2 = "event"; break;
      case 'w': zType = "w"; zType2 = "wiki"; break;
      case 't': zType = "t"; zType2 = "ticket"; break;
    }
  }

  limit = json_find_option_int("limit",NULL,"n",0);
  fRaw = json_find_option_bool("raw",NULL,NULL,0);

  json_open_object(pPay, 0);
  json_add_str(pPay, "name", zName);
  json_add_bool(pPay, "raw", fRaw);
  json_add_str(pPay, "type", zType2);
  json_add_int(pPay, "limit", limit);

  if( fRaw ){
    tagid = db_int(0, "SELECT tagid FROM tag WHERE tagname=%Q", zName);
  }else{
    tagid = db_int(0,
      "SELECT tagid FROM tag WHERE tagname IN ("
      "  %Q, 'sym-'||%Q, 'wiki-'||%Q, 'tkt-'||%Q, 'event-'||%Q"
      ") LIMIT 1",
      zName, zName, zName, zName, zName);
  }
  if( tagid<=0 ){
    json_add_null(pPay, "artifacts");
    json_close(pPay);
    json_warn(FSL_JSON_W_TAG_NOT_FOUND, "Tag not found.");
    return;
  }

  if( fRaw ){
    blob_append_sql(&sql,
               "SELECT blob.uuid AS uuid FROM tagxref, blob"
               " WHERE tagid=(SELECT tagid FROM tag WHERE tagname=%Q)"
               "   AND tagxref.tagtype>0"
               "   AND blob.rid=tagxref.rid",
               zName);
    if( limit>0 ) blob_append_sql(&sql, " LIMIT %d", limit);
    if( !json_add_sql(pPay, "artifacts",
          "SELECT CASE WHEN count(*)=0 THEN NULL"
          " ELSE json_group_array(uuid) END FROM (%s)",
          blob_sql_text(&sql))
    ){
      json_add_null(pPay, "artifacts");
    }
  }else{
    blob_append_sql(&sql,
      "SELECT"
      "   uuid AS uuid,"
      "   cast(strftime('%%s',event.mtime) as int) AS timestamp,"
      "   coalesce(ecomment,comment) AS comment,"
      "   coalesce(euser,user) AS user,"
      "   CASE event.type"
      "     WHEN 'ci' THEN 'checkin'"
      "     WHEN 'w' THEN 'wiki'"
      "     WHEN 'e' THEN 'event'"
      "     WHEN 't' THEN 'ticket'"
      "     ELSE 'unknown'"
      "   END"
      "   AS eventType"
      " FROM event, blob"
      " WHERE blob.rid=event.objid"
      "  AND event.type GLOB '%q'"
      "  AND blob.rid IN ("
      "    SELECT rid FROM tagxref"
      "      WHERE tagtype>0 AND tagid IN ("
      "        SELECT tagid FROM tag WHERE tagname IN ("
      "          %Q, 'sym-'||%Q, 'wiki-'||%Q, 'tkt-'||%Q, 'event-'||%Q"
      "        )"
      "      )"
      "  )"
      " ORDER BY event.mtime DESC",
      zType, zName, zName, zName, zName, zName);
    if( limit>0 ) blob_append_sql(&sql, " LIMIT %d", limit);
    if( !json_add_sql(pPay, "artifacts",
          "SELECT CASE WHEN count(*)=0 THEN NULL ELSE json_group_array("
          " json_object('uuid',uuid,'timestamp',timestamp,"
          "  'comment',comment,'user',user,'eventType',eventType)"
          ") END FROM (%s)",
          blob_sql_text(&sql))
    ){
      json_add_null(pPay, "artifacts");
    }
  }
  blob_reset(&sql);
  json_close(pPay);
}


/*
** Impl for /json/tag/list
**
** TODOs:
**
** Add -type TYPE (ci, w, e, t)
*/
static void json_tag_list(Json *pPay){
  char const * zCheckin = NULL;
  char fRaw = 0;
  char fTicket = 0;

  if( !g.perm.Read ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'o' permissions.");
    return;
  }

  fRaw = json_find_option_bool("raw",NULL,NULL,0);
  fTicket = json_find_option_bool("includeTickets","tkt","t",0);
  zCheckin = json_find_option_cstr("checkin",NULL,NULL);
  if( !zCheckin ){
    zCheckin = json_command_arg( g.json.dispatchDepth + 1);
    if( !zCheckin ) zCheckin = json_req_payload_str();
  }
  json_open_object(pPay, 0);
  json_add_bool(pPay, "raw", fRaw);
  if( zCheckin ){
    /**
       Tags for a specific check-in. Output format:

       RAW mode:

       {
           "sym-tagname": (value || null),
           ...other tags...
       }

       Non-raw:

       {
          "tagname": (value || null),
          ...other tags...
       }
    */
    int const rid = name_to_rid(zCheckin);
    if(0==rid){
      json_set_err(FSL_JSON_E_UNRESOLVED_UUID,
                   "Could not find artifact for check-in [%s].",
                   zCheckin);
      return;
    }
    json_add_str(pPay, "checkin", zCheckin);
    if( !json_add_sql(pPay, "tags",
          "SELECT CASE WHEN count(*)=0 THEN NULL ELSE json_group_object("
          "  %s,"
          "  CASE WHEN value IS NULL OR value='' THEN NULL ELSE value END"
          "  ORDER BY tagname) END"
          " FROM tagxref, tag"
          " WHERE tagxref.rid=%d AND tagxref.tagid=tag.tagid"
          "   AND tagtype>%d"
          "   AND (%d OR tagname GLOB 'sym-*')",
          fRaw ? "tagname" : "substr(tagname,5)",
          rid,
          fRaw ? -1 : 0,
          fRaw)
    ){
      json_add_null(pPay, "tags");
    }
    json_close(pPay);
    return;
  }else{/* all tags */
    /* Output format:

    RAW mode:

    ["tagname", "sym-tagname2",...]

    Non-raw:

    ["tagname", "tagname2",...]

    i don't really like the discrepancy in the format but this list
    can get really long and (A) most tags don't have values, and (B) i
    don't want to bloat it more. The culprit is really tkt- tags, as
    there is one for each ticket (941 in the main fossil repo as of this
    writing).
    */
    Blob sql = empty_blob;
    blob_append(&sql,
                "SELECT tagname FROM tag"
                " WHERE EXISTS(SELECT 1 FROM tagxref"
                "               WHERE tagid=tag.tagid"
                "                 AND tagtype>0)",
                -1
                );
    if(!fTicket){
      blob_append(&sql, " AND tagname NOT GLOB('tkt-*') ", -1);
    }
    blob_append(&sql,
                " ORDER BY tagname", -1);
    json_add_bool(pPay, "includeTickets", fTicket);
    if( !json_add_sql(pPay, "tags",
          "SELECT CASE WHEN count(*)=0 THEN NULL ELSE json_group_array("
          "  CASE WHEN %d OR rn=1 OR tagname NOT GLOB 'sym-*' THEN tagname"
          "       ELSE substr(tagname,5) END"
          "  ORDER BY tagname) END"
          " FROM (SELECT tagname,"
          "              row_number() OVER (ORDER BY tagname) AS rn"
          "         FROM (%s))",
          fRaw, blob_sql_text(&sql))
    ){
      json_add_null(pPay, "tags");
    }
    blob_reset(&sql);
  }
  json_close(pPay);
}
