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
** Impl of /json/dir. 98% of it was taken directly
** from browse.c::page_dir()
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

  sqlite3_create_function(g.db, "pathelement", 2, SQLITE_UTF8, 0,
                          pathelementFunc, 0, 0);

  /* Compute the temporary table "localfiles" containing the names
  ** of all files and subdirectories in the zD[] directory.
  **
  ** Subdirectory names begin with "/".  This causes them to sort
  ** first and it also gives us an easy way to distinguish files
  ** from directories in the loop that follows.
  */

  if( zCI ){
    Stmt ins;
    ManifestFile *pFile;
    ManifestFile *pPrev = 0;
    int nPrev = 0;
    int c;

    db_multi_exec(
                  "CREATE TEMP TABLE json_dir_files("
                  "  n UNIQUE NOT NULL," /* file name */
                  "  fn UNIQUE NOT NULL," /* full file name */
                  "  u DEFAULT NULL," /* file uuid */
                  "  sz DEFAULT -1," /* file size */
                  "  mtime DEFAULT NULL" /* file mtime in unix epoch format */
                  ");"
                  );

    db_prepare(&ins,
               "INSERT OR IGNORE INTO json_dir_files (n,fn,u,sz,mtime) "
               "SELECT"
               "  pathelement(:path,0),"
               "  CASE WHEN %Q IS NULL THEN '' ELSE %Q||'/' END ||:abspath,"
               "  a.uuid,"
               "  a.size,"
               "  CAST(strftime('%%s',e.mtime) AS INTEGER) "
               "FROM"
               "  mlink m, "
               "  event e,"
               "  blob a,"
               "  blob b "
               "WHERE"
               " e.objid=m.mid"
               " AND a.rid=m.fid"/*FILE artifact*/
               " AND b.rid=m.mid"/*CHECKIN artifact*/
               " AND a.uuid=:uuid",
               zD, zD
               );
    manifest_file_rewind(pM);
    while( (pFile = manifest_file_next(pM,0))!=0 ){
      if( nD>0
        && ((pFile->zName[nD-1]!='/') || (0!=memcmp(pFile->zName, zD, nD-1)))
      ){
        continue;
      }
      /*printf("zD=%s, nD=%d, pFile->zName=%s\n", zD, nD, pFile->zName);*/
      if( pPrev
       && memcmp(&pFile->zName[nD],&pPrev->zName[nD],nPrev)==0
       && (pFile->zName[nD+nPrev]==0 || pFile->zName[nD+nPrev]=='/')
      ){
        continue;
      }
      db_bind_text( &ins, ":path", &pFile->zName[nD] );
      db_bind_text( &ins, ":abspath", &pFile->zName[nD] );
      db_bind_text( &ins, ":uuid", pFile->zUuid );
      db_step(&ins);
      db_reset(&ins);
      pPrev = pFile;
      for(nPrev=0; (c=pPrev->zName[nD+nPrev]) && c!='/'; nPrev++){}
      if( c=='/' ) nPrev++;
    }
    db_finalize(&ins);
  }else if( zD && *zD ){
    db_multi_exec(
      "CREATE TEMP VIEW json_dir_files AS"
      " SELECT DISTINCT(pathelement(name,%d)) AS n,"
      " %Q||'/'||name AS fn,"
      " NULL AS u, NULL AS sz, NULL AS mtime"
      " FROM filename"
      "  WHERE name GLOB '%q/*'"
      " GROUP BY n",
      nD, zD, zD
    );
  }else{
    db_multi_exec(
      "CREATE TEMP VIEW json_dir_files"
      " AS SELECT DISTINCT(pathelement(name,0)) AS n, NULL AS fn"
      " FROM filename"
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
