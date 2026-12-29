/*
** Copyright (c) 2011-12 D. Richard Hipp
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
#include "json_wiki.h"

#if INTERFACE
#include "json_detail.h"
#endif

static void json_wiki_create(Json *pPay);
static void json_wiki_get(Json *pPay);
static void json_wiki_list(Json *pPay);
static void json_wiki_preview(Json *pPay);
static void json_wiki_save(Json *pPay);
static void json_wiki_diff(Json *pPay);
/*
** Mapping of /json/wiki/XXX commands/paths to callbacks.
*/
static const JsonPageDef JsonPageDefs_Wiki[] = {
{"create", json_wiki_create, 0},
{"diff", json_wiki_diff, 0},
{"get", json_wiki_get, 0},
{"list", json_wiki_list, 0},
{"preview", json_wiki_preview, 0},
{"save", json_wiki_save, 0},
{"timeline", json_timeline_wiki, 0},
/* Last entry MUST have a NULL name. */
{NULL,NULL,0}
};


/*
** Implements the /json/wiki family of pages/commands.
**
*/
void json_page_wiki(Json *pPay){
  json_page_dispatch_helper(JsonPageDefs_Wiki, pPay);
}

/*
** Returns the UUID for the given wiki blob RID, or NULL if not
** found. The returned string is allocated via db_text() and must be
** free()d by the caller.
*/
char * json_wiki_get_uuid_for_rid( int rid )
{
  return db_text(NULL,
             "SELECT b.uuid FROM tag t, tagxref x, blob b"
             " WHERE x.tagid=t.tagid AND t.tagname GLOB 'wiki-*' "
             " AND b.rid=x.rid AND b.rid=%d"
             " ORDER BY x.mtime DESC LIMIT 1",
             rid
             );
}

/*
** Tries to load a wiki page from the given rid and adds a JSON object
** representation of it. If contentFormat is positive then the page content
** is HTML-ized using fossil's conventional wiki format, if it is
** negative then no parsing is performed, if it is 0 then the content
** is not returned in the response. If contentFormat is 0 then the
** contentSize reflects the number of bytes, not characters, stored in
** the page.
**
** Returns 1 on success. On error, adds nothing, sets g.json's error
** state and returns 0.
*/
int json_add_wiki_page(Json *p, const char *zKey, int rid, int contentFormat){
  Manifest *pWiki = manifest_get(rid, CFTYPE_WIKI, 0);
  Blob content = empty_blob;
  const char *zBody;
  char *zUuid;
  if( pWiki==0 ){
    json_set_err( FSL_JSON_E_UNKNOWN,
                  "Error reading wiki page from manifest (rid=%d).",
                  rid );
    return 0;
  }
  zBody = pWiki->zWiki ? pWiki->zWiki : "";
  if( contentFormat<=0 || zBody[0]==0 ){
    blob_append(&content, zBody, -1);
  }else{/*HTML-ize it*/
    Blob raw = empty_blob;
    const char *zMimetype = pWiki->zMimetype;
    if( zMimetype==0 ) zMimetype = "text/x-fossil-wiki";
    zMimetype = wiki_filter_mimetypes(zMimetype);
    blob_append(&raw,zBody,-1);
    if( fossil_strcmp(zMimetype, "text/x-fossil-wiki")==0 ){
      wiki_convert(&raw,&content,0);
    }else if( fossil_strcmp(zMimetype, "text/x-markdown")==0 ){
      markdown_to_html(&raw,0,&content);
      safe_html_context(DOCSRC_WIKI);
      safe_html(&content);
    }else if( fossil_strcmp(zMimetype, "text/plain")==0 ){
      htmlize_to_blob(&content,blob_str(&raw),blob_size(&raw));
    }else{
      json_set_err( FSL_JSON_E_UNKNOWN,
                    "Unsupported MIME type '%s' for wiki page '%s'.",
                    zMimetype, pWiki->zWikiTitle );
      blob_reset(&raw);
      manifest_destroy(pWiki);
      return 0;
    }
    blob_reset(&raw);
  }
  json_open_object(p, zKey);
  json_add_str(p, "name", pWiki->zWikiTitle);
  zUuid = json_wiki_get_uuid_for_rid(rid);
  json_add_str(p, "uuid", zUuid);
  free(zUuid);
  if( pWiki->nParent > 0 ){
    json_add_str(p, "parent", pWiki->azParent[0])
      /* Reminder: wiki pages do not branch and have only one parent
         (except for the initial version, which has no parents). */;
  }
  json_add_str(p, "user", pWiki->zUser);
  json_add_julian(p, FossilJsonKeys.timestamp, pWiki->rDate);
  json_add_int(p, "size", blob_size(&content));
  if( contentFormat!=0 ){
    json_add_str(p, "content", blob_str(&content));
    json_add_str(p, "contentFormat", contentFormat>0 ? "html" : "raw");
  }
  /*TODO: add 'T' (tag) fields*/
  /*TODO: add the 'A' card (file attachment) entries?*/
  json_close(p);
  blob_reset(&content);
  manifest_destroy(pWiki);
  return 1;
}

