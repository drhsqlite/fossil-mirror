#ifdef FOSSIL_ENABLE_JSON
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
#include "json_artifact.h"

#if INTERFACE
#include "json_detail.h"
#endif

/*
** Internal callback for /json/artifact handlers. rid refers to
** the rid of a given type of artifact, and each callback is
** specialized to write a JSON form of one type of artifact.
**
** Implementations may assert() that rid refers to requested artifact
** type, since mismatches in the artifact types come from
** json_page_artifact() as opposed to client data.
**
** pPay is the response payload object, which is open. The callback
** adds the properties to it, except for "type" and "uuid", which come
** after them, and for the artifact object, which comes last. If the
** callback has that object, it writes it to pArtifact.
**
** Returns 0 if there is no such artifact. It may set g.json's error state.
*/
typedef int (*artifact_f)(Json *pPay, Json *pArtifact, int rid);

/*
** Internal per-artifact-type dispatching helper.
*/
typedef struct ArtifactDispatchEntry {
  /**
     Artifact type name, e.g. "checkin", "ticket", "wiki".
   */
  char const * name;

  /**
     JSON construction callback. Creates the contents for the
     payload.artifact property of /json/artifact responses.
  */
  artifact_f func;
} ArtifactDispatchEntry;


/*
** Adds an array holding the parent UUIDs (as strings) of the check-in
** rid, unless it has none.
*/
static void json_add_parents(Json *p, const char *zKey, int rid){
  Stmt q = empty_Stmt;
  int n;
  db_prepare( &q,
              "SELECT uuid FROM plink, blob"
              " WHERE plink.cid=%d AND blob.rid=plink.pid"
              " ORDER BY plink.isprim DESC",
              rid );
  for(n=0; SQLITE_ROW==db_step(&q); n++){
    if( n==0 ) json_open_array(p, zKey);
    json_add_column(p, 0, q.pStmt, 0);
  }
  if( n>0 ) json_close(p);
  db_finalize(&q);
}

/*
** Adds an artifact Object for the given rid, which must refer to a
** Check-in. Returns 0 if there is no such check-in, else 1.
*/
int json_add_checkin(Json *p, const char *zKey, int rid, int showFiles){
  int found = 0;
  Stmt q = empty_Stmt;

  db_prepare(&q,
             "SELECT b.uuid, "
             " cast(strftime('%%s',e.mtime) as int), "
             " strftime('%%s',e.omtime),"
             " e.user, "
             " e.comment"
             " FROM blob b, event e"
             " WHERE b.rid=%d"
             "   AND e.objid=%d",
             rid, rid
             );
  if( db_step(&q)==SQLITE_ROW ){
    const char *zUuid = db_column_text(&q, 0);
    const char *zUser;
    const char *zComment;
    char * zEUser, * zEComment;
    i64 mtime, omtime;
    found = 1;
    json_open_object(p, zKey);
    json_add_str(p, "type", "checkin");
    json_add_str(p, "uuid", zUuid);
    json_add_bool(p, "isLeaf", is_a_leaf(rid));

    mtime = db_column_int64(&q,1);
    json_add_int(p, "timestamp", mtime);
    omtime = db_column_int64(&q,2);
    if(omtime && (omtime!=mtime)){
      json_add_int(p, "originTime", omtime);
    }

    zUser = db_column_text(&q,3);
    zEUser = db_text(0,
                   "SELECT value FROM tagxref WHERE tagid=%d AND rid=%d",
                   TAG_USER, rid);
    if(zEUser){
      json_add_str(p, "user", zEUser);
      if(0!=fossil_strcmp(zEUser,zUser)){
        json_add_str(p, "originUser", zUser);
      }
      free(zEUser);
    }else{
      json_add_str(p, "user", zUser);
    }

    zComment = db_column_text(&q,4);
    zEComment = db_text(0,
                   "SELECT value FROM tagxref WHERE tagid=%d AND rid=%d",
                   TAG_COMMENT, rid);
    if(zEComment){
      json_add_str(p, "comment", zEComment);
      if(0 != fossil_strcmp(zEComment,zComment)){
        json_add_str(p, "originComment", zComment);
      }
      free(zEComment);
    }else{
      json_add_str(p, "comment", zComment);
    }

    json_add_parents(p, "parents", rid);
    json_add_tags(p, "tags", rid);
    if( showFiles ){
      json_add_changed_files(p, "files", rid,
                             json_get_changed_files_ELIDE_PARENT);
    }
    json_close(p);
  }
  db_finalize(&q);
  return found;
}

