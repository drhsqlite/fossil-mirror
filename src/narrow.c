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
**
** The scope is in the CONFIG table of the repository.  The rows
** "narrow-include" and "narrow-exclude" are lists in the format of the
** --include and --exclude options.  The row "narrow-include-parent-files" is
** for the option of that name.  A repository that has neither of the lists is
** not narrow.
**
** Omitted content is an ordinary phantom.  Nothing marks it as omitted on
** purpose, as this follows from the scope.
**
** Versions of Fossil that do not know about narrow clones refuse to use one,
** as a commit by such a version could delete all omitted files from the
** project.  See narrow_lock().
*/
#include "config.h"
#include "narrow.h"

#if INTERFACE
/*
** The scope of a narrow clone, as given by the options of "fossil clone"
*/
struct NarrowScope {
  char *zInclude;      /* --include as text, to save it.  NULL for all files */
  char *zExclude;      /* --exclude as text, to save it.  NULL for no files */
  Glob *pInclude;      /* zInclude split into entries, to match files */
  Glob *pExclude;      /* zExclude split into entries, to match files */
  int parentFiles;     /* True for --include-parent-files */
};
#endif /* INTERFACE */

/*
** The --include and --exclude lists have two types of entries: a GLOB, which
** has any of the characters "*", "?" or "[", or else a path.
*/
static int narrow_entry_is_glob(const char *zEntry){
  return strpbrk(zEntry, "*?[")!=0;
}

/*
** Return true if a GLOB in pList matches the file named zName, or matches a
** directory that has this file in it.  The name of a directory can be with
** or without a "/" at the end.
**
** This is how the scan of a check-out uses the ignore-glob setting.  See
** vfile_scan().
*/
static int narrow_glob_is_match(Glob *pList, const char *zName){
  char *z;
  int i, n;
  int isMatch = 0;
  if( pList==0 ) return 0;
  z = fossil_strdup(zName);
  for(n=(int)strlen(z); n>0 && !isMatch; n--){
    if( zName[n]!=0 && zName[n]!='/' && zName[n-1]!='/' ) continue;
    z[n] = 0;
    for(i=0; i<pList->nPattern && !isMatch; i++){
      isMatch = narrow_entry_is_glob(pList->azPattern[i])
             && sqlite3_strglob(pList->azPattern[i], z)==0;
    }
  }
  fossil_free(z);
  return isMatch;
}

/*
** Return the length of the path z, without the "/" that it can end with.
*/
static int narrow_path_length(const char *z){
  int n = (int)strlen(z);
  return n>1 && z[n-1]=='/' ? n-1 : n;
}

/*
** Return the length of the longest path in pList that is the file named
** zName, or a directory that has this file in it.  The path "." is all files
** and has length 0.  Return -1 if there is no such path.
*/
static int narrow_longest_path(Glob *pList, const char *zName){
  int i;
  int nLongest = -1;
  for(i=0; pList && i<pList->nPattern; i++){
    const char *z = pList->azPattern[i];
    int n = narrow_path_length(z);
    if( narrow_entry_is_glob(z) ) continue;
    if( n==1 && z[0]=='.' ){
      n = 0;
    }else if( strncmp(z, zName, n)!=0 || (zName[n]!='/' && zName[n]!=z[n]) ){
      continue;
    }
    if( n>nLongest ) nLongest = n;
  }
  return nLongest;
}

/*
** Return true if the directories above zEntry are known from its name.  This
** is the case for a path, and for a GLOB with wildcards only at the end, such
** as src/f*, but not if they are at the start or before a "/".
*/
static int narrow_entry_has_parent(const char *zEntry){
  size_t n = strcspn(zEntry, "*?[");
  return n>0 && strchr(&zEntry[n], '/')==0;
}

/*
** Return true if the file named zName is directly in one of the directories
** on the way from an entry of pList up to the root.
*/
static int narrow_file_is_parent(Glob *pList, const char *zName){
  const char *zSlash = strrchr(zName, '/');
  int nDir = zSlash ? (int)(zSlash - zName) + 1 : 0;
  int i;
  for(i=0; pList && i<pList->nPattern; i++){
    const char *z = pList->azPattern[i];
    if( narrow_entry_has_parent(z) && strncmp(z, zName, nDir)==0 ) return 1;
  }
  return 0;
}