/*
** Searches for the latest version of a wiki page with the given
** name. If found it behaves like json_add_wiki_page() with its rid,
** else it sets g.json's error state and returns 0.
*/
static int json_add_wiki_page_by_name(Json *p, const char *zPageName,
                                      int contentFormat){
  int rid;
  rid = db_int(0,
               "SELECT x.rid FROM tag t, tagxref x, blob b"
               " WHERE x.tagid=t.tagid AND t.tagname='wiki-%q' "
               " AND b.rid=x.rid"
               " ORDER BY x.mtime DESC LIMIT 1",
               zPageName
             );
  if( 0==rid ){
    json_set_err( FSL_JSON_E_RESOURCE_NOT_FOUND, "Wiki page not found: %s",
                  zPageName );
    return 0;
  }
  return json_add_wiki_page(p, 0, rid, contentFormat);
}


/*
** Searches json_find_option_ctr("format",NULL,"f") for a flag.
** If not found it returns defaultValue else it returns a value
** depending on the first character of the format option:
**
** [h]tml = 1
** [n]one = 0
** [r]aw = -1
**
** The return value is intended for use with
** json_add_wiki_page() and friends.
*/
int json_wiki_get_content_format_flag( int defaultValue ){
  int contentFormat = defaultValue;
  char const * zFormat = json_find_option_cstr("format",NULL,"f");
  if( !zFormat || !*zFormat ){
    return contentFormat;
  }
  else if('r'==*zFormat){
    contentFormat = -1;
  }
  else if('h'==*zFormat){
    contentFormat = 1;
  }
  else if('n'==*zFormat){
    contentFormat = 0;
  }
  return contentFormat;
}

/*
** Helper for /json/wiki/get and /json/wiki/preview. At least one of
** zPageName (wiki page name) or zSymname must be set to a
** non-empty/non-NULL value. zSymname takes precedence.  On success
** the page is the payload. On error g.json's error state is set.
*/
static void json_wiki_get_by_name_or_symname(Json *pPay,
                                             char const * zPageName,
                                             char const * zSymname,
                                             int contentFormat ){
  if(!zSymname || !*zSymname){
    json_add_wiki_page_by_name(pPay, zPageName, contentFormat);
  }else{
    int rid = symbolic_name_to_rid( zSymname ? zSymname : zPageName, "w" );
    if(rid<0){
      json_set_err(FSL_JSON_E_AMBIGUOUS_UUID,
                   "UUID [%s] is ambiguous.", zSymname);
    }else if(rid==0){
      json_set_err(FSL_JSON_E_RESOURCE_NOT_FOUND,
                   "UUID [%s] does not resolve to a wiki page.", zSymname);
    }else{
      json_add_wiki_page(pPay, 0, rid, contentFormat);
    }
  }
}