/*
** Very incomplete/incorrect impl of /json/artifact/TICKET_ID.
*/
static int json_artifact_ticket(Json *pPay, Json *pArtifact, int rid){
  Manifest *pTktChng = NULL;
  if(! g.perm.RdTkt ){
    g.json.resultCode = FSL_JSON_E_DENIED;
    return 0;
  }

  pTktChng = manifest_get(rid, CFTYPE_TICKET, 0);
  if( pTktChng==0 ){
    g.json.resultCode = FSL_JSON_E_MANIFEST_READ_FAILED;
    return 0;
  }
  json_open_object(pArtifact, 0);
  json_add_str(pArtifact, "eventType", "ticket");
  json_add_str(pArtifact, "uuid", pTktChng->zTicketUuid);
  json_add_str(pArtifact, "user", pTktChng->zUser);
  json_add_julian(pArtifact, "timestamp", pTktChng->rDate);
  json_close(pArtifact);
  manifest_destroy(pTktChng);
  return 1;
}

/*
** Internal helper which returns:
**
** If the "format" (CLI: -f) flag is set function returns the same as
** json_wiki_get_content_format_flag(), else it returns true (non-0)
** if either the includeContent (HTTP) or -content|-c boolean flags
** (CLI) are set.
*/
static int json_artifact_get_content_format_flag(void){
  enum { MagicValue = -9 };
  int contentFormat = json_wiki_get_content_format_flag(MagicValue);
  if(MagicValue == contentFormat){
    contentFormat = json_find_option_bool("includeContent",
                                     "content","c",0) /* deprecated */ ? -1 : 0;
  }
  return contentFormat;
}

/*
** Sub-impl of /json/artifact for wiki pages.
*/
static int json_artifact_wiki(Json *pPay, Json *pArtifact, int rid){
  if( ! g.perm.RdWiki ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'j' privileges.");
    return 0;
  }
  return json_add_wiki_page(pArtifact, 0, rid,
                            json_artifact_get_content_format_flag());
}

/*
** Internal helper for routines which add a "status" flag to file
** artifact data. isNew and isDel should be the "is this object new?"
** and "is this object removed?" flags of the underlying query.  This
** function returns a static string from the set (added, removed,
** modified), depending on the combination of the two args.
**
** Reminder to self: (mlink.pid<=0) AS isNew, (mlink.fid==0) AS isDel.
** mlink.pid is -1 for a file that a merge added.
*/
char const * json_artifact_status_to_string( char isNew, char isDel ){
  return isNew
    ? "added"
    : (isDel
       ? "removed"
       : "modified");
}