/*
** Return true if zEntry is in pList.  A "/" at the end does not matter.
*/
static int narrow_list_has_entry(Glob *pList, const char *zEntry){
  int i;
  int n = narrow_path_length(zEntry);
  if( pList==0 ) return 0;
  for(i=0; i<pList->nPattern; i++){
    const char *z = pList->azPattern[i];
    if( narrow_path_length(z)==n && strncmp(z, zEntry, n)==0 ) return 1;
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
    Glob entry;
    entry.nPattern = 1;
    entry.azPattern = &pList->azPattern[i];
    while( !seen && db_step(&q)==SQLITE_ROW ){
      const char *zName = db_column_text(&q, 0);
      seen = narrow_longest_path(&entry, zName)>=0
          || narrow_glob_is_match(&entry, zName);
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
** The rules that decide if a file is in scope.  See narrow_scope_rule().
*/
#define RULE_SETTINGS      1   /* In scope: a versioned setting */
#define RULE_EXCLUDE_GLOB  2   /* Omitted:  matches a GLOB in --exclude */
#define RULE_INCLUDE_PATH  3   /* In scope: the longest path is in --include */
#define RULE_EXCLUDE_PATH  4   /* Omitted:  the longest path is in --exclude */
#define RULE_INCLUDE_GLOB  5   /* In scope: matches a GLOB in --include */
#define RULE_PARENT_FILES  6   /* In scope: kept by --include-parent-files */
#define RULE_NO_MATCH      7   /* Omitted:  nothing in --include matches */

/*
** Return the rule that decides if the file named zName is in the scope p.
**
** The versioned settings are always in scope, as commands would otherwise
** ignore them without a warning.
*/
static int narrow_scope_rule(const NarrowScope *p, const char *zName){
  int nInclude, nExclude;
  if( strncmp(zName, ".fossil-settings/", 17)==0 ) return RULE_SETTINGS;

  /* A GLOB in --exclude always wins */
  if( narrow_glob_is_match(p->pExclude, zName) ) return RULE_EXCLUDE_GLOB;

  /* Then the longest path decides.  No --include is the same as "." */
  nInclude = p->pInclude ? narrow_longest_path(p->pInclude, zName) : 0;
  nExclude = narrow_longest_path(p->pExclude, zName);
  if( nInclude>nExclude ) return RULE_INCLUDE_PATH;
  if( nExclude>=0 ) return RULE_EXCLUDE_PATH;

  /* The rest is for files that no path matches */
  if( narrow_glob_is_match(p->pInclude, zName) ) return RULE_INCLUDE_GLOB;
  if( p->parentFiles && narrow_file_is_parent(p->pInclude, zName) ){
    return RULE_PARENT_FILES;
  }
  return RULE_NO_MATCH;
}

/*
** Return true if the file named zName is in the scope p.
*/
int narrow_scope_has_file(const NarrowScope *p, const char *zName){
  switch( narrow_scope_rule(p, zName) ){
    case RULE_SETTINGS:
    case RULE_INCLUDE_PATH:
    case RULE_INCLUDE_GLOB:
    case RULE_PARENT_FILES:
      return 1;
    default:
      return 0;
  }
}

/*
** Return the first GLOB in pList that matches the file named zName, or NULL.
*/
static const char *narrow_first_glob(Glob *pList, const char *zName){
  int i;
  for(i=0; pList && i<pList->nPattern; i++){
    Glob entry;
    entry.nPattern = 1;
    entry.azPattern = &pList->azPattern[i];
    if( narrow_glob_is_match(&entry, zName) ) return pList->azPattern[i];
  }
  return 0;
}

/*
** Return the longest path in pList that matches the file named zName.  There
** must be one.  The text is in memory from fossil_malloc().
*/
static char *narrow_matching_path(Glob *pList, const char *zName){
  int n = narrow_longest_path(pList, zName);
  return n==0 ? fossil_strdup(".") : fossil_strndup(zName, n);
}

/*
** Return text that tells why the file named zName is in the scope p, or why
** it is not.  The text is in memory from fossil_malloc().
*/
static char *narrow_scope_reason(const NarrowScope *p, const char *zName){
  switch( narrow_scope_rule(p, zName) ){
    case RULE_SETTINGS:
      return mprintf("versioned settings are always in scope");
    case RULE_EXCLUDE_GLOB:
      return mprintf("--exclude \"%s\"", narrow_first_glob(p->pExclude, zName));
    case RULE_INCLUDE_PATH:
      if( p->pInclude==0 ) return mprintf("does not match --exclude");
      return mprintf("--include \"%z\"",
                     narrow_matching_path(p->pInclude, zName));
    case RULE_EXCLUDE_PATH:
      return mprintf("--exclude \"%z\"",
                     narrow_matching_path(p->pExclude, zName));
    case RULE_INCLUDE_GLOB:
      return mprintf("--include \"%s\"", narrow_first_glob(p->pInclude, zName));
    case RULE_PARENT_FILES:
      return mprintf("--include-parent-files");
    default:
      return mprintf("does not match --include");
  }
}

/*
** Construct the TEMP table narrow_name(fnid), with the names of all files
** that are in the scope p.
*/
static void narrow_compute_name(const NarrowScope *p){
  Stmt q, ins;
  db_multi_exec(
    "DROP TABLE IF EXISTS temp.narrow_name;"
    "CREATE TEMP TABLE narrow_name(fnid INTEGER PRIMARY KEY);"
  );
  db_prepare(&ins, "INSERT INTO narrow_name(fnid) VALUES(:fnid)");
  db_prepare(&q, "SELECT fnid, name FROM filename");
  while( db_step(&q)==SQLITE_ROW ){
    if( narrow_scope_has_file(p, db_column_text(&q, 1)) ){
      db_bind_int(&ins, ":fnid", db_column_int(&q, 0));
      db_step(&ins);
      db_reset(&ins);
    }
  }
  db_finalize(&q);
  db_finalize(&ins);
}

/*
** Construct these TEMP tables for the scope p:
**
**    narrow_name(fnid)    Names of all files that are in scope
**    narrow_omit(rid)     Artifacts that a narrow clone does not need
**
** Only the content of a file can be omitted, and only if none of the names
** that the content ever had is in scope.  An artifact that is also used in
** some other way, such as an attachment, is not omitted.  Neither is an
** artifact that is private or that has not been pushed, as this might be
** the only copy.
*/
void narrow_compute_omit(const NarrowScope *p){
  narrow_compute_name(p);
  db_multi_exec(
    "DROP TABLE IF EXISTS temp.narrow_omit;"
    "CREATE TEMP TABLE narrow_omit(rid INTEGER PRIMARY KEY);"
    "INSERT INTO narrow_omit(rid)"
    " SELECT fid FROM mlink WHERE fid>0"
    " EXCEPT SELECT fid FROM mlink WHERE fnid IN narrow_name"
    " EXCEPT SELECT objid FROM event"
    " EXCEPT SELECT rid FROM tagxref"
    " EXCEPT SELECT blob.rid FROM attachment, blob WHERE blob.uuid=src"
    " EXCEPT SELECT rid FROM private"
    " EXCEPT SELECT rid FROM unsent;"
  );
}

/*
** Prevent versions of Fossil that do not know about narrow clones from using
** the repository.
**
** They refuse the newer aux-schema, but then suggest a rebuild, which would
** set aux-schema back to the value they know.  The constraint makes such a
** rebuild fail and roll back.  The name of the constraint is part of the
** error message that the user sees.
*/
static void narrow_lock(void){
  if( fossil_strcmp(db_get("aux-schema",""), AUX_SCHEMA_NARROW)==0 ) return;
  db_set("aux-schema", AUX_SCHEMA_NARROW, 0);
  db_multi_exec(
    "ALTER TABLE repository.config"
    " ADD CONSTRAINT \"narrow clone, needs a newer Fossil\""
    " CHECK( name<>'aux-schema' OR value>='2027' )"
  );
}

/*
** The scope of the check-out, once isLoaded is true.
*/
static struct {
  int isLoaded;
  NarrowScope scope;
} checkoutScope;

/*
** Save the scope p in the repository.  The repository is not narrow if that
** is all files.
*/
void narrow_set_scope(const NarrowScope *p){
  db_begin_transaction();
  db_unset("narrow-include", 0);
  db_unset("narrow-exclude", 0);
  db_unset("narrow-include-parent-files", 0);
  if( p->pExclude || (p->pInclude && !narrow_list_has_entry(p->pInclude,".")) ){
    if( p->pInclude ) db_set("narrow-include", p->zInclude, 0);
    if( p->pExclude ) db_set("narrow-exclude", p->zExclude, 0);
    if( p->parentFiles ) db_set("narrow-include-parent-files", "1", 0);
    narrow_lock();
  }
  db_end_transaction(0);
  narrow_free_scope(&checkoutScope.scope);
  checkoutScope.isLoaded = 0;
}

/*
** Return true if the file named zName is part of the check-out.  This is
** false if the file is omitted because the check-out is narrow, whether or
** not the repository has its content.
**
** All code that works on the files of a check-out must use this routine.  The
** scope of a check-out is the scope of its repository.
*/
int narrow_checkout_has_file(const char *zName){
  if( !checkoutScope.isLoaded ){
    narrow_get_scope(&checkoutScope.scope);
    checkoutScope.isLoaded = 1;
  }
  return narrow_scope_has_file(&checkoutScope.scope, zName);
}

/*
** Construct the TEMP table narrow_name(fnid), with the names of all files
** that are in the scope of the repository.
*/
void narrow_compute_scope_name(void){
  NarrowScope scope;
  narrow_get_scope(&scope);
  narrow_compute_name(&scope);
  narrow_free_scope(&scope);
}

/*
** Construct the TEMP table narrow_omitted, with all files of check-in vid
** that are omitted from a narrow check-out.  This includes files with shunned
** content, as only the name and the hash are needed.
*/
void narrow_load_omitted(int vid){
  Manifest *p;
  ManifestFile *pFile;
  Stmt ins;
  db_multi_exec(
    "DROP TABLE IF EXISTS temp.narrow_omitted;"
    "CREATE TEMP TABLE narrow_omitted("
    "  pathname TEXT PRIMARY KEY, uuid TEXT, isexe INT, islink INT"
    ");"
  );
  p = manifest_get(vid, CFTYPE_MANIFEST, 0);
  if( p==0 ) fossil_fatal("cannot read the manifest of check-in %d", vid);
  db_prepare(&ins, "INSERT INTO narrow_omitted VALUES(:name,:uuid,:exe,:link)");
  manifest_file_rewind(p);
  while( (pFile = manifest_file_next(p,0))!=0 ){
    if( pFile->zUuid==0 || narrow_checkout_has_file(pFile->zName) ) continue;
    db_bind_text(&ins, ":name", pFile->zName);
    db_bind_text(&ins, ":uuid", pFile->zUuid);
    db_bind_int(&ins, ":exe", manifest_file_mperm(pFile)==PERM_EXE);
    db_bind_int(&ins, ":link", manifest_file_mperm(pFile)==PERM_LNK);
    db_step(&ins);
    db_reset(&ins);
  }
  db_finalize(&ins);
  manifest_destroy(p);
}

/*
** Compare the check-out of check-in vid with the scope, which can have changed
** since the check-out was made.  Construct these TEMP tables:
**
**    narrow_missing       Files that are in scope but not in the check-out
**    narrow_extra(id)     VFILE entries of files that are no longer in scope
**
** A renamed file has the name that it has in vid.  Return the number of files
** in both tables.
*/
static int narrow_compare_checkout(int vid){
  Stmt q;
  int nDiff = 0;
  db_multi_exec(
    "DROP TABLE IF EXISTS temp.narrow_missing;"
    "CREATE TEMP TABLE narrow_missing(pathname TEXT, uuid TEXT, perm TEXT);"
    "DROP TABLE IF EXISTS temp.narrow_extra;"
    "CREATE TEMP TABLE narrow_extra(id INTEGER PRIMARY KEY);"
  );
  db_prepare(&q,
    "SELECT filename, uuid, perm FROM files_of_checkin WHERE checkinID=%d"
    "   AND filename NOT IN"
    "       (SELECT pathname FROM vfile WHERE vid=%d AND rid>0"
    "        UNION SELECT origname FROM vfile"
    "               WHERE vid=%d AND origname IS NOT NULL)",
    vid, vid, vid
  );
  while( db_step(&q)==SQLITE_ROW ){
    const char *zName = db_column_text(&q, 0);
    const char *zUuid = db_column_text(&q, 1);
    if( uuid_is_shunned(zUuid) || !narrow_checkout_has_file(zName) ) continue;
    db_multi_exec("INSERT INTO narrow_missing VALUES(%Q,%Q,%Q)",
                  zName, zUuid, db_column_text(&q, 2));
    nDiff++;
  }
  db_finalize(&q);
  db_prepare(&q, "SELECT id, coalesce(origname,pathname) FROM vfile"
                 " WHERE vid=%d AND rid>0", vid);
  while( db_step(&q)==SQLITE_ROW ){
    if( narrow_checkout_has_file(db_column_text(&q, 1)) ) continue;
    db_multi_exec("INSERT INTO narrow_extra VALUES(%d)", db_column_int(&q, 0));
    nDiff++;
  }
  db_finalize(&q);
  return nDiff;
}

/*
** Issue a fatal error if the files of the check-out are not those that are in
** scope.  This is the case after "fossil narrow" in another check-out of the
** same repository.  A command that adds, renames or commits files would take
** the missing ones for new or deleted files.
*/
void narrow_checkout_must_be_complete(void){
  int n;
  if( !repository_is_narrow() ) return;
  n = narrow_compare_checkout(db_lget_int("checkout", 0));
  if( n>0 ){
    fossil_fatal("the scope of this narrow clone has changed for %,d file%s of"
                 " this check-out - run \"fossil update\" first",
                 n, n==1 ? "" : "s");
  }
}

/*
** For the "status" command, tell if the files of the current check-out are
** not those that are in scope.
*/
void narrow_print_scope_change(void){
  int n;
  if( !repository_is_narrow() ) return;
  n = narrow_compare_checkout(db_lget_int("checkout", 0));
  if( n>0 ){
    fossil_print("%-13s changed for %,d file%s, run \"fossil update\"\n",
                 "scope:", n, n==1 ? "" : "s");
  }
}

/*
** Remove from the VFILE table the files that narrow_load_missing() has found
** to be no longer in scope.
*/
void narrow_unload_extra(void){
  if( !repository_is_narrow() ) return;
  db_multi_exec("DELETE FROM vfile WHERE id IN narrow_extra");
}

/*
** Add to the VFILE table the files of check-in vid that are in scope but not
** in the check-out.  Return the number of files with missing content, which
** are not added.
*/
int narrow_load_missing(int vid){
  Stmt q;
  int nNoContent = 0;
  if( !repository_is_narrow() || narrow_compare_checkout(vid)==0 ) return 0;
  db_multi_exec(
    "INSERT INTO vfile(vid,isexe,islink,rid,mrid,pathname)"
    " SELECT %d, perm IS 'x', perm IS 'l', rid, rid, pathname"
    "   FROM narrow_missing JOIN blob USING(uuid) WHERE size>=0",
    vid
  );
  db_prepare(&q, "SELECT pathname FROM narrow_missing"
                 " WHERE uuid NOT IN (SELECT uuid FROM blob WHERE size>=0)");
  while( db_step(&q)==SQLITE_ROW ){
    fossil_warning("content missing for %s", db_column_text(&q, 0));
    nNoContent++;
  }
  db_finalize(&q);
  return nNoContent;
}

/*
** Return true if a check-out cannot have both a file named zA and a file
** named zB, because the names are the same or because one of them is a
** directory in the other.  Letter case only matters if filenames are
** case-sensitive.
*/
static int narrow_names_collide(const char *zA, const char *zB){
  int nA = (int)strlen(zA);
  int nB = (int)strlen(zB);
  int n = nA<nB ? nA : nB;
  int c = filenames_are_case_sensitive() ? fossil_strncmp(zA, zB, n)
                                         : fossil_strnicmp(zA, zB, n);
  return c==0 && (nA==nB || zA[n]=='/' || zB[n]=='/');
}

/*
** Return the name of a file of manifest p that is omitted and that collides
** with the file named zName.  Return NULL if there is none.
*/
static const char *narrow_find_collision(Manifest *p, const char *zName){
  ManifestFile *pFile;
  manifest_file_rewind(p);
  while( (pFile = manifest_file_next(p,0))!=0 ){
    if( narrow_names_collide(zName, pFile->zName)
     && !narrow_checkout_has_file(pFile->zName)
    ){
      return pFile->zName;
    }
  }
  return 0;
}

/*
** Return true if the user has deleted or renamed the file named zName in
** the check-out of check-in vid.
*/
static int narrow_file_was_removed(int vid, const char *zName){
  return db_exists(
    "SELECT 1 FROM vfile"
    " WHERE vid=%d"
    "   AND ((pathname=%Q AND deleted)"
    "        OR (origname=%Q AND pathname<>origname))",
    vid, zName, zName
  );
}

/*
** Report a problem found by narrow_verify_checkin().  Do not print more than
** the first ten.
*/
static void narrow_checkin_error(int *pnErr, const char *zName, const char *z){
  if( ++*pnErr<=10 ) fossil_warning("%s: %s", zName, z);
}

/*
** This is a safety check for a commit from a narrow check-out.  Read the
** finished manifest pManifest of the new check-in, compare it with its parent
** vid, and stop with a fatal error if:
**
**   *  A file is gone that the user did not delete or rename.
**   *  An omitted file is not the same as in the parent.
**   *  A new file is not in scope, or its name collides with an omitted file.
**
** This does not use anything that the code that wrote the manifest has
** computed.  It must run before the check-in is stored, and does nothing if
** the repository is not narrow.
*/
void narrow_verify_checkin(int vid, Blob *pManifest){
  Manifest *pOld, *pNew;      /* The parent and the new check-in */
  ManifestFile *pFile;        /* A file of one of them */
  ManifestFile *pFileNew;     /* The same file in pNew */
  Blob copy, err;
  int nErr = 0;

  if( vid==0 || !repository_is_narrow() ) return;
  blob_zero(&err);
  blob_zero(&copy);
  blob_append(&copy, blob_buffer(pManifest), blob_size(pManifest));
  pNew = manifest_parse(&copy, 0, &err);
  if( pNew==0 ) fossil_fatal("the new manifest is malformed: %b", &err);
  pOld = manifest_get(vid, CFTYPE_MANIFEST, &err);
  if( pOld==0 ) fossil_fatal("cannot read the parent check-in: %b", &err);

  /* Files of the parent.  The check-out does not have the shunned ones. */
  manifest_file_rewind(pOld);
  while( (pFile = manifest_file_next(pOld,0))!=0 ){
    const char *zName = pFile->zName;
    if( pFile->zUuid==0 ) continue;
    pFileNew = manifest_file_seek(pNew, zName, 0);
    if( narrow_checkout_has_file(zName) ){
      if( pFileNew==0
       && !narrow_file_was_removed(vid, zName)
       && !uuid_is_shunned(pFile->zUuid)
      ){
        narrow_checkin_error(&nErr, zName, "missing from the check-out");
      }
    }else if( pFileNew==0
     || fossil_strcmp(pFileNew->zUuid, pFile->zUuid)!=0
     || manifest_file_mperm(pFileNew)!=manifest_file_mperm(pFile)
    ){
      narrow_checkin_error(&nErr, zName, "omitted file has changed");
    }
  }

  /* New files */
  manifest_file_rewind(pNew);
  while( (pFile = manifest_file_next(pNew,0))!=0 ){
    const char *zName = pFile->zName;
    const char *zOmitted;
    if( manifest_file_seek(pOld, zName, 0)!=0 ) continue;
    if( !narrow_checkout_has_file(zName) ){
      narrow_checkin_error(&nErr, zName,
                           "not in the scope of this narrow clone");
    }else if( (zOmitted = narrow_find_collision(pOld, zName))!=0 ){
      narrow_checkin_error(&nErr, zName,
                           mprintf("collides with omitted file %s", zOmitted));
    }
  }
  manifest_destroy(pNew);
  manifest_destroy(pOld);
  if( nErr ){
    fossil_fatal("commit stopped, as it would wrongly change or delete files"
                 " of the project: %d problem%s", nErr, nErr==1 ? "" : "s");
  }
}

/*
** Print the scope of the repository on one line that starts with zLabel.
** Print nothing if the repository is not narrow.
*/
void narrow_print_scope(const char *zLabel){
  char *z;
  if( !repository_is_narrow() ) return;
  z = db_text(0,
    "SELECT group_concat(substr(name,8) || ' ' || value, '; ')"
    "  FROM (SELECT name, value FROM config"
    "         WHERE name IN ('narrow-include','narrow-include-parent-files',"
    "                        'narrow-exclude')"
    "         ORDER BY name='narrow-exclude', name)"
  );
  fossil_print("%-13s %s\n", zLabel, z);
  fossil_free(z);
}

/*
** Return true if the repository is narrow.
*/
int repository_is_narrow(void){
  return db_exists("SELECT 1 FROM config"
                   " WHERE name IN ('narrow-include','narrow-exclude')");
}

/*
** Return the value that aux-schema must have in the repository.
*/
const char *narrow_aux_schema(void){
  return repository_is_narrow() ? AUX_SCHEMA_NARROW : AUX_SCHEMA_DEFAULT;
}

/*
** Issue a fatal error if the repository is narrow.  zCmd is the name of the
** command that does not support this.
*/
void narrow_not_supported(const char *zCmd){
  if( repository_is_narrow() ){
    fossil_fatal("\"%s\" is not supported in a narrow clone", zCmd);
  }
}

/*
** While narrow_pull() runs, this is the scope to use for the repository.  It
** is not saved yet.
*/
static const NarrowScope *pPullScope = 0;

/*
** Load the scope of the repository into *p, which the caller must free using
** narrow_free_scope().  Return false if the repository is not narrow.
**
** This does not use db_get(), as that falls back to the global_config table.
*/
int narrow_get_scope(NarrowScope *p){
  if( pPullScope ){
    p->zInclude = fossil_strdup(pPullScope->zInclude);
    p->zExclude = fossil_strdup(pPullScope->zExclude);
    p->parentFiles = pPullScope->parentFiles;
  }else{
    p->zInclude = db_text(0,
      "SELECT value FROM config WHERE name='narrow-include'");
    p->zExclude = db_text(0,
      "SELECT value FROM config WHERE name='narrow-exclude'");
    p->parentFiles = db_exists(
      "SELECT 1 FROM config WHERE name='narrow-include-parent-files'");
  }
  p->pInclude = glob_create(p->zInclude);
  p->pExclude = glob_create(p->zExclude);
  return p->pInclude!=0 || p->pExclude!=0;
}

/*
** Free the lists of the scope p.
*/
void narrow_free_scope(NarrowScope *p){
  fossil_free(p->zInclude);
  fossil_free(p->zExclude);
  glob_free(p->pInclude);
  glob_free(p->pExclude);
  memset(p, 0, sizeof(*p));
}

/*
** Add an entry of --include or --exclude to the TEMP table narrow_cone.  A
** GLOB is replaced by the directory that has all files that it can match.
** The root has the path "".  An entry that cannot be the name of a file is
** ignored.
*/
static void narrow_cone_add(const char *zEntry, int isIncluded){
  char *zPath;
  int n = narrow_path_length(zEntry);
  if( narrow_entry_is_glob(zEntry) ){
    n = (int)strcspn(zEntry, "*?[");
    while( n>0 && zEntry[n-1]!='/' ) n--;
    if( n>0 ) n--;
  }else if( n==1 && zEntry[0]=='.' ){
    n = 0;
  }
  zPath = mprintf("%.*s", n, zEntry);
  if( n==0 || file_is_simple_pathname(zPath, 0) ){
    db_multi_exec("REPLACE INTO narrow_cone VALUES(%Q,%d)", zPath, isIncluded);
  }
  fossil_free(zPath);
}

/*
** The most "pragma cone" cards in a request, and the most bytes in the path
** of such a card.  Servers need not accept more.
*/
#define NARROW_MAX_CONE       255
#define NARROW_MAX_CONE_PATH  4096

/*
** Return the "pragma cone" cards that tell a server about the scope p, in
** memory from fossil_malloc().  The result is an empty string if the server
** must send all files.
**
** The cone has only paths, and the longest one decides, as in p.  It can have
** more files than p, but never fewer:
**
**    *  A GLOB in --include becomes a directory, which has more files.
**    *  A GLOB in --exclude is left out.
**    *  If this gives the same path in both lists, it is included.
**
** The client omits the rest itself, so a server can ignore these cards.
*/
char *narrow_cone_cards(const NarrowScope *p){
  Blob cards;
  Stmt q;
  const char *zPragma;
  int i;
  int nCard = 0;
  int hasRoot;

  db_multi_exec(
    "DROP TABLE IF EXISTS temp.narrow_cone;"
    "CREATE TEMP TABLE narrow_cone(path TEXT PRIMARY KEY, isIncluded INT);"
  );
  for(i=0; p->pExclude && i<p->pExclude->nPattern; i++){
    const char *z = p->pExclude->azPattern[i];
    if( !narrow_entry_is_glob(z) ) narrow_cone_add(z, 0);
  }
  if( p->pInclude==0 ) narrow_cone_add(".", 1);
  for(i=0; p->pInclude && i<p->pInclude->nPattern; i++){
    narrow_cone_add(p->pInclude->azPattern[i], 1);
  }
  db_multi_exec("DELETE FROM narrow_cone WHERE path GLOB '.fossil-settings/*'");
  narrow_cone_add(".fossil-settings", 1);

  /* If the root is included, then so are the files in parent directories */
  hasRoot = db_exists("SELECT 1 FROM narrow_cone WHERE path=''");
  zPragma = p->parentFiles && !hasRoot ? "cone-parents" : "cone";

  /* Send only the paths that differ from the directory above that decides
  ** for them.  Servers can refuse the others. */
  blob_init(&cards, 0, 0);
  db_prepare(&q,
    "SELECT path, isIncluded FROM narrow_cone AS x"
    " WHERE isIncluded<>coalesce("
    "   (SELECT isIncluded FROM narrow_cone AS above"
    "     WHERE above.path<>x.path"
    "       AND (above.path='' OR"
    "            substr(x.path,1,length(above.path)+1)=above.path||'/')"
    "     ORDER BY length(above.path) DESC LIMIT 1), 0)"
    " ORDER BY path"
  );
  while( db_step(&q)==SQLITE_ROW ){
    const char *zPath = db_column_text(&q, 0);
    blob_appendf(&cards, "pragma %s %F\n",
                 db_column_int(&q, 1) ? zPragma : "cone-not",
                 zPath[0] ? zPath : ".");
    nCard++;
  }
  db_finalize(&q);
  if( (hasRoot && nCard==1) || nCard>NARROW_MAX_CONE ) blob_truncate(&cards, 0);
  return blob_str(&cards);
}

/*
** Load the "pragma cone" cards in pCards into the scope *p, which the caller
** must free using narrow_free_scope().  This is for a server, so do not trust
** the cards.  Return false if they are not valid, or if there are none.
*/
static int narrow_parse_cone(Blob *pCards, NarrowScope *p){
  Blob line;
  Blob aToken[4];
  Blob include = empty_blob;
  Blob exclude = empty_blob;
  int nCard = 0;
  int nParents = 0;         /* Number of cone-parents cards */
  int nNot = 0;             /* Number of cone-not cards */
  int isValid = 1;
  int i;

  blob_zero(&line);
  blobarray_zero(aToken, count(aToken));
  while( isValid && blob_line(pCards, &line) ){
    int isNot;
    char *zPath;
    if( blob_tokenize(&line, aToken, count(aToken))!=3
     || blob_size(&aToken[2])>NARROW_MAX_CONE_PATH
     || ++nCard>NARROW_MAX_CONE
    ){
      isValid = 0;
      break;
    }
    isNot = blob_eq(&aToken[1], "cone-not");
    nNot += isNot;
    nParents += blob_eq(&aToken[1], "cone-parents");
    zPath = mprintf("%b", &aToken[2]);
    defossilize(zPath);
    /* All paths are literal, so a GLOB is not valid.  The path is between
    ** quotes in the list, so it cannot have a quote. */
    isValid = strpbrk(zPath, "*?[\"")==0
           && (strcmp(zPath, ".")==0 || file_is_simple_pathname(zPath, 0));
    blob_appendf(isNot ? &exclude : &include, "\"%s\",", zPath);
    fossil_free(zPath);
  }
  p->zInclude = blob_str(&include);
  p->zExclude = blob_str(&exclude);
  p->pInclude = glob_create(p->zInclude);
  p->pExclude = glob_create(p->zExclude);
  p->parentFiles = nParents>0;
  if( p->pInclude==0 ) return 0;
  if( nParents>0 && nParents+nNot<nCard ) return 0;
  for(i=0; i<p->pInclude->nPattern; i++){
    if( narrow_list_has_entry(p->pExclude, p->pInclude->azPattern[i]) ){
      return 0;
    }
  }
  return isValid;
}

/*
** Compute the TEMP table narrow_omit, with the artifacts that a server does
** not send to a client that sent the "pragma cone" cards in pCards.  Return
** false if the server must send everything.
*/
int narrow_compute_cone(Blob *pCards){
  NarrowScope scope;
  int isValid = narrow_parse_cone(pCards, &scope);
  if( isValid ) narrow_compute_omit(&scope);
  narrow_free_scope(&scope);
  return isValid;
}

/*
** Return true if the artifact rid is in the TEMP table narrow_omit.
*/
int narrow_rid_is_omitted(int rid){
  static Stmt q;
  int isOmitted;
  db_static_prepare(&q, "SELECT 1 FROM narrow_omit WHERE rid=:rid");
  db_bind_int(&q, ":rid", rid);
  isOmitted = db_step(&q)==SQLITE_ROW;
  db_reset(&q);
  return isOmitted;
}

/*
** Return true if a narrow clone keeps the artifact rid, but omits srcid.  A
** server must not send rid as a delta of srcid then.  If it omits both, then
** a delta is better, as it is smaller.
*/
int narrow_lacks_source(int rid, int srcid){
  return narrow_rid_is_omitted(srcid) && !narrow_rid_is_omitted(rid);
}

/*
** Remove from the narrow_omit table all artifacts that are needed to expand
** a delta of an artifact that is not in that table.  If bNamed is true, do
** this only for deltas of artifacts that are a file of some check-in.
*/
static void narrow_keep_delta_sources(int bNamed){
  do{
    db_multi_exec(
      "DELETE FROM narrow_omit WHERE rid IN"
      " (SELECT srcid FROM delta WHERE rid NOT IN narrow_omit"
      "   AND (%d OR EXISTS(SELECT 1 FROM mlink WHERE fid=delta.rid)))",
      !bNamed
    );
  }while( db_changes()>0 );
}

/*
** Construct the TEMP table narrow_hint(uuid), for the artifacts that a server
** says are omitted files, by "pragma cone-omit" cards.  This helps for the
** members of a new cluster, until the check-ins that name them are known.
**
** This is done at the start of each sync and forgets the old hints, so that a
** wrong one does not keep an artifact away forever.
*/
void narrow_hint_reset(void){
  db_multi_exec(
    "DROP TABLE IF EXISTS temp.narrow_hint;"
    "CREATE TEMP TABLE narrow_hint(uuid TEXT PRIMARY KEY) WITHOUT ROWID;"
  );
}

/*
** Add the artifact zUuid to the TEMP table narrow_hint.
*/
void narrow_hint_add(const char *zUuid){
  db_multi_exec("INSERT OR IGNORE INTO narrow_hint VALUES(%Q)", zUuid);
}

/*
** Return an SQL term to add to the WHERE clause of a query on the PHANTOM
** table, so that it finds only the phantoms to request from a server.
**
** The term is an empty string if the repository is not narrow.  If it is
** narrow, the term uses the TEMP table narrow_omit(rid), constructed here,
** which has all phantoms that must not be requested.
**
** A phantom that no check-in names yet might be a check-in, so it is
** requested, unless the server has said that it is an omitted file.
*/
const char *narrow_phantom_filter(void){
  NarrowScope scope;
  const char *zAnd = "";
  if( narrow_get_scope(&scope) ){
    narrow_compute_omit(&scope);
    narrow_free_scope(&scope);
    if( db_table_exists("temp","narrow_hint") ){
      db_multi_exec(
        "INSERT OR IGNORE INTO narrow_omit(rid)"
        " SELECT rid FROM narrow_hint JOIN blob USING(uuid)"
        "  WHERE NOT EXISTS(SELECT 1 FROM mlink WHERE fid=blob.rid)"
      );
    }
    /* A server sends a new version of a file as a delta of the prior one,
    ** often before the check-in that names it.  Do not request the prior
    ** version until it is known that the new one is in scope, unless there
    ** is nothing else to wait for. */
    narrow_keep_delta_sources(1);
    if( !db_exists("SELECT rid FROM phantom WHERE rid NOT IN narrow_omit"
                   " EXCEPT SELECT rid FROM private") ){
      narrow_keep_delta_sources(0);
    }
    zAnd = " AND phantom.rid NOT IN narrow_omit";
  }
  return zAnd;
}

/*
** Return true if the repository has phantoms to request from a server.
*/
int phantoms_are_wanted(void){
  return db_exists("SELECT 1 FROM phantom WHERE 1 %s",
                   narrow_phantom_filter()/*safe-for-%s*/);
}

/*
** If the repository is narrow, delete all content that is out of scope.
** The deleted artifacts become phantoms.  Return how many there are.
**
** This does nothing while narrow_pull() runs, as the repository still has its
** old scope.
**
** This does not make the repository file smaller.  Use VACUUM for that.
*/
int narrow_prune(void){
  NarrowScope scope;
  Bag toUndelta;
  Stmt q;
  int rid;
  int nPrune;

  if( pPullScope || !narrow_get_scope(&scope) ) return 0;
  db_begin_transaction();
  narrow_compute_omit(&scope);
  narrow_free_scope(&scope);

  /* Expand the artifacts to keep that are a delta of one to delete */
  bag_init(&toUndelta);
  db_prepare(&q, "SELECT rid FROM delta"
                 " WHERE srcid IN narrow_omit AND rid NOT IN narrow_omit");
  while( db_step(&q)==SQLITE_ROW ){
    bag_insert(&toUndelta, db_column_int(&q, 0));
  }
  db_finalize(&q);
  for(rid=bag_first(&toUndelta); rid>0; rid=bag_next(&toUndelta, rid)){
    content_undelta(rid);
    verify_before_commit(rid);
  }
  bag_clear(&toUndelta);

  /* An artifact cannot be expanded if its delta chain ends at a phantom.
  ** Keep all of that chain, so that it works again when the phantom gets
  ** its content. */
  narrow_keep_delta_sources(0);

  nPrune = db_int(0, "SELECT count(*) FROM blob"
                     " WHERE rid IN narrow_omit AND size>=0");
  db_multi_exec(
    "UPDATE blob SET rcvid=0, size=-1, content=NULL"
    " WHERE rid IN narrow_omit AND size>=0;"
    "DELETE FROM delta WHERE rid IN narrow_omit;"
    "INSERT OR IGNORE INTO phantom SELECT rid FROM narrow_omit;"
  );
  content_clear_cache(0);
  db_end_transaction(0);
  return nPrune;
}

/*
** Return the arguments of all occurrences of the command-line option zLong
** or zShort as one comma-separated list, or NULL if there are none.  The list
** is in memory from fossil_malloc().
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
** Load the scope of the command-line options into *p, which the caller must
** free using narrow_free_scope().  It is a fatal error if the options
** contradict each other.  This does not need a repository.
*/
void narrow_find_options(NarrowScope *p){
  int i;
  int hasParent = 0;
  p->zExclude = narrow_find_list("exclude", "X");
  p->zInclude = narrow_find_list("include", 0);
  p->pInclude = glob_create(p->zInclude);
  p->pExclude = glob_create(p->zExclude);
  p->parentFiles = find_option("include-parent-files", 0, 0)!=0;

  if( narrow_list_has_entry(p->pExclude, ".") ){
    fossil_fatal("--exclude \".\" would omit all files");
  }
  for(i=0; p->pInclude && i<p->pInclude->nPattern; i++){
    const char *z = p->pInclude->azPattern[i];
    if( narrow_list_has_entry(p->pExclude, z) ){
      fossil_fatal("\"%s\" is in both --include and --exclude", z);
    }
    if( narrow_entry_has_parent(z) ) hasParent = 1;
  }
  if( p->parentFiles && !hasParent ){
    fossil_fatal("--include-parent-files needs a path in --include,"
                 " or a GLOB with wildcards only at the end");
  }
}

/*
** Print a warning and return false if the --include list of the scope p
** leaves no file in scope.  Otherwise compute the TEMP tables of
** narrow_compute_omit() for p.
*/
int narrow_scope_is_valid(const NarrowScope *p){
  NarrowScope listed = *p;
  listed.parentFiles = 0;
  narrow_compute_name(&listed);
  if( p->pInclude!=0
   && db_exists("SELECT 1 FROM filename")
   && !db_exists("SELECT 1 FROM narrow_name JOIN filename USING(fnid)"
                 " WHERE name NOT GLOB '.fossil-settings/*'")
  ){
    fossil_warning("no file is in scope with --include \"%s\"", p->zInclude);
    return 0;
  }
  narrow_warn_unused(p->pInclude, "--include");
  narrow_warn_unused(p->pExclude, "--exclude");
  narrow_compute_omit(p);
  return 1;
}

/*
** Print the scope p of the repository, and how much it omits.
*/
static void narrow_show(const NarrowScope *p){
  narrow_compute_omit(p);
  if( p->zInclude ) fossil_print("include:      %s\n", p->zInclude);
  if( p->parentFiles ) fossil_print("              and parent files\n");
  if( p->zExclude ) fossil_print("exclude:      %s\n", p->zExclude);
  fossil_print("in scope:     %,d of %,d filenames\n",
               db_int(0, "SELECT count(*) FROM narrow_name"),
               db_int(0, "SELECT count(*) FROM filename"));
  fossil_print("omitted:      %,d artifacts\n",
               db_int(0, "SELECT count(*) FROM narrow_omit"));
}

/*
** Return true if a filename is in the scope pOld but not in pNew.
*/
static int narrow_scope_has_shrunk(
  const NarrowScope *pOld,
  const NarrowScope *pNew
){
  Stmt q;
  int hasShrunk = 0;
  db_prepare(&q, "SELECT name FROM filename");
  while( !hasShrunk && db_step(&q)==SQLITE_ROW ){
    const char *zName = db_column_text(&q, 0);
    hasShrunk = narrow_scope_has_file(pOld, zName)
             && !narrow_scope_has_file(pNew, zName);
  }
  db_finalize(&q);
  return hasShrunk;
}

/*
** Issue a fatal error if deleting the content of the artifacts in the TEMP
** table narrow_omit could lose work of the user.
*/
static void narrow_must_be_safe_to_delete(void){
  /* Without a remote, there might be no other copy */
  if( db_get("last-sync-url", 0)==0 ){
    fossil_fatal("no remote that has the files to delete -"
                 " see \"fossil remote\"");
  }
  if( !g.localOpen ) return;
  if( unsaved_changes(0) ){
    fossil_fatal("there are unsaved changes in the current check-out");
  }
  if( db_table_has_column("localdb", "stashfile", "hash")
   && db_exists("SELECT 1 FROM stashfile JOIN blob ON blob.uuid=stashfile.hash"
                " WHERE blob.rid IN narrow_omit AND blob.size>=0")
  ){
    fossil_fatal("the stash has changes of files that the new scope omits");
  }
}

/*
** Return the number of artifacts to request from a server, once the
** repository has the scope for which narrow_compute_omit() was called.
*/
static int narrow_count_wanted(void){
  return db_int(0, "SELECT count(*) FROM phantom"
                   " WHERE rid NOT IN narrow_omit"
                   "   AND rid NOT IN (SELECT rid FROM private)");
}

/*
** Pull from the default remote, which gets the content of all files in the
** scope p.  The repository keeps its own scope.  Stop with a fatal error if
** the pull fails.
*/
static void narrow_pull(const NarrowScope *p){
  int nErr;
  url_parse(0, URL_PROMPT_PW|URL_USE_CONFIG);
  if( g.url.protocol==0 ){
    fossil_fatal("no remote to get the files from - see \"fossil remote\"");
  }
  if( g.zHttpAuth==0 ) g.zHttpAuth = get_httpauth();
  user_select();
  url_enable_proxy("via proxy: ");
  fossil_print("Pull from %s\n", g.url.canonical);
  pPullScope = p;
  nErr = client_sync(SYNC_PULL, 0, 0, 0, 0);
  pPullScope = 0;
  if( nErr ) fossil_fatal("pull failed, the scope has not changed");
}

/*
** Run "fossil update" for the current version vid, which adds and removes the
** files that narrow_compare_checkout() finds.  "fossil undo" cannot undo this,
** as it would not restore the scope.
*/
static void narrow_update_checkout(int vid){
  static char *azArg[4];
  azArg[0] = g.argv[0];
  azArg[1] = "update";
  azArg[2] = rid_to_uuid(vid);
  azArg[3] = "--nosync";
  g.argv = azArg;
  g.argc = count(azArg);
  undo_only_on_error();
  update_cmd();
}

/*
** Replace the scope of the repository by pNew.  Get the content of the files
** that this adds, delete the content of those that it omits, and do the same
** in the check-out.  If something fails, then the scope, the check-out and the
** content that the repository had before stay as they are.
*/
static void narrow_change_scope(const NarrowScope *pNew, int dryRunFlag){
  NarrowScope old;
  int vid = g.localOpen ? db_lget_int("checkout", 0) : 0;
  int nWanted;
  int hasShrunk;

  if( !narrow_get_scope(&old) ) fossil_fatal("not a narrow clone");
  if( pNew->pExclude==0 && narrow_list_has_entry(pNew->pInclude, ".") ){
    fossil_fatal("a narrow clone cannot become a full one, make a new clone");
  }
  if( !narrow_scope_is_valid(pNew) ) fossil_exit(1);
  hasShrunk = narrow_scope_has_shrunk(&old, pNew);
  narrow_free_scope(&old);
  if( hasShrunk ) narrow_must_be_safe_to_delete();
  narrow_print_scope("old scope:");
  narrow_show(pNew);
  nWanted = narrow_count_wanted();
  fossil_print("to get:       %,d artifacts\n", nWanted);
  fossil_print("to delete:    %,d artifacts\n",
               db_int(0, "SELECT count(*) FROM blob"
                         " WHERE rid IN narrow_omit AND size>=0"));
  if( dryRunFlag ){
    fossil_print("Dry-run mode: no changes were made.\n");
    return;
  }

  if( nWanted>0 ){
    narrow_pull(pNew);
    narrow_compute_omit(pNew);
    nWanted = narrow_count_wanted();
    if( nWanted>0 ){
      fossil_warning("the server does not have %,d of the artifacts", nWanted);
    }
  }
  db_begin_transaction();
  narrow_set_scope(pNew);
  narrow_prune();
  if( vid && narrow_compare_checkout(vid)>0 ) narrow_update_checkout(vid);
  db_end_transaction(0);
  undo_discard();
  if( hasShrunk ){
    db_unprotect(PROTECT_ALL);
    db_multi_exec("VACUUM repository");
    db_protect_pop();
  }
}

/*
** Print whether zPath is in the scope p, and why.  If it is a directory, then
** print how many of the filenames under it are in scope.
*/
static void narrow_test_path(const NarrowScope *p, const char *zPath){
  Stmt q;
  int nAll = 0;
  int nInScope = 0;
  char *zDir = strcmp(zPath, ".")==0 ? mprintf("") : mprintf("%s/", zPath);

  db_prepare(&q, "SELECT name FROM filename WHERE substr(name,1,%d)=%Q",
             (int)strlen(zDir), zDir);
  while( db_step(&q)==SQLITE_ROW ){
    nAll++;
    nInScope += narrow_scope_has_file(p, db_column_text(&q, 0));
  }
  db_finalize(&q);
  if( nAll>0 ){
    const char *zState = nInScope==nAll ? "in scope" : "partly";
    fossil_print("%-9s %s: %,d of %,d filenames\n",
                 nInScope==0 ? "omitted" : zState, zPath, nInScope, nAll);
  }else{
    fossil_print("%-9s %s: %z\n",
                 narrow_scope_has_file(p, zPath) ? "in scope" : "omitted",
                 zPath, narrow_scope_reason(p, zPath));
  }
  fossil_free(zDir);
}

/*
** COMMAND: narrow*
**
** Usage: %fossil narrow ?SUBCOMMAND? ?OPTIONS?
**
** Show or change which files a narrow clone has.  A narrow clone has all
** check-ins, but omits the content of some files.  The --include and --exclude
** options of the [[clone]] command make one.  The files that it has are its
** scope.
**
** > fossil narrow
**
**       Show the scope, and how much it omits.
**
** > fossil narrow ?--include LIST? ?--exclude LIST? ?--include-parent-files?
**
**       Replace the scope.  This pulls the content that is missing from the
**       default remote, and adds the files to the current check-out, which
**       stays at the same version.  If something fails, then nothing changes.
**
**       Files that are no longer in scope are removed from the check-out, and
**       their content is deleted from the repository.  The check-out must not
**       have unsaved changes then.  Content that is private or has not been
**       pushed is kept.
**
**       "fossil undo" cannot undo this, but the old scope is shown, and using
**       it again gets the files back.  If the repository has other check-outs,
**       then run "fossil update" in each of them.  They cannot commit before
**       that.  If they have stashed changes of files that will be deleted,
**       apply or drop those first.
**
** > fossil narrow test PATH ...
**
**       Tell if the file PATH is in scope, and which part of the scope has
**       decided it.  The file does not have to exist.  If PATH is a directory,
**       then tell how many of the filenames under it are in scope, including
**       the names that only older check-ins have.
**
** The content of a file is kept if any of the names that it ever had is in
** the scope that --include and --exclude give.  Without --include, that is
** all names that do not match --exclude.  If a name matches both, then:
**
**    *  A GLOB in --exclude always wins.
**    *  Otherwise the longest path wins, as it is the most specific.
**    *  A path in --exclude wins over a GLOB in --include.
**
** The files in a directory often need some files of the directories above
** it, such as makefiles.  Use --include-parent-files to keep those too.  With
** "--include src/foo" or "--include src/f*", this adds the files directly in
** src and in the root that do not match --exclude, but not the other
** directories there.  A GLOB adds none if it has wildcards before its last
** "/", or at its start.
**
** The versioned settings in the .fossil-settings directory are always kept.
** It is an error if --include is used and no other file is kept, or if an
** entry is in both lists.  There is a warning for each entry that matches
** no file.
**
** The LIST argument to --exclude and --include is a comma-separated list.
** Both options can be repeated, which is the same as one longer list.
** An entry is the name of a file, or of a directory with everything under
** it, or a GLOB for such names, in which "*" also matches "/".  Entries work
** as in the "ignore-glob" setting, and "." is all files.  An entry may
** optionally be enclosed in "..." or '...' so that it may contain commas.
**
** Options:
**    -B|--httpauth USER:PASS Add HTTP Basic Authorization to requests
**    -n|--dry-run            Only show what the new scope would be
**    -X|--exclude LIST       Omit the content of these files
**    --include LIST          Omit the content of all other files
**    --include-parent-files  Also keep the files, such as makefiles, that are
**                            directly in the directories above --include
**    --proxy PROXY           Use the specified HTTP proxy
**    -R|--repository REPO    Use repository REPO
**    -c|--ssh-command SSH    Use SSH as the "ssh" command
**
** See also: [[clone]], [[update]]
*/
void narrow_cmd(void){
  NarrowScope scope;
  const char *zCmd;
  int n, i;
  int dryRunFlag;

  narrow_find_options(&scope);
  dryRunFlag = find_option("dry-run","n",0)!=0;
  g.zHttpAuth = fossil_strdup(find_option("httpauth","B",1));
  url_proxy_options();
  clone_ssh_find_options();
  db_find_and_open_repository(0, 0);

  /* We should be done with options.. */
  verify_all_options();

  if( scope.pInclude || scope.pExclude ){
    if( g.argc>2 ) usage("?--include LIST? ?--exclude LIST?");
    narrow_change_scope(&scope, dryRunFlag);
    narrow_free_scope(&scope);
    return;
  }

  zCmd = g.argc>2 ? g.argv[2] : "";
  n = (int)strlen(zCmd);
  if( !(n==0 || (g.argc>3 && strncmp(zCmd, "test", n)==0)) ){
    usage("?test PATH ...?");
  }
  if( !narrow_get_scope(&scope) ){
    fossil_print("not a narrow clone, all files are in scope\n");
  }else if( n==0 ){
    narrow_show(&scope);
  }else{
    for(i=3; i<g.argc; i++){
      Blob path;
      if( g.localOpen ){
        file_tree_name(g.argv[i], &path, 0, 1);
      }else{
        file_simplify_name(g.argv[i], -1, 0);
        blob_init(&path, g.argv[i], -1);
      }
      narrow_test_path(&scope, blob_str(&path));
      blob_reset(&path);
    }
  }
  narrow_free_scope(&scope);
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
** The --include and --exclude options are those of [[clone]].  See the
** [[narrow]] command for how they work.
**
** The names that --list and --omitted show are those of all check-ins, and
** not only of the latest one.
**
** Options:
**    -X|--exclude LIST       Files, directories and GLOBs to omit
**    --include LIST          Files, directories and GLOBs to keep
**    --include-parent-files  Also keep the files, such as makefiles, that are
**                            directly in the directories above --include
**    -l|--list               Also list the names of files that are kept
**    --omitted               Like --list, but for files that are omitted
**    --pragma                Only show the "pragma" cards that a sync sends to
**                            tell the server about the scope
**    -R|--repository REPO    Use repository REPO
*/
void test_narrow_cmd(void){
  NarrowScope scope;
  int listFlag;
  int omittedFlag;
  int pragmaFlag;
  int nName, nNameOmit;       /* Number of filenames */
  int nBlob, nBlobOmit;       /* Number of artifacts with content */
  i64 szBlob, szOmit;         /* Bytes of storage used by those artifacts */
  Stmt q;

  narrow_find_options(&scope);
  listFlag = find_option("list","l",0)!=0;
  omittedFlag = find_option("omitted",0,0)!=0;
  pragmaFlag = find_option("pragma",0,0)!=0;
  db_find_and_open_repository(0, 0);

  /* We should be done with options.. */
  verify_all_options();
  if( g.argc!=2 ) usage("?OPTIONS?");

  if( pragmaFlag ){
    fossil_print("%s", narrow_cone_cards(&scope));
    return;
  }
  if( !narrow_scope_is_valid(&scope) ) fossil_exit(1);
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
  narrow_free_scope(&scope);
}

/*
** COMMAND: test-narrow-prune
**
** Usage: %fossil test-narrow-prune ?OPTIONS? REPOSITORY
**
** Turn REPOSITORY into a narrow clone, by deleting the content of all files
** that --include and --exclude omit.  See the [[narrow]] command for the
** meaning of these options.  At least one of them is required.
**
** This is for testing only.  USE IT ONLY ON A COPY OF A REPOSITORY.  The
** content is permanently deleted, and most other commands do not know yet
** about narrow clones.  Merge refuses to run, and older versions of Fossil
** refuse to use REPOSITORY.
**
** The user is prompted to confirm unless the --force option is used.
**
** Options:
**    -f|--force              Do not prompt for confirmation
**    -X|--exclude LIST       Files, directories and GLOBs to omit
**    --include LIST          Files, directories and GLOBs to keep
**    --include-parent-files  Also keep the files, such as makefiles, that are
**                            directly in the directories above --include
*/
void test_narrow_prune_cmd(void){
  NarrowScope scope;
  int forceFlag;
  int nPrune;
  i64 szBefore;

  narrow_find_options(&scope);
  forceFlag = find_option("force","f",0)!=0;

  /* We should be done with options.. */
  verify_all_options();
  if( g.argc!=3 || (scope.pInclude==0 && scope.pExclude==0) ){
    usage("?--include LIST? ?--exclude LIST? REPOSITORY");
  }
  db_open_repository(g.argv[2]);
  if( !narrow_scope_is_valid(&scope) ) fossil_exit(1);
  if( !forceFlag ){
    Blob ans;
    char cReply;
    prompt_user(
         "This permanently deletes content from the repository.\n"
         "Use it only on a copy.  Continue (y/N)? ", &ans);
    cReply = blob_str(&ans)[0];
    if( cReply!='y' && cReply!='Y' ){
      fossil_exit(1);
    }
  }
  szBefore = file_size(g.argv[2], ExtFILE);
  db_begin_transaction();
  narrow_set_scope(&scope);
  nPrune = narrow_prune();
  db_end_transaction(0);
  db_unprotect(PROTECT_ALL);
  db_multi_exec("VACUUM");
  db_protect_pop();
  db_close(1);
  fossil_print("%,d artifacts deleted\n", nPrune);
  fossil_print("repository size: %,lld bytes, was %,lld\n",
               file_size(g.argv[2], ExtFILE), szBefore);
  narrow_free_scope(&scope);
}
