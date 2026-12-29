/*
** Copyright (c) 2026 D. Richard Hipp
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
*******************************************************************************
**
** This file contains code to support narrow clones.
**
** A narrow clone is a clone that omits the content of some files.  It
** holds all check-ins and every other control artifact, so its history is
** complete.  The files whose content is held are said to be "in scope".
*/
#include "config.h"
#include "narrow.h"

/*
** Return true if the entry z of an --include or --exclude list matches the
** file named zName.
**
** An entry with any of the characters "*", "?" or "[" is a GLOB.  Any other
** entry is the name of a file, or of a directory with everything under it.
** A "/" at the end of such a name is ignored.
*/
static int narrow_match_entry(const char *z, const char *zName){
  size_t n;
  if( strpbrk(z, "*?[")!=0 ) return sqlite3_strglob(z, zName)==0;
  n = strlen(z);
  while( n>0 && z[n-1]=='/' ) n--;
  return n>0 && strncmp(z, zName, n)==0 && (zName[n]==0 || zName[n]=='/');
}

/*
** Return true if any entry of pList matches the file named zName.
*/
static int narrow_match(Glob *pList, const char *zName){
  int i;
  if( pList==0 ) return 0;
  for(i=0; i<pList->nPattern; i++){
    if( narrow_match_entry(pList->azPattern[i], zName) ) return 1;
  }
  return 0;
}

/*
** Print a warning for each entry of pList that matches none of the files
** that were ever in the repository, as this is probably a typo.  zOption is
** the name of the command-line option that pList comes from.
*/
static void narrow_warn_unused(Glob *pList, const char *zOption){
  Stmt q;
  int i;
  if( pList==0 ) return;
  db_prepare(&q, "SELECT name FROM filename");
  for(i=0; i<pList->nPattern; i++){
    int seen = 0;
    while( !seen && db_step(&q)==SQLITE_ROW ){
      seen = narrow_match_entry(pList->azPattern[i], db_column_text(&q, 0));
    }
    db_reset(&q);
    if( !seen ){
      fossil_warning("%s \"%s\" matches no file",
                     zOption, pList->azPattern[i]);
    }
  }
  db_finalize(&q);
}

/*
** Return true if the file named zName is in scope.
**
** A file is in scope if it matches pInclude and does not match pExclude.
** A NULL pInclude matches every file and a NULL pExclude matches none.
*/
int narrow_in_scope(Glob *pInclude, Glob *pExclude, const char *zName){
  if( pInclude!=0 && !narrow_match(pInclude, zName) ) return 0;
  return !narrow_match(pExclude, zName);
}

/*
** Construct these TEMP tables for the scope given by pInclude and pExclude:
**
**    narrow_name(fnid)    Names of all files that are in scope
**    narrow_omit(rid)     Artifacts that a narrow clone does not need
**
** Only the content of a file can be omitted, and only if none of the names
** that the content ever had is in scope.  An artifact that is also used in
** some other way, such as an attachment, is not omitted.  Neither is an
** artifact that has not been pushed, as this might be the only copy.
*/
void narrow_compute_omit(Glob *pInclude, Glob *pExclude){
  Stmt q, ins;
  db_multi_exec(
    "DROP TABLE IF EXISTS temp.narrow_name;"
    "DROP TABLE IF EXISTS temp.narrow_omit;"
    "CREATE TEMP TABLE narrow_name(fnid INTEGER PRIMARY KEY);"
    "CREATE TEMP TABLE narrow_omit(rid INTEGER PRIMARY KEY);"
  );
  db_prepare(&ins, "INSERT INTO narrow_name(fnid) VALUES(:fnid)");
  db_prepare(&q, "SELECT fnid, name FROM filename");
  while( db_step(&q)==SQLITE_ROW ){
    if( narrow_in_scope(pInclude, pExclude, db_column_text(&q, 1)) ){
      db_bind_int(&ins, ":fnid", db_column_int(&q, 0));
      db_step(&ins);
      db_reset(&ins);
    }
  }
  db_finalize(&q);
  db_finalize(&ins);
  db_multi_exec(
    "INSERT INTO narrow_omit(rid)"
    " SELECT fid FROM mlink WHERE fid>0"
    " EXCEPT SELECT fid FROM mlink WHERE fnid IN narrow_name"
    " EXCEPT SELECT objid FROM event"
    " EXCEPT SELECT rid FROM tagxref"
    " EXCEPT SELECT blob.rid FROM attachment, blob WHERE blob.uuid=src"
    " EXCEPT SELECT rid FROM unsent;"
  );
}

/*
** Return the arguments of all occurrences of the command-line option zLong
** or zShort as one comma-separated list, or NULL if there are none.
*/
static char *narrow_find_list(const char *zLong, const char *zShort){
  const char *zArg;
  char *zList = 0;
  while( (zArg = find_option(zLong, zShort, 1))!=0 ){
    zList = zList ? mprintf("%z,%s", zList, zArg) : mprintf("%s", zArg);
  }
  return zList;
}