/*
** Sub-impl of /json/artifact for files.
*/
static int json_artifact_file(Json *pPay, Json *pArtifact, int rid){
  Stmt q = empty_Stmt;
  int contentFormat;
  i64 contentSize = -1;
  char * parentUuid;
  if( ! g.perm.Read ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'o' privileges.");
    return 0;
  }

  contentFormat = json_artifact_get_content_format_flag();
  if( 0 != contentFormat ){
    Blob content = empty_blob;
    const char *zMime;
    char const * zFormat = (contentFormat<1) ? "raw" : "html";
    content_get(rid, &content);
    zMime = mimetype_from_content(&content);
    json_add_str(pPay, "contentType", zMime ? zMime : "text/plain");
    if(!zMime){/* text/plain */
      if(0 < blob_size(&content)){
        if( 0 < contentFormat ){/*HTML-size it*/
          Blob html = empty_blob;
          wiki_convert(&content, &html, 0);
          assert( blob_size(&content) < blob_size(&html) );
          blob_swap( &html, &content );
          assert( blob_size(&content) > blob_size(&html) );
          blob_reset( &html );
        }/*else as-is*/
      }
      json_add_str(pPay, "content", blob_str(&content));
    }/*else binary: ignore*/
    contentSize = blob_size(&content);
    json_add_int(pPay, "contentSize", contentSize);
    json_add_str(pPay, "contentFormat", zFormat);
    blob_reset(&content);
  }
  contentSize = db_int64(-1, "SELECT size FROM blob WHERE rid=%d", rid);
  assert( -1 < contentSize );
  json_add_int(pPay, "size", contentSize);

  parentUuid = db_text(NULL,
                       "SELECT DISTINCT p.uuid "
                       "FROM blob p, blob f, mlink m "
                       "WHERE m.pid=p.rid "
                       "AND m.fid=f.rid "
                       "AND f.rid=%d",
                       rid
                       );
  if(parentUuid){
    json_add_str(pPay, "parent", parentUuid);
    fossil_free(parentUuid);
  }

  /* Find check-ins associated with this file... */
  db_prepare(&q,
      "SELECT filename.name AS name, "
      "  cast(strftime('%%s',event.mtime) as int) AS timestamp,"
      "  coalesce(event.ecomment,event.comment) as comment,"
      "  coalesce(event.euser,event.user) as user,"
      "  b.uuid as checkin, "
      "  coalesce((SELECT value FROM tagxref"
                      "  WHERE tagid=%d AND tagtype>0 AND "
                      " rid=mlink.mid),'trunk') as branch,"
      "  (mlink.pid<=0) AS isNew,"
      "  (mlink.fid==0) AS isDel"
      "  FROM mlink, filename, event, blob a, blob b"
      " WHERE filename.fnid=mlink.fnid"
      "   AND event.objid=mlink.mid"
      "   AND a.rid=mlink.fid"
      "   AND b.rid=mlink.mid"
      "   AND mlink.fid=%d"
      "   ORDER BY filename.name, event.mtime",
      TAG_BRANCH, rid
    );
  json_open_array(pPay, "checkins");
  while( SQLITE_ROW==db_step(&q) ){
    json_open_object(pPay, 0);
    json_add_column(pPay, "name", q.pStmt, 0);
    json_add_column(pPay, "timestamp", q.pStmt, 1);
    json_add_column(pPay, "comment", q.pStmt, 2);
    json_add_column(pPay, "user", q.pStmt, 3);
    json_add_column(pPay, "checkin", q.pStmt, 4);
    json_add_column(pPay, "branch", q.pStmt, 5);
    json_add_str(pPay, "state",
                 json_artifact_status_to_string(db_column_int(&q, 6),
                                                db_column_int(&q, 7)));
    json_close(pPay);
  }
  json_close(pPay);
  db_finalize(&q);
  return 1;
}

/*
** Internal mapping of /json/artifact/FOO commands/callbacks, except for
** check-ins.
*/
static const ArtifactDispatchEntry ArtifactDispatchList[] = {
{"file", json_artifact_file},
/*{"tag", NULL}, //impl missing */
/*{"technote", NULL}, //impl missing */
{"ticket", json_artifact_ticket},
{"wiki", json_artifact_wiki},
/* Final entry MUST have a NULL name. */
{NULL,NULL}
};