/*
** Implementation of /json/wiki/get.
**
*/
static void json_wiki_get(Json *pPay){
  char const * zPageName;
  char const * zSymName = NULL;
  int contentFormat = -1;
  if( !g.perm.RdWiki ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'j' access.");
    return;
  }
  zPageName = json_find_option_cstr2("name",NULL,"n",g.json.dispatchDepth+1);

  zSymName = json_find_option_cstr("uuid",NULL,"u");

  if((!zPageName||!*zPageName) && (!zSymName || !*zSymName)){
    json_set_err(FSL_JSON_E_MISSING_ARGS,
            "At least one of the 'name' or 'uuid' arguments must be provided.");
    return;
  }

  /* TODO: see if we have a page named zPageName. If not, try to resolve
     zPageName as a UUID.
  */

  contentFormat = json_wiki_get_content_format_flag(contentFormat);
  json_wiki_get_by_name_or_symname(pPay, zPageName, zSymName, contentFormat);
}

/*
** Implementation of /json/wiki/preview.
*/
static void json_wiki_preview(Json *pPay){
  char const * zContent = NULL;
  char const * zMime = NULL;
  Blob contentOrig = empty_blob;
  Blob contentHtml = empty_blob;
  if( !g.perm.WrWiki ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'k' access.");
    return;
  }

  if( g.json.ePayload==JSON_TYPE_OBJECT ){
    zContent = json_member_str(json_req_payload_get("body"));
    zMime = json_member_str(json_req_payload_get("mimetype"));
  }else{
    zContent = json_req_payload_str();
  }
  if( zContent==0 ){
    json_set_err(FSL_JSON_E_MISSING_ARGS,
                "The 'payload' property must be either a string containing the "
                "Fossil wiki code to preview or an object with body + mimetype "
                "properties.");
    return;
  }
  blob_append(&contentOrig, zContent, -1);
  zMime = wiki_filter_mimetypes(zMime);
  if( 0==fossil_strcmp(zMime, "text/x-markdown") ){
    markdown_to_html(&contentOrig, 0, &contentHtml);
    safe_html_context(DOCSRC_WIKI);
    safe_html(&contentHtml);
  }else if( 0==fossil_strcmp(zMime, "text/plain") ){
    blob_append(&contentHtml, "<pre class='textPlain'>", -1);
    blob_append(&contentHtml, blob_str(&contentOrig), blob_size(&contentOrig));
    blob_append(&contentHtml, "</pre>", -1);
  }else{
    wiki_convert( &contentOrig, &contentHtml, 0 );
  }
  blob_reset( &contentOrig );
  json_add_str(pPay, 0, blob_str(&contentHtml));
  blob_reset( &contentHtml );
}


