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
#include "json_timeline.h"

#if INTERFACE
#include "json_detail.h"
#endif

static void json_timeline_branch(Json *pPay);
static void json_timeline_ci(Json *pPay);
static void json_timeline_ticket(Json *pPay);
/*
** Mapping of /json/timeline/XXX commands/paths to callbacks.
*/
static const JsonPageDef JsonPageDefs_Timeline[] = {
/* the short forms are only enabled in CLI mode, to avoid
   that we end up with HTTP clients using 3 different names
   for the same requests.
*/
{"branch", json_timeline_branch, 0},
{"checkin", json_timeline_ci, 0},
{"event" /* old name for technotes */, json_timeline_event, 0},
{"technote", json_timeline_event, 0},
{"ticket", json_timeline_ticket, 0},
{"wiki", json_timeline_wiki, 0},
/* Last entry MUST have a NULL name. */
{NULL,NULL,0}
};


/*
** Implements the /json/timeline family of pages/commands. Far from
** complete.
**
*/
void json_page_timeline(Json *pPay){
#if 0
  /* The original timeline code does not require 'h' access,
     but it arguably should. For JSON mode i think one could argue
     that History permissions are required.
  */
  if(! g.perm.Hyperlink && !g.perm.Read ){
    json_set_err(FSL_JSON_E_DENIED, "Timeline requires 'h' or 'o' access.");
    return;
  }
#endif
  json_page_dispatch_helper(JsonPageDefs_Timeline, pPay);
}

/*
** Create a temporary table suitable for storing timeline data.
*/
static void json_timeline_temp_table(void){
  /* Field order MUST match that from json_timeline_query()!!! */
  static const char zSql[] =
    @ CREATE TEMP TABLE IF NOT EXISTS json_timeline(
    @   sortId INTEGER PRIMARY KEY,
    @   rid INTEGER,
    @   uuid TEXT,
    @   mtime INTEGER,
    @   timestampString TEXT,
    @   comment TEXT,
    @   user TEXT,
    @   isLeaf BOOLEAN,
    @   bgColor TEXT,
    @   eventType TEXT,
    @   tagId INTEGER,
    @   brief TEXT
    @ )
  ;
  db_multi_exec("%s", zSql /*safe-for-%s*/);
}

/*
** Return a pointer to a constant string that forms the basis
** for a timeline query for the JSON interface. It MUST NOT
** be used in a formatted string argument.
*/
char const * json_timeline_query(void){
  /* Field order MUST match that from json_timeline_temp_table()!!! */
  static const char zBaseSql[] =
    @ SELECT
    @   NULL,
    @   blob.rid,
    @   uuid,
    @   CAST(strftime('%s',event.mtime) AS INTEGER),
    @   datetime(event.mtime),
    @   coalesce(ecomment, comment),
    @   coalesce(euser, user),
    @   blob.rid IN leaf,
    @   bgcolor,
    @   event.type,
    @   tagid as tagId,
    @   brief as brief
    @  FROM event JOIN blob
    @ WHERE blob.rid=event.objid
  ;
  return zBaseSql;
}