/*
** Impl of /json/artifact. This basically just determines the type of
** an artifact and forwards the real work to another function.
*/
void json_page_artifact(Json *pPay){
  char const * zName = NULL;
  char const * zType = NULL;
  char const * zUuid = NULL;
  Blob uuid = empty_blob;
  int rc;
  int rid = 0;
  ArtifactDispatchEntry const * dispatcher = &ArtifactDispatchList[0];
  zName = json_find_option_cstr2("name", NULL, NULL, g.json.dispatchDepth+1);
  if(!zName || !*zName) {
    json_set_err(FSL_JSON_E_MISSING_ARGS,
                 "Missing 'name' argument.");
    return;
  }

  if( validate16(zName, strlen(zName)) ){
    if( db_exists("SELECT 1 FROM ticket WHERE tkt_uuid GLOB '%q*'", zName) ){
      zType = "ticket";
      goto handle_entry;
    }
    if( db_exists("SELECT 1 FROM tag WHERE tagname GLOB 'event-%q*'", zName) ){
      zType = "tag";
      goto handle_entry;
    }
  }
  blob_set(&uuid,zName);
  rc = name_to_uuid(&uuid,-1,"*");
  /* FIXME: check for a filename if all else fails. */
  if(1==rc){
    g.json.resultCode = FSL_JSON_E_RESOURCE_NOT_FOUND;
    goto end;
  }else if(2==rc){
    g.json.resultCode = FSL_JSON_E_AMBIGUOUS_UUID;
    goto end;
  }
  zUuid = blob_str(&uuid);
  rid = db_int(0, "SELECT rid FROM blob WHERE uuid=%Q", zUuid);
  if(0==rid){
    g.json.resultCode = FSL_JSON_E_RESOURCE_NOT_FOUND;
    goto end;
  }

  if( db_exists("SELECT 1 FROM mlink WHERE mid=%d", rid)
      || db_exists("SELECT 1 FROM plink WHERE cid=%d", rid)
      || db_exists("SELECT 1 FROM plink WHERE pid=%d", rid)){
    zType = "checkin";
    goto handle_entry;
  }else if( db_exists("SELECT 1 FROM tagxref JOIN tag USING(tagid)"
                      " WHERE rid=%d AND tagname LIKE 'wiki-%%'", rid) ){
    zType = "wiki";
    goto handle_entry;
  }else if( db_exists("SELECT 1 FROM tagxref JOIN tag USING(tagid)"
                      " WHERE rid=%d AND tagname LIKE 'tkt-%%'", rid) ){
    zType = "ticket";
    goto handle_entry;
  }else if ( db_exists("SELECT 1 FROM mlink WHERE fid = %d", rid) ){
    zType = "file";
    goto handle_entry;
  }else{
    g.json.resultCode = FSL_JSON_E_RESOURCE_NOT_FOUND;
    goto end;
  }

handle_entry:
  if( fossil_strcmp(zType, "checkin")==0 ){
    if(!g.perm.Read){
      json_set_err( FSL_JSON_E_DENIED,
                    "Viewing check-ins requires 'o' privileges." );
    }else if( !json_add_checkin(pPay, 0, rid, 1) ){
      json_open_object(pPay, 0);
      json_add_str(pPay, "type", zType);
      json_add_str(pPay, "uuid", zUuid);
      json_close(pPay);
    }
  }else{
    Json artifact;
    json_init(&artifact);
    json_open_object(pPay, 0);
    while( dispatcher->name && fossil_strcmp(dispatcher->name, zType)!=0 ){
      dispatcher++;
    }
    if( dispatcher->name==0 || !dispatcher->func(pPay, &artifact, rid) ){
      g.json.resultCode = FSL_JSON_E_RESOURCE_NOT_FOUND
        /* This is not quite right. We need a new result code
           for this case. */;
      fossil_free(g.zErrMsg);
      g.zErrMsg = mprintf("Missing implementation for "
                          "artifacts of this type.");
    }
    json_add_str(pPay, "type", zType);
    json_add_str(pPay, "uuid", zUuid);
    json_add_json(pPay, "artifact", &artifact);
    json_close(pPay);
  }
end:
  blob_reset(&uuid);
}

#endif /* FOSSIL_ENABLE_JSON */
