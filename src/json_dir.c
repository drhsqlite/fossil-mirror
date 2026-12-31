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
#include "json_dir.h"

#if INTERFACE
#include "json_detail.h"
#endif

/*
** SQL function urlencode(X):  URL-encode X, leaving '/' unchanged.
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

/*
** Impl of /json/dir.  The listing comes from browse_dir_collect();
** this handler adds the JSON entry keys.
*/
void json_page_dir(Json *pPay){
  char * zD = NULL;
  char const * zDX = NULL;
  int nD;
  char * zUuid = NULL;
  char const * zCI = NULL;
  Manifest * pM = NULL;
  int rid = 0;
  if( !g.perm.Read ){
    json_set_err(FSL_JSON_E_DENIED, "Requires 'o' permissions.");
    return;
  }
  zCI = json_find_option_cstr("checkin",NULL,"ci" );

  /* If a specific check-in is requested, fetch and parse it.  An
  ** unresolved name is an API error; do not fatal the way the HTML
  ** page's manifest_get_by_name() would.
  */
  if( zCI && *zCI ){
    rid = symbolic_name_to_rid(zCI, "ci");
    if( rid<0 ){
      json_set_err(FSL_JSON_E_AMBIGUOUS_UUID,
                   "Check-in name [%s] is ambiguous.",
                   zCI);
      return;
    }
    if( rid==0 || !is_a_version(rid) ){
      json_set_err(FSL_JSON_E_UNRESOLVED_UUID,
                   "Check-in name [%s] is unresolved.",
                   zCI);
      return;
    }
    pM = manifest_get(rid, CFTYPE_MANIFEST, 0);
    if( pM==0 ){
      json_set_err(FSL_JSON_E_MANIFEST_READ_FAILED,
                   "Cannot parse manifest for check-in [%s].",
                   zCI);
      return;
    }
    zUuid = db_text(0, "SELECT uuid FROM blob WHERE rid=%d", rid);
  }

  /* Jump through some hoops to find the directory name... */
  zDX = json_find_option_cstr("name",NULL,NULL);
  if(!zDX && !g.isHTTP){
    zDX = json_command_arg(g.json.dispatchDepth+1);
  }
  if(zDX && (!*zDX || (0==strcmp(zDX,"/")))){
    zDX = NULL;
  }
  zD = zDX ? fossil_strdup(zDX) : NULL;
  nD = zD ? strlen(zD)+1 : 0;
  while( nD>1 && zD[nD-2]=='/' ){ zD[(--nD)-1] = 0; }

  browse_dir_collect(zD, zUuid);

  db_multi_exec("DROP TABLE IF EXISTS temp.json_dir_files;");
  db_multi_exec("DROP VIEW IF EXISTS temp.json_dir_files;");
  if( zCI ){
    db_multi_exec(
      "CREATE TEMP TABLE json_dir_files("
      "  n UNIQUE NOT NULL,"
      "  fn UNIQUE NOT NULL,"
      "  u DEFAULT NULL,"
      "  sz DEFAULT -1,"
      "  mtime DEFAULT NULL"
      ");"
    );
    db_multi_exec(
      "INSERT INTO json_dir_files(n,fn,u,sz,mtime)"
      " SELECT x,"
      "        CASE WHEN %Q IS NULL THEN"
      "               CASE WHEN substr(x,1,1)='/' THEN substr(x,2) ELSE x END"
      "             ELSE %Q || '/' ||"
      "               CASE WHEN substr(x,1,1)='/' THEN substr(x,2) ELSE x END"
      "        END,"
      "        u,"
      "        CASE WHEN u IS NULL THEN -1"
      "             ELSE coalesce((SELECT size FROM blob WHERE uuid=u), -1)"
      "        END,"
      "        CASE WHEN u IS NULL THEN NULL ELSE ("
      "          SELECT CAST(strftime('%%s',e.mtime) AS INTEGER)"
      "            FROM mlink m, event e, blob a"
      "           WHERE a.uuid=localfiles.u"
      "             AND m.fid=a.rid"
      "             AND e.objid=m.mid"
      "           LIMIT 1"
      "        ) END"
      "   FROM localfiles",
      zD, zD
    );
  }else{
    db_multi_exec(
      "CREATE TEMP VIEW json_dir_files AS"
      " SELECT x AS n, NULL AS fn, u, NULL AS sz, NULL AS mtime"
      "   FROM localfiles"
    );
  }

  json_open_object(pPay, 0);
  json_add_str(pPay, "name", zD && *zD ? zD : "/");
  json_add_str(pPay, "checkin", zUuid);
  /* Directory names keep a leading '/' in json_dir_files.  Strip it and
  ** mark isDir.  File-only keys appear only with --checkin.  An empty
  ** directory omits entries. */
  if( zCI ){
    static int once = 0;
    if( !once ){
      sqlite3_create_function(g.db, "urlencode", 1,
                              SQLITE_UTF8|SQLITE_INNOCUOUS, 0,
                              json_urlencode_sqlfunc, 0, 0);
      once = 1;
    }
    json_add_sql(pPay, "entries",
      "SELECT CASE WHEN count(*)=0 THEN NULL"
      " ELSE json_group_array(json(obj)) END FROM ("
      "  SELECT CASE WHEN substr(n,1,1)='/' THEN"
      "    json_object('isDir', json('true'), 'name', substr(n,2))"
      "  ELSE json_patch(json_patch(json_object('name', n),"
      "    CASE WHEN u IS NULL THEN '{}'"
      "         ELSE json_object('uuid', u) END),"
      "    json_object("
      "      'size', sz,"
      "      'timestamp', mtime,"
      "      'downloadPath', '/raw/'||urlencode(fn)||'?name='||u"
      "    )) END AS obj"
      "  FROM json_dir_files ORDER BY n"
      ")");
  }else{
    json_add_sql(pPay, "entries",
      "SELECT CASE WHEN count(*)=0 THEN NULL"
      " ELSE json_group_array(json(obj)) END FROM ("
      "  SELECT CASE WHEN substr(n,1,1)='/' THEN"
      "    json_object('isDir', json('true'), 'name', substr(n,2))"
      "  ELSE json_object('name', n) END AS obj"
      "  FROM json_dir_files ORDER BY n"
      ")");
  }
  json_close(pPay);
  if(pM){
    manifest_destroy(pM);
  }
  free( zUuid );
  free( zD );
}