/*
** Internal helper to append query information if the
** "tag" or "branch" request properties (CLI: --tag/--branch)
** are set. Limits the query to a particular branch/tag.
**
** tag works like HTML mode's "t" option and branch works like HTML
** mode's "r" option. They are very similar, but subtly different -
** tag mode shows only entries with a given tag but branch mode can
** also reveal some with "related" tags (meaning they were merged into
** the requested branch, or back).
**
** pSql is the target blob to append the query [subset]
** to.
**
** Returns a positive value if it modifies pSql, 0 if it
** does not. It returns a negative value if the tag
** provided to the request was not found (pSql is not modified
** in that case).
**
** On success the "tag" or "branch" property of the payload is set to
** the tag/branch name found in the request.
**
** Only one of "tag" or "branch" modes will work at a time, and if
** both are specified, which one takes precedence is unspecified.
*/
static signed char json_timeline_add_tag_branch_clause(Blob *pSql,
                                                       Json *pPay){
  char const * zTag = NULL;
  char const * zBranch = NULL;
  char const * zMiOnly = NULL;
  char const * zUnhide = NULL;
  int tagid = 0;
  if(! g.perm.Read ){
    return 0;
  }
  zTag = json_find_option_cstr("tag",NULL,NULL);
  if(!zTag || !*zTag){
    zBranch = json_find_option_cstr("branch",NULL,NULL);
    if(!zBranch || !*zBranch){
      return 0;
    }
    zTag = zBranch;
    zMiOnly = json_find_option_cstr("mionly",NULL,NULL);
  }
  zUnhide = json_find_option_cstr("unhide",NULL,NULL);
  tagid = db_int(0, "SELECT tagid FROM tag WHERE tagname='sym-%q'",
                 zTag);
  if(tagid<=0){
    return -1;
  }
  json_add_str(pPay, zBranch ? "branch" : "tag", zTag);
  blob_appendf(pSql,
               " AND ("
               " EXISTS(SELECT 1 FROM tagxref"
               "        WHERE tagid=%d AND tagtype>0 AND rid=blob.rid)",
               tagid);
  if(!zUnhide){
    blob_appendf(pSql,
               " AND NOT EXISTS(SELECT 1 FROM plink "
               "    JOIN tagxref ON rid=blob.rid"
               "    WHERE tagid=%d AND tagtype>0 AND rid=blob.rid)",
               TAG_HIDDEN);
  }
  if(zBranch){
    /* from "r" flag code in page_timeline().*/
    blob_appendf(pSql,
                 " OR EXISTS(SELECT 1 FROM plink JOIN tagxref ON rid=cid"
                 "    WHERE tagid=%d AND tagtype>0 AND pid=blob.rid)",
                 tagid);
    if( !zUnhide ){
      blob_appendf(pSql,
                 " AND NOT EXISTS(SELECT 1 FROM plink JOIN tagxref ON rid=cid"
                 "    WHERE tagid=%d AND tagtype>0 AND pid=blob.rid)",
                 TAG_HIDDEN);
    }
    if( zMiOnly==0 ){
      blob_appendf(pSql,
                 " OR EXISTS(SELECT 1 FROM plink JOIN tagxref ON rid=pid"
                 "    WHERE tagid=%d AND tagtype>0 AND cid=blob.rid)",
                 tagid);
      if( !zUnhide ){
        blob_appendf(pSql,
                 " AND NOT EXISTS(SELECT 1 FROM plink JOIN tagxref ON rid=pid"
                 "    WHERE tagid=%d AND tagtype>0 AND cid=blob.rid)",
                 TAG_HIDDEN);
      }
    }
  }
  blob_append(pSql," ) ",3);
  return 1;
}
/*
** Helper for the timeline family of functions.  Possibly appends 1
** AND clause and an ORDER BY clause to pSql, depending on the state
** of the "after" ("a") or "before" ("b") environment parameters.
** This function gives "after" precedence over "before", and only
** applies one of them.
**
** Returns -1 if it adds a "before" clause, 1 if it adds
** an "after" clause, and 0 if adds only an order-by clause.
*/
static signed char json_timeline_add_time_clause(Blob *pSql){
  char const * zAfter = NULL;
  char const * zBefore = NULL;
  int rc = 0;
  zAfter = json_find_option_cstr("after",NULL,"a");
  zBefore = zAfter ? NULL : json_find_option_cstr("before",NULL,"b");

  if(zAfter&&*zAfter){
    while( fossil_isspace(*zAfter) ) ++zAfter;
    blob_appendf(pSql,
                 " AND event.mtime>=(SELECT julianday(%Q,fromLocal())) "
                 " ORDER BY event.mtime ASC ",
                 zAfter);
    rc = 1;
  }else if(zBefore && *zBefore){
    while( fossil_isspace(*zBefore) ) ++zBefore;
    blob_appendf(pSql,
                 " AND event.mtime<=(SELECT julianday(%Q,fromLocal())) "
                 " ORDER BY event.mtime DESC ",
                 zBefore);
    rc = -1;
  }else{
    blob_append(pSql, " ORDER BY event.mtime DESC ", -1);
    rc = 0;
  }
  return rc;
}

/*
** Tries to figure out a timeline query length limit base on
** environment parameters. If it can it returns that value,
** else it returns some statically defined default value.
**
** Never returns a negative value. 0 means no limit.
*/
static int json_timeline_limit(int defaultLimit){
  int limit = -1;
  if(!g.isHTTP){/* CLI mode */
    char const * arg = find_option("limit","n",1);
    if(arg && *arg){
      limit = atoi(arg);
    }
  }
  if( (limit<0) && fossil_has_json() ){
    limit = json_getenv_int("limit",-1);
  }
  return (limit<0) ? defaultLimit : limit;
}