/*
** COMMAND: test-narrow
**
** Usage: %fossil test-narrow ?OPTIONS?
**
** Report how much smaller the repository would be if it were a narrow
** clone, which is a clone that omits the content of some files but keeps
** all check-ins.  The repository is not changed.
**
** The content of a file is kept if any of the names that it ever had
** matches --include and does not match --exclude.  If --include is
** omitted then all names match it.  It is an error if --include is used
** and no file is kept.  There is a warning for each entry of --include and
** --exclude that matches no file.
**
** The LIST argument to --exclude and --include is a comma-separated list.
** Both options can be repeated, which is the same as one longer list.
** An entry with any of the characters "*", "?" or "[" is a GLOB, in which
** "*" also matches "/".  Any other entry is the name of a file, or of a
** directory with everything under it.  An entry may optionally be enclosed
** in "..." or '...' so that it may contain commas.
**
** The names that --list and --omitted show are those of all check-ins, and
** not only of the latest one.
**
** Options:
**    -X|--exclude LIST       Files, directories and GLOBs to omit
**    --include LIST          Files, directories and GLOBs to keep
**    -l|--list               Also list the names of files that are kept
**    --omitted               Like --list, but for files that are omitted
**    -R|--repository REPO    Use repository REPO
*/
void test_narrow_cmd(void){
  char *zInclude;
  char *zExclude;
  Glob *pInclude;
  Glob *pExclude;
  int listFlag;
  int omittedFlag;
  int nName, nNameOmit;       /* Number of filenames */
  int nBlob, nBlobOmit;       /* Number of artifacts with content */
  i64 szBlob, szOmit;         /* Bytes of storage used by those artifacts */
  Stmt q;

  zExclude = narrow_find_list("exclude", "X");
  zInclude = narrow_find_list("include", 0);
  listFlag = find_option("list","l",0)!=0;
  omittedFlag = find_option("omitted",0,0)!=0;
  db_find_and_open_repository(0, 0);

  /* We should be done with options.. */
  verify_all_options();
  if( g.argc!=2 ) usage("?OPTIONS?");

  pInclude = glob_create(zInclude);
  pExclude = glob_create(zExclude);
  narrow_compute_omit(pInclude, pExclude);
  if( pInclude!=0
   && db_exists("SELECT 1 FROM filename")
   && !db_exists("SELECT 1 FROM narrow_name")
  ){
    fossil_fatal("no file is in scope with --include \"%s\"", zInclude);
  }
  narrow_warn_unused(pInclude, "--include");
  narrow_warn_unused(pExclude, "--exclude");
  if( listFlag || omittedFlag ){
    db_prepare(&q, "SELECT name FROM filename"
                   " WHERE (fnid IN narrow_name)<>%d ORDER BY name",
                   omittedFlag);
    while( db_step(&q)==SQLITE_ROW ){
      fossil_print("%s\n", db_column_text(&q, 0));
    }
    db_finalize(&q);
  }
  nName = db_int(0, "SELECT count(*) FROM filename");
  nNameOmit = nName - db_int(0, "SELECT count(*) FROM narrow_name");
  db_prepare(&q,
    "SELECT count(*), coalesce(sum(octet_length(content)),0),"
    "       coalesce(sum(rid IN narrow_omit),0),"
    "       coalesce(sum(CASE WHEN rid IN narrow_omit"
                       " THEN octet_length(content) END),0)"
    "  FROM blob WHERE size>=0"
  );
  db_step(&q);
  nBlob = db_column_int(&q, 0);
  szBlob = db_column_int64(&q, 1);
  nBlobOmit = db_column_int(&q, 2);
  szOmit = db_column_int64(&q, 3);
  db_finalize(&q);
  fossil_print("%-12s %12s %12s %16s\n", "", "filenames", "artifacts",
               "stored bytes");
  fossil_print("%-12s %,12d %,12d %,16lld\n", "total:", nName, nBlob, szBlob);
  fossil_print("%-12s %,12d %,12d %,16lld\n", "omitted:",
               nNameOmit, nBlobOmit, szOmit);
  fossil_print("%-12s %,12d %,12d %,16lld\n", "kept:",
               nName-nNameOmit, nBlob-nBlobOmit, szBlob-szOmit);

  /* These lose their delta source, so they need more space than now */
  fossil_print("kept artifacts that are a delta of an omitted one: %d\n",
    db_int(0, "SELECT count(*) FROM delta"
              " WHERE srcid IN narrow_omit AND rid NOT IN narrow_omit"));
  glob_free(pInclude);
  glob_free(pExclude);
  fossil_free(zInclude);
  fossil_free(zExclude);
}