/*
** Internal impl of /wiki/save and /wiki/create. If createMode is 0
** and the page already exists then a
** FSL_JSON_E_RESOURCE_ALREADY_EXISTS error is triggered.  If
** createMode is false then the FSL_JSON_E_RESOURCE_NOT_FOUND is
** triggered if the page does not already exists.
**
** Note that the error triggered when createMode==0 and no such page
** exists is rather arbitrary - we could just as well create the entry
** here if it doesn't already exist. With that, save/create would
** become one operation. That said, i expect there are people who
** would categorize such behaviour as "being too clever" or "doing too
** much automatically" (and i would likely agree with them).
**
** If allowCreateIfNotExists is true then this function will allow a new
** page to be created even if createMode is false.
*/
static void json_wiki_create_or_save(Json *pPay, char createMode,
                                     char allowCreateIfNotExists){
  Blob content = empty_blob;  /* wiki  page content */
  JsonMember *pName;          /* wiki page name */
  char const * zPageName;     /* its text */
  JsonMember *pContent;       /* passed-in content */
  char const * zMimeType = 0;
  int rid;
  if( (createMode && !g.perm.NewWiki)
      || (!createMode && !g.perm.WrWiki)){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires '%c' permissions.",
                 (createMode ? 'f' : 'k'));
    return;
  }
  pName = json_req_payload_get("name");
  if( pName==0 ){
    json_set_err( FSL_JSON_E_MISSING_ARGS,
                  "'name' parameter is missing.");
    return;
  }
  zPageName = json_member_str(pName);
  if(!zPageName || !*zPageName){
    json_set_err(FSL_JSON_E_INVALID_ARGS,
                 "'name' parameter must be a non-empty string.");
    return;
  }
  rid = db_int(0,
     "SELECT x.rid FROM tag t, tagxref x"
     " WHERE x.tagid=t.tagid AND t.tagname='wiki-%q'"
     " ORDER BY x.mtime DESC LIMIT 1",
     zPageName
  );

  if(rid){
    if(createMode){
      json_set_err(FSL_JSON_E_RESOURCE_ALREADY_EXISTS,
                   "Wiki page '%s' already exists.",
                   zPageName);
      return;
    }
  }else if(!createMode && !allowCreateIfNotExists){
    json_set_err(FSL_JSON_E_RESOURCE_NOT_FOUND,
                 "Wiki page '%s' not found.",
                 zPageName);
    return;
  }

  pContent = json_req_payload_get("content");
  if( pContent==0 ){
    if( !createMode && (rid || !allowCreateIfNotExists) ){
      json_set_err(FSL_JSON_E_MISSING_ARGS,
                   "'content' parameter is missing.");
      return;
    }
  }else if( pContent->eType!=JSON_TYPE_STRING ){
    json_set_err(FSL_JSON_E_INVALID_ARGS,
                 "'content' parameter must be a string.");
    return;
  }else{
    blob_append(&content, pContent->zValue, -1);
  }

  zMimeType = json_find_option_cstr("mimetype","mimetype","M");
  zMimeType = wiki_filter_mimetypes(zMimeType);

  wiki_cmd_commit(zPageName, rid, &content, zMimeType, 0);
  blob_reset(&content);
  /*
    Our return value here has a race condition: if this operation
    is called concurrently for the same wiki page via two requests,
    pPay could reflect the results of the other save operation.
  */
  json_add_wiki_page_by_name(pPay, zPageName, 0);
}

/*
** Implementation of /json/wiki/create.
*/
static void json_wiki_create(Json *pPay){
  json_wiki_create_or_save(pPay, 1, 0);
}

/*
** Implementation of /json/wiki/save.
*/
static void json_wiki_save(Json *pPay){
  char const createIfNotExists = json_getenv_bool("createIfNotExists",0);
  json_wiki_create_or_save(pPay, 0, createIfNotExists);
}

/*
** Implementation of /json/wiki/list.
*/
static void json_wiki_list(Json *pPay){
  char const * zGlob = NULL;
  Stmt q = empty_Stmt;
  Blob sql = empty_blob;
  char const verbose = json_find_option_bool("verbose",NULL,"v",0);
  char fInvert = json_find_option_bool("invert",NULL,"i",0);

  if( !g.perm.RdWiki ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'j' permissions.");
    return;
  }
  blob_append(&sql,"SELECT"
              " DISTINCT substr(tagname,6) as name"
              " FROM tag JOIN tagxref USING('tagid')"
              " WHERE tagname GLOB 'wiki-*'"
              " AND TYPEOF(tagxref.value+0)='integer'",
              /* ^^^ elide wiki- tags which are not wiki pages */
              -1);
  zGlob = json_find_option_cstr("glob",NULL,"g");
  if(zGlob && *zGlob){
    blob_append_sql(&sql," AND name %s GLOB %Q",
                    fInvert ? "NOT" : "", zGlob);
  }else{
    zGlob = json_find_option_cstr("like",NULL,"l");
    if(zGlob && *zGlob){
      blob_append_sql(&sql," AND name %s LIKE %Q",
                      fInvert ? "NOT" : "", zGlob);
    }
  }
  blob_append(&sql," ORDER BY lower(name)", -1);
  if( !verbose ){
    /* The subquery already orders by name.  An empty list is []. */
    if( !json_add_sql(pPay, 0,
          "SELECT json_group_array(name) FROM (%s)",
          blob_sql_text(&sql))
    ){
      json_open_array(pPay, 0);
      json_close(pPay);
    }
    blob_reset(&sql);
    return;
  }
  db_prepare(&q,"%s", blob_sql_text(&sql));
  blob_reset(&sql);
  json_open_array(pPay, 0);
  while( SQLITE_ROW == db_step(&q) ){
    if( !json_add_wiki_page_by_name(pPay, db_column_text(&q,0), 0) ){
      json_set_err(FSL_JSON_E_UNKNOWN,
                   "Could not convert wiki name column to JSON.");
      break;
    }
  }
  json_close(pPay);
  db_finalize(&q);
}