/*
** Internal helper for the json_timeline_EVENTTYPE() family of
** functions. zEventType must be one of (ci, e, t, w). Fills the table
** json_timeline, and starts the payload object with properties which
** reflect the options of the request.
**
** Returns 0 on success. On error it sets g.json's error state.
*/
static int json_timeline_begin(const char *zEventType, Json *pPay){
  Blob sql = empty_blob;
  Stmt q = empty_Stmt;
  int limit;
  json_open_object(pPay, 0);
  json_timeline_temp_table();
  blob_append(&sql, "INSERT OR IGNORE INTO json_timeline ", -1);
  blob_append(&sql, json_timeline_query(), -1 );
  blob_appendf(&sql, " AND event.type IN(%Q) ", zEventType);
  if( json_timeline_add_tag_branch_clause(&sql, pPay) < 0 ){
    blob_reset(&sql);
    return json_set_err(FSL_JSON_E_INVALID_ARGS,
                        "Query initialization failed.");
  }
  json_timeline_add_time_clause(&sql);
  limit = json_timeline_limit(20);
  if(limit>0){
    blob_appendf(&sql,"LIMIT %d ",limit);
  }
  json_add_int(pPay, "limit", limit);
  db_multi_exec("%s", blob_str(&sql) /*safe-for-%s*/);
  blob_reset(&sql);
  db_prepare(&q, "SELECT rid FROM json_timeline ORDER BY rowid");
  timeline_rid_load(&q, 0);
  db_finalize(&q);
  return 0;
}


/*
** If any files are associated with the given rid, an array containing
** information about them is added. If no files are associated with it
** then nothing is.
**
** flags may optionally be a bitmask of json_get_changed_files flags,
** or 0 for defaults.
*/
static void json_urlencode_sqlfunc(
  sqlite3_context *context,
  int argc,
  sqlite3_value **argv
){
  char *z;
  (void)argc;
  z = mprintf("%T", sqlite3_value_text(argv[0]));
  sqlite3_result_text(context, z, -1, fossil_free);
}

void json_add_changed_files(Json *p, const char *zKey, int rid, int flags){
  static int once = 0;
  int bParent = (flags & json_get_changed_files_ELIDE_PARENT)!=0;
  if( !once ){
    sqlite3_create_function(g.db, "urlencode", 1,
                            SQLITE_UTF8|SQLITE_INNOCUOUS, 0,
                            json_urlencode_sqlfunc, 0, 0);
    once = 1;
  }
  json_add_sql(p, zKey,
    "SELECT CASE WHEN count(*)=0 THEN NULL ELSE json_group_array(json(obj)) END"
    " FROM ("
    "  SELECT json_patch(json_patch(json_patch("
    "    json_object("
    "      'name', name,"
    "      'size', coalesce(size,0),"
    "      'state', CASE WHEN isnew THEN 'added'"
    "                    WHEN isdel THEN 'removed'"
    "                    ELSE 'modified' END),"
    "    CASE WHEN uuid IS NULL THEN '{}'"
    "         ELSE json_object('uuid', uuid) END),"
    "    CASE WHEN %d AND NOT isnew AND parent IS NOT NULL"
    "         THEN json_object('parent', parent) ELSE '{}' END),"
    "    CASE WHEN isdel THEN '{}'"
    "         ELSE json_object('downloadPath',"
    "              '/raw/'||urlencode(name)||'?name='||uuid) END)"
    "  AS obj"
    "  FROM ("
    "    SELECT (pid<=0) AS isnew,"
    "           (fid==0) AS isdel,"
    "           (SELECT name FROM filename WHERE fnid=mlink.fnid) AS name,"
    "           (SELECT uuid FROM blob WHERE rid=fid) AS uuid,"
    "           (SELECT uuid FROM blob WHERE rid=pid) AS parent,"
    "           blob.size AS size"
    "      FROM mlink"
    "      LEFT JOIN blob ON blob.rid=fid"
    "     WHERE mid=%d AND pid!=fid"
    "       AND NOT mlink.isaux"
    "     ORDER BY name"
    "  )"
    ")",
    bParent, rid);
}

static void json_timeline_branch(Json *pPay){
  Blob sql = empty_blob;
  Stmt q = empty_Stmt;
  int limit = 0;
  if(!g.perm.Read){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'o' permissions.");
    return;
  }
  blob_append(&sql,
              "SELECT"
              "  blob.rid AS rid,"
              "  uuid AS uuid,"
              "  CAST(strftime('%s',event.mtime) AS INTEGER) as timestamp,"
              "  coalesce(ecomment, comment) as comment,"
              "  coalesce(euser, user) as user,"
              "  blob.rid IN leaf as isLeaf,"
              "  bgcolor as bgColor,"
              "  (SELECT CASE WHEN count(*)=0 THEN NULL"
              "          ELSE json_group_array(substr(tagname,5)) END"
              "     FROM tagxref, tag"
              "    WHERE tagxref.rid=blob.rid AND tagxref.tagtype>0"
              "      AND tag.tagid=tagxref.tagid"
              "      AND tag.tagname GLOB 'sym-*') AS tags"
              " FROM event JOIN blob"
              " WHERE blob.rid=event.objid",
              -1);

  blob_append_sql(&sql,
               " AND event.type='ci'"
               " AND blob.rid IN (SELECT rid FROM tagxref"
               "  WHERE tagtype>0 AND tagid=%d AND srcid!=0)"
               " ORDER BY event.mtime DESC",
               TAG_BRANCH);
  limit = json_timeline_limit(20);
  if(limit>0){
    blob_append_sql(&sql," LIMIT %d ",limit);
  }
  json_open_object(pPay, 0);
  if(limit>0){
    json_add_int(pPay, "limit", limit);
  }
  db_prepare(&q, "%s", blob_sql_text(&sql));
  timeline_rid_load(&q, 0);
  db_finalize(&q);
  /* isLeaf is a JSON boolean.  Empty tags stay omitted, as json_add_tags()
  ** did.  An empty timeline is [].  Row order is timeline_rid.seq. */
  if( !json_add_sql(pPay, "timeline",
        "SELECT json_group_array(json(obj)) FROM ("
        "  SELECT json_patch(json_object("
        "    'uuid', uuid,"
        "    'timestamp', timestamp,"
        "    'comment', CAST(comment AS TEXT),"
        "    'user', CAST(user AS TEXT),"
        "    'isLeaf', json(iif(isLeaf,'true','false')),"
        "    'bgColor', bgColor"
        "  ), CASE WHEN tags IS NULL THEN '{}'"
        "          ELSE json_object('tags', json(tags)) END) AS obj"
        "  FROM (%s) AS br JOIN timeline_rid ON timeline_rid.rid=br.rid"
        "  ORDER BY timeline_rid.seq"
        ")",
        blob_sql_text(&sql))
  ){
    json_open_array(pPay, "timeline");
    json_close(pPay);
  }
  json_close(pPay);
  blob_reset(&sql);
}

/*
** Implementation of /json/timeline/ci.
**
** Still a few TODOs (like figuring out how to structure
** inheritance info).
*/
static void json_timeline_ci(Json *pPay){
  int verboseFlag;
  Stmt q = empty_Stmt;
  char warnRowToJsonFailed = 0;
  if( !g.perm.Hyperlink ){
    /* Reminder to self: HTML impl requires 'o' (Read)
       rights.
    */
    json_set_err( FSL_JSON_E_DENIED, "Check-in timeline requires 'h' access." );
    return;
  }
  verboseFlag = json_find_option_bool("verbose",NULL,"v",0);
  if( !verboseFlag ){
    verboseFlag = json_find_option_bool("files",NULL,"f",0);
  }
  if( json_timeline_begin("ci", pPay) ) return;
  db_prepare(&q, "SELECT "
             " rid AS rid"
             " FROM timeline_rid"
             " ORDER BY seq");
  json_open_array(pPay, "timeline");
  while( (SQLITE_ROW == db_step(&q) )){
    if( !json_add_checkin(pPay, 0, db_column_int(&q,0), verboseFlag)
     && !warnRowToJsonFailed
    ){
      warnRowToJsonFailed = 1;
      json_warn( FSL_JSON_W_ROW_TO_JSON_FAILED,
              "Could not convert at least one timeline result row to JSON." );
    }
  }
  db_finalize(&q);
  json_close(pPay);
  json_close(pPay);
}