static void json_wiki_diff(Json *pPay){
  char const * zV1 = NULL;
  char const * zV2 = NULL;
  int argPos = g.json.dispatchDepth;
  int r1 = 0, r2 = 0;
  Manifest * pW1 = NULL, *pW2 = NULL;
  Blob w1 = empty_blob, w2 = empty_blob, d = empty_blob;
  char const * zErrTag = NULL;
  DiffConfig DCfg;
  char * zUuid = NULL;
  if( !g.perm.Hyperlink ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'h' permissions.");
    return;
  }


  zV1 = json_find_option_cstr2( "v1",NULL, NULL, ++argPos );
  zV2 = json_find_option_cstr2( "v2",NULL, NULL, ++argPos );
  if(!zV1 || !*zV1 || !zV2 || !*zV2) {
    json_set_err(FSL_JSON_E_INVALID_ARGS,
                 "Requires both 'v1' and 'v2' arguments.");
    return;
  }

  r1 = symbolic_name_to_rid( zV1, "w" );
  zErrTag = zV1;
  if(r1<0){
    goto ambiguous;
  }else if(0==r1){
    goto invalid;
  }

  r2 = symbolic_name_to_rid( zV2, "w" );
  zErrTag = zV2;
  if(r2<0){
    goto ambiguous;
  }else if(0==r2){
    goto invalid;
  }

  zErrTag = zV1;
  pW1 = manifest_get(r1, CFTYPE_WIKI, 0);
  if( pW1==0 ) {
    goto manifest;
  }
  zErrTag = zV2;
  pW2 = manifest_get(r2, CFTYPE_WIKI, 0);
  if( pW2==0 ) {
    goto manifest;
  }

  blob_init(&w1, pW1->zWiki, -1);
  blob_zero(&w2);
  blob_init(&w2, pW2->zWiki, -1);
  blob_zero(&d);
  diff_config_init(&DCfg, DIFF_IGNORE_EOLWS | DIFF_STRIP_EOLCR);
  text_diff(&w1, &w2, &d, &DCfg);
  blob_reset(&w1);
  blob_reset(&w2);

  json_open_object(pPay, 0);

  zUuid = json_wiki_get_uuid_for_rid( pW1->rid );
  json_add_str(pPay, "v1", zUuid);
  free(zUuid);
  zUuid = json_wiki_get_uuid_for_rid( pW2->rid );
  json_add_str(pPay, "v2", zUuid);
  free(zUuid);
  zUuid = NULL;

  manifest_destroy(pW1);
  manifest_destroy(pW2);

  json_add_str(pPay, "diff", blob_str(&d));
  json_close(pPay);
  blob_reset(&d);
  return;

manifest:
  json_set_err(FSL_JSON_E_UNKNOWN,
               "Could not load wiki manifest for UUID [%s].",
               zErrTag);
  return;

ambiguous:
  json_set_err(FSL_JSON_E_AMBIGUOUS_UUID,
               "UUID [%s] is ambiguous.", zErrTag);
  return;

invalid:
  json_set_err(FSL_JSON_E_RESOURCE_NOT_FOUND,
               "UUID [%s] not found.", zErrTag);
}