/*
** Implementation of /json/timeline/event.
**
*/
void json_timeline_event(Json *pPay){
  /* This code is 95% the same as json_timeline_ci(), by the way. */
  if( !g.perm.RdWiki ){
    json_set_err( FSL_JSON_E_DENIED, "Event timeline requires 'j' access.");
    return;
  }
  if( json_timeline_begin("e", pPay) ) return;
  json_add_sql(pPay, "timeline",
             "SELECT json_group_array(json_object("
             /* For events, the name is generally more useful than
                the uuid, but the uuid is unambiguous and can be used
                with commands like 'artifact'. */
             "  'name', substr((SELECT tagname FROM tag AS tn"
             "    WHERE tn.tagid=json_timeline.tagId"
             "    AND tagname LIKE 'event-%%'),7),"
             "  'uuid', uuid,"
             "  'timestamp', mtime,"
             "  'comment', comment,"
             "  'user', user,"
             "  'eventType', eventType"
             ") ORDER BY timeline_rid.seq)"
             " FROM json_timeline JOIN timeline_rid"
             "   ON timeline_rid.rid=json_timeline.rid");
  json_close(pPay);
}

/*
** Implementation of /json/timeline/wiki.
**
*/
void json_timeline_wiki(Json *pPay){
  /* This code is 95% the same as json_timeline_ci(), by the way. */
  if( !g.perm.RdWiki && !g.perm.Read ){
    json_set_err( FSL_JSON_E_DENIED,
                  "Wiki timeline requires 'o' or 'j' access.");
    return;
  }
  if( json_timeline_begin("w", pPay) ) return;
  json_add_sql(pPay, "timeline",
             "SELECT json_group_array(json_object("
             "  'uuid', uuid,"
             "  'timestamp', mtime,"
             "  'comment', comment,"
             "  'user', user,"
             "  'eventType', eventType"
             ") ORDER BY timeline_rid.seq)"
             " FROM json_timeline JOIN timeline_rid"
             "   ON timeline_rid.rid=json_timeline.rid");
  json_close(pPay);
}

/*
** Implementation of /json/timeline/ticket.
**
*/
static void json_timeline_ticket(Json *pPay){
  /* This code is 95% the same as json_timeline_ci(), by the way. */
  Stmt q = empty_Stmt;
  if( !g.perm.RdTkt && !g.perm.Read ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Ticket timeline requires 'o' or 'r' access.");
    return;
  }
  if( json_timeline_begin("t", pPay) ) return;
  /*
    REMINDER/FIXME(?): we have both uuid (the change uuid?)  and
    ticketUuid (the actual ticket). This is different from the wiki
    timeline, where we only have the wiki page uuid.
   */
  db_prepare(&q, "SELECT json_timeline.rid AS rid,"
             " uuid AS uuid,"
             " mtime AS timestamp,"
#if 0
             " timestampString AS timestampString,"
#endif
             " user AS user,"
             " eventType AS eventType,"
             " comment AS comment,"
             " brief AS briefComment"
             " FROM json_timeline JOIN timeline_rid"
             "   ON timeline_rid.rid=json_timeline.rid"
             " ORDER BY timeline_rid.seq");
  json_open_array(pPay, "timeline");
  while( (SQLITE_ROW == db_step(&q) )){
    int i;
    Manifest *pMan = manifest_get(db_column_int(&q,0), CFTYPE_TICKET, 0);
    if(!pMan){
      /* this might be an attachment? I'm seeing this with
         rid 15380, uuid [1292fef05f2472108].

         /json/artifact/1292fef05f2472108 returns not-found,
         probably because we haven't added artifact/ticket
         yet(?).
      */
      continue;
    }
    json_open_object(pPay, 0);
    for(i=0; i<db_column_count(&q); i++){
      json_add_column(pPay, db_column_name(&q, i), q.pStmt, i);
    }
    /* FIXME: certainly there's a more efficient way for use to get
       the ticket UUIDs?
    */
    json_add_str(pPay, "ticketUuid", pMan->zTicketUuid);
    json_close(pPay);
    manifest_destroy(pMan);
  }
  db_finalize(&q);
  json_close(pPay);
  json_close(pPay);
}
