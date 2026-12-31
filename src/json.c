/*
** Copyright (c) 2011-2022 D. Richard Hipp
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the Simplified BSD License (also
** known as the "2-Clause License" or "FreeBSD License".)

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
** Code to write and read JSON, and for the JSON API.
**
** Everything here that writes or reads JSON does so with the JSON functions
** of SQLite.  Do not make JSON with printf():  see "Writing JSON" below.
**
** The JSON API's public interface is documented at:
**
** https://fossil-scm.org/fossil/doc/trunk/www/json-api/index.md
**
** Notes for hackers...
**
** Here's how command/page dispatching works: json_page_top() (in HTTP mode) or
** json_cmd_top() (in CLI mode) catch the "json" path/command. Those functions
** then dispatch to a JSON-mode-specific command/page handler with the type
** fossil_json_f().
** See the API docs for that typedef (below) for the semantics of the callbacks.
**
**
*/
#include "VERSION.h"
#include "config.h"
#include "json.h"
#include <assert.h>
#include <time.h>

/*
** Writing JSON.
**
** A Json object is a JSON document that is being written, from start to end.
** For example, this writes {"name":"...","sizes":[1,2]}:
**
**     Json j;
**     json_init(&j);
**     json_open_object(&j, 0);
**     json_add_str(&j, "name", zName);
**     json_open_array(&j, "sizes");
**     json_add_int(&j, 0, 1);
**     json_add_int(&j, 0, 2);
**     json_close(&j);
**     json_close(&j);
**     json_print(&j, 0);
**
** The second argument of each function that adds a value is its key in the
** object that is open.  It is 0 in an array, and for the document itself.
** The keys of an object must differ.  Text can hold any bytes:  see
** json_repair_utf8().
**
** After json_init_lines() instead of json_init(), the document has a line for
** each member of the outermost object, and for each element of an array that
** is such a member.  This is for the output of commands, so that people and
** programs such as grep can work with it.
**
** json_finish(), which json_print() calls, is the only way to get the
** finished text.  It checks that the text is valid JSON.
*/
#if INTERFACE
#define JSON_MX_DEPTH 50      /* Limit on nested objects and arrays */
struct Json {
  Blob out;                   /* The text so far */
  int nDepth;                 /* Number of objects and arrays now open */
  int bLines;                 /* True to use a line for each member */
  char aClose[JSON_MX_DEPTH]; /* What closes each of them: '}' or ']' */
};

/*
** The types of a JSON value
*/
#define JSON_TYPE_NONE    0   /* There is no such value */
#define JSON_TYPE_NULL    1
#define JSON_TYPE_TRUE    2
#define JSON_TYPE_FALSE   3
#define JSON_TYPE_INTEGER 4   /* A number without a fraction or an exponent */
#define JSON_TYPE_REAL    5   /* Any other number */
#define JSON_TYPE_STRING  6
#define JSON_TYPE_ARRAY   7
#define JSON_TYPE_OBJECT  8

/*
** A member of a JSON object that was read, in a list of all of them.
*/
struct JsonMember {
  char *zKey;                 /* The key */
  int eType;                  /* The type of the value, a JSON_TYPE */
  char *zValue;               /* The value.  See json_members(). */
  JsonMember *pNext;          /* Next member of the same object */
};
#endif

/*
** The statements that this file uses, prepared at their first use.
*/
#define JSON_SQL_QUOTE    0
#define JSON_SQL_VALID    1
#define JSON_SQL_PRETTY   2
#define JSON_SQL_ERRPOS   3
#define JSON_SQL_TYPE     4
#define JSON_SQL_MEMBERS  5
#define JSON_SQL_RAW      6
static const char *const azJsonSql[] = {
  /* QUOTE  */ "SELECT json_quote(?1)",
  /* VALID  */ "SELECT json_valid(?1,1)",
  /* PRETTY */ "SELECT json_pretty(?1,?2)",
  /* ERRPOS */ "SELECT json_error_position(?1)",
  /* TYPE   */ "SELECT json_type(?1)",
  /* MEMBERS*/ "SELECT type, key, value FROM json_each(?1)",
  /* RAW    */ "SELECT ?1 -> fullkey FROM json_each(?1) WHERE key=?2 LIMIT 1",
};

/*
** The database connection that runs them.  It is not g.db, because Fossil
** must be able to send a JSON error message when it has no repository, or
** one that is locked or damaged.
*/
static struct {
  sqlite3 *db;                              /* An empty in-memory database */
  int bOpening;                             /* True while db is being opened */
  sqlite3_stmt *aStmt[count(azJsonSql)];    /* Prepared azJsonSql[] */
} jsonDb;

/*
** Close the database connection that the JSON functions use.  This must
** precede any call to sqlite3_shutdown().  The connection opens again if
** it is needed again.
*/
void json_shutdown(void){
  int i;
  for(i=0; i<count(jsonDb.aStmt); i++) sqlite3_finalize(jsonDb.aStmt[i]);
  sqlite3_close(jsonDb.db);
  memset(&jsonDb, 0, sizeof(jsonDb));
}

/*
** Return true if the database connection being opened is the one for the JSON
** functions.  The "fossil sql" command has SQLite call a function for each
** new connection, to make it the connection to the repository.  This one
** must be left alone.
*/
int json_is_opening_db(void){
  return jsonDb.bOpening;
}

/*
** Stop because of an error in jsonDb.  The likely cause is a lack of memory,
** or a string longer than SQLite allows.  This must not try to write JSON.
*/
static NORETURN void json_db_fatal(void){
  fprintf(stderr, "%s: cannot process JSON: %s\n", g.argv[0],
          jsonDb.db ? sqlite3_errmsg(jsonDb.db) : "out of memory");
  fossil_exit(1);
}

/*
** Return the statement azJsonSql[eSql], with the nText bytes at zText as its
** first parameter.  zText must not change until json_sql_done().
*/
static sqlite3_stmt *json_sql(int eSql, const char *zText, int nText){
  sqlite3_stmt *pStmt = jsonDb.aStmt[eSql];
  if( pStmt==0 ){
    if( jsonDb.db==0 ){
      int rc;
      jsonDb.bOpening = 1;
      rc = sqlite3_open_v2(":memory:", &jsonDb.db,
                           SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE, 0);
      jsonDb.bOpening = 0;
      if( rc!=SQLITE_OK ) json_db_fatal();
    }
    if( sqlite3_prepare_v3(jsonDb.db, azJsonSql[eSql], -1,
                           SQLITE_PREPARE_PERSISTENT, &pStmt, 0)!=SQLITE_OK ){
      json_db_fatal();
    }
    jsonDb.aStmt[eSql] = pStmt;
  }
  if( sqlite3_bind_text(pStmt, 1, zText, nText, SQLITE_STATIC)!=SQLITE_OK ){
    json_db_fatal();
  }
  return pStmt;
}

/*
** Run a statement from json_sql().  Return true if it has a row.
*/
static int json_sql_step(sqlite3_stmt *pStmt){
  int rc = sqlite3_step(pStmt);
  if( rc!=SQLITE_ROW && rc!=SQLITE_DONE ) json_db_fatal();
  return rc==SQLITE_ROW;
}

/*
** Finish with a statement from json_sql().
*/
static void json_sql_done(sqlite3_stmt *pStmt){
  sqlite3_reset(pStmt);
  sqlite3_clear_bindings(pStmt);
}

/*
** Append the first column of the current row to pOut.
*/
static void json_sql_append(Blob *pOut, sqlite3_stmt *pStmt){
  const char *z = (const char*)sqlite3_column_text(pStmt, 0);
  if( z==0 ) json_db_fatal();
  blob_append(pOut, z, sqlite3_column_bytes(pStmt, 0));
}

/*
** Return true if the text in p is valid JSON by RFC 8259.  SQLite can also
** read JSON5, which other programs cannot.
*/
static int json_is_valid(Blob *p){
  sqlite3_stmt *pStmt = json_sql(JSON_SQL_VALID, blob_str(p), blob_size(p));
  int rc = json_sql_step(pStmt) && sqlite3_column_int(pStmt, 0);
  json_sql_done(pStmt);
  return rc;
}

/*
** Return the number of bytes in the UTF-8 character at z, or 0 if what is
** there is not valid UTF-8.  Set *pbSurrogate if it is half of a surrogate
** pair, which old Windows programs write as if it were a character.
*/
static int json_utf8_size(const unsigned char *z, int n, int *pbSurrogate){
  int i, nChar;
  *pbSurrogate = 0;
  if( z[0]<0x80 ) return 1;
  if( z[0]<0xc2 || z[0]>0xf4 ) return 0;
  nChar = z[0]<0xe0 ? 2 : z[0]<0xf0 ? 3 : 4;
  if( nChar>n ) return 0;
  for(i=1; i<nChar; i++){
    if( (z[i]&0xc0)!=0x80 ) return 0;
  }
  if( z[0]==0xe0 && z[1]<0xa0 ) return 0;
  if( z[0]==0xf0 && z[1]<0x90 ) return 0;
  if( z[0]==0xf4 && z[1]>=0x90 ) return 0;
  if( z[0]==0xed && z[1]>=0xa0 ){
    *pbSurrogate = 1;
    return 0;
  }
  return nChar;
}

/*
** Make the text in p valid UTF-8.  Old repositories, and files, can hold
** text in other encodings.  Read each byte that is not part of a UTF-8
** character as ISO 8859-1, and replace half of a surrogate pair by U+FFFD.
**
** All of the syntax of JSON is ASCII, so this is safe for a whole document.
*/
static void json_repair_utf8(Blob *p){
  const unsigned char *z = (const unsigned char*)blob_buffer(p);
  int n = blob_size(p);
  int i = 0;                  /* Next byte to look at */
  int iStart = 0;             /* First byte not yet in fixed */
  int bChanged = 0;
  int bSurrogate;
  Blob fixed = BLOB_INITIALIZER;
  while( i<n ){
    int nChar = z[i]<0x80 ? 1 : json_utf8_size(z+i, n-i, &bSurrogate);
    if( nChar>0 ){
      i += nChar;
      continue;
    }
    bChanged = 1;
    blob_append(&fixed, (const char*)z+iStart, i-iStart);
    if( bSurrogate ){
      blob_append(&fixed, "\xef\xbf\xbd", 3);
      i += 3;
    }else{
      blob_append_char(&fixed, (char)(0xc0 | (z[i]>>6)));
      blob_append_char(&fixed, (char)(0x80 | (z[i]&0x3f)));
      i++;
    }
    iStart = i;
  }
  if( bChanged ){
    blob_append(&fixed, (const char*)z+iStart, n-iStart);
    blob_reset(p);
    *p = fixed;
  }
}

/*
** Start a new JSON document.
*/
void json_init(Json *p){
  memset(p, 0, sizeof(*p));
  blob_init(&p->out, 0, 0);
}

void json_init_lines(Json *p){
  json_init(p);
  p->bLines = 1;
}

/*
** Discard a JSON document, finished or not.
*/
void json_reset(Json *p){
  blob_reset(&p->out);
  json_init(p);
}

/*
** Return true if nothing has been written to p.
*/
int json_is_empty(Json *p){
  return blob_size(&p->out)==0;
}

/*
** Append the nText bytes at zText as a JSON string.
*/
static void json_append_quoted(Blob *pOut, const char *zText, int nText){
  sqlite3_stmt *pStmt = json_sql(JSON_SQL_QUOTE, zText, nText);
  json_sql_step(pStmt);
  json_sql_append(pOut, pStmt);
  json_sql_done(pStmt);
}

/*
** Append the nText bytes at zText as a JSON string in valid UTF-8, for code
** that writes JSON without using a Json. If bNoTag is true then "<" is
** written as an escape sequence, so that the string can go inside a <script>
** in HTML, even if it holds "</script>".
*/
void json_append_string(Blob *pOut, const char *zText, int nText, int bNoTag){
  Blob str = BLOB_INITIALIZER;
  json_append_quoted(&str, zText, nText);
  json_repair_utf8(&str);
  if( bNoTag && memchr(blob_buffer(&str), '<', blob_size(&str))!=0 ){
    const char *z = blob_buffer(&str);
    int n = blob_size(&str);
    int i, iStart;
    for(i=iStart=0; i<n; i++){
      if( z[i]!='<' ) continue;
      blob_append(pOut, z+iStart, i-iStart);
      blob_append(pOut, "\\u003c", 6);
      iStart = i+1;
    }
    blob_append(pOut, z+iStart, n-iStart);
  }else{
    blob_append(pOut, blob_buffer(&str), blob_size(&str));
  }
  blob_reset(&str);
}

/*
** Append what must precede a value: a comma, unless the value is the first
** in its object or array, and the key zKey, unless it is 0.
*/
static void json_start_value(Json *p, const char *zKey){
  int n = blob_size(&p->out);
  char c = n>0 ? blob_buffer(&p->out)[n-1] : 0;
  if( c!=0 && c!='{' && c!='[' ) blob_append_char(&p->out, ',');
  if( p->bLines
   && ((p->nDepth==1 && c!='{') || (p->nDepth==2 && p->aClose[1]==']'))
  ){
    blob_append_char(&p->out, '\n');
  }
  if( zKey ){
    json_append_quoted(&p->out, zKey, (int)strlen(zKey));
    blob_append_char(&p->out, ':');
  }
}

/*
** Open an object or an array.  What is added next goes in it, until the
** json_close() that closes it.
*/
static void json_open(Json *p, const char *zKey, char cOpen, char cClose){
  json_start_value(p, zKey);
  if( p->nDepth>=JSON_MX_DEPTH ) fossil_panic("JSON is nested too deeply");
  p->aClose[p->nDepth++] = cClose;
  blob_append_char(&p->out, cOpen);
}
void json_open_object(Json *p, const char *zKey){
  json_open(p, zKey, '{', '}');
}
void json_open_array(Json *p, const char *zKey){
  json_open(p, zKey, '[', ']');
}
void json_close(Json *p){
  assert( p->nDepth>0 );
  p->nDepth--;
  if( p->bLines && p->nDepth==1 && p->aClose[1]==']'
   && blob_buffer(&p->out)[blob_size(&p->out)-1]!='['
  ){
    blob_append_char(&p->out, '\n');
  }
  blob_append_char(&p->out, p->aClose[p->nDepth]);
}

/*
** Add null.
*/
void json_add_null(Json *p, const char *zKey){
  json_start_value(p, zKey);
  blob_append(&p->out, "null", 4);
}

/*
** Add the string zValue.  If zValue is 0, leave out the key as well.
*/
void json_add_str(Json *p, const char *zKey, const char *zValue){
  if( zValue==0 ) return;
  json_start_value(p, zKey);
  json_append_quoted(&p->out, zValue, (int)strlen(zValue));
}

/*
** Add the string zValue, or null if zValue is 0.
*/
void json_add_str_or_null(Json *p, const char *zKey, const char *zValue){
  if( zValue ){
    json_add_str(p, zKey, zValue);
  }else{
    json_add_null(p, zKey);
  }
}

/*
** Add a string that is formatted like printf().
*/
void json_add_strf(Json *p, const char *zKey, const char *zFormat, ...){
  va_list ap;
  char *z;
  va_start(ap, zFormat);
  z = vmprintf(zFormat, ap);
  va_end(ap);
  json_add_str(p, zKey, z);
  fossil_free(z);
}

/*
** Add true or false.
*/
void json_add_bool(Json *p, const char *zKey, int bValue){
  json_start_value(p, zKey);
  blob_append(&p->out, bValue ? "true" : "false", -1);
}

/*
** Add an integer.
*/
void json_add_int(Json *p, const char *zKey, sqlite3_int64 iValue){
  json_start_value(p, zKey);
  blob_appendf(&p->out, "%lld", iValue);
}

/*
** Add a number that can have a fraction.
*/
void json_add_double(Json *p, const char *zKey, double rValue){
  sqlite3_stmt *pStmt = json_sql(JSON_SQL_QUOTE, 0, 0);
  json_start_value(p, zKey);
  if( sqlite3_bind_double(pStmt, 1, rValue)!=SQLITE_OK ) json_db_fatal();
  json_sql_step(pStmt);
  json_sql_append(&p->out, pStmt);
  json_sql_done(pStmt);
}

/*
** Add a value that is already JSON, from another Json or from a JSON
** function in SQL.  Never pass text that this program did not make or
** check.
*/
void json_add_raw(Json *p, const char *zKey, const char *zJson){
  json_start_value(p, zKey);
  blob_append(&p->out, zJson, -1);
}

/*
** Add everything in pValue, which must be complete.  This leaves pValue
** empty.  If it was empty already, leave out the key as well.
*/
void json_add_json(Json *p, const char *zKey, Json *pValue){
  if( json_is_empty(pValue) ) return;
  assert( pValue->nDepth==0 );
  json_start_value(p, zKey);
  blob_append(&p->out, blob_buffer(&pValue->out), blob_size(&pValue->out));
  json_reset(pValue);
}

/*
** Add column iCol of the current row of a query, with the type that it has
** in the database.  A BLOB becomes a string.
*/
void json_add_column(
  Json *p,
  const char *zKey,
  sqlite3_stmt *pStmt,
  int iCol
){
  switch( sqlite3_column_type(pStmt, iCol) ){
    case SQLITE_NULL: {
      json_add_null(p, zKey);
      break;
    }
    case SQLITE_INTEGER: {
      json_add_int(p, zKey, sqlite3_column_int64(pStmt, iCol));
      break;
    }
    case SQLITE_FLOAT: {
      json_add_double(p, zKey, sqlite3_column_double(pStmt, iCol));
      break;
    }
    default: {
      const char *z = (const char*)sqlite3_column_text(pStmt, iCol);
      json_add_str(p, zKey, z ? z : "");
      break;
    }
  }
}

/*
** Add an array with the names of the columns of pStmt.
*/
void json_add_column_names(Json *p, const char *zKey, Stmt *pStmt){
  int i;
  json_open_array(p, zKey);
  for(i=0; i<db_column_count(pStmt); i++){
    json_add_str(p, 0, db_column_name(pStmt, i));
  }
  json_close(p);
}

/*
** Add an object for the current row of pStmt.  Its keys are the names of the
** columns.  If several columns have the same name, then only the value of the
** last of them is there.
*/
void json_add_row(Json *p, const char *zKey, Stmt *pStmt){
  int n = db_column_count(pStmt);
  int i, j;
  json_open_object(p, zKey);
  for(i=0; i<n; i++){
    const char *zName = db_column_name(pStmt, i);
    int iValue = i;
    for(j=0; j<n; j++){
      if( j!=i && fossil_strcmp(db_column_name(pStmt, j), zName)==0 ){
        if( j<i ) break;
        iValue = j;
      }
    }
    if( j==n ) json_add_column(p, zName, pStmt->pStmt, iValue);
  }
  json_close(p);
}

/*
** Run zFormat on the repository database.  The first column of the first
** row must be a JSON value.  Add that value to p under zKey.  Repair UTF-8
** the same way json_finish() does for a whole document.
**
** Return 1 if a non-NULL value was added.  Return 0 if the query returned
** no row or NULL, and leave p unchanged.
*/
int json_add_sql(Json *p, const char *zKey, const char *zFormat, ...){
  va_list ap;
  Stmt q = empty_Stmt;
  Blob text = BLOB_INITIALIZER;
  char *zSql;
  int bAdded = 0;

  va_start(ap, zFormat);
  zSql = vmprintf(zFormat, ap);
  va_end(ap);
  db_prepare(&q, "%s", zSql /*safe-for-%s*/);
  fossil_free(zSql);
  if( db_step(&q)==SQLITE_ROW && db_column_text(&q, 0)!=0 ){
    blob_append(&text, db_column_text(&q, 0), db_column_bytes(&q, 0));
    json_repair_utf8(&text);
    json_add_raw(p, zKey, blob_str(&text));
    blob_reset(&text);
    bAdded = 1;
  }
  db_finalize(&q);
  return bAdded;
}

/*
** Create the TEMP VIEW of check-in facts that /json and --json project
** into their own keys.  Tags and parents are JSON arrays.  An empty tags
** or parents array is NULL so /json can omit the key.
*/
void json_ensure_checkin_fact_view(void){
  db_multi_exec(
    "CREATE TEMP VIEW IF NOT EXISTS json_checkin_fact AS SELECT"
    "  blob.rid AS rid,"
    "  blob.uuid AS uuid,"
    "  event.type AS type,"
    "  strftime('%%Y-%%m-%%dT%%H:%%M:%%SZ', event.mtime) AS date,"
    "  CAST(strftime('%%s', event.mtime) AS INT) AS timestamp,"
    "  CAST(strftime('%%s', event.omtime) AS INT) AS originTime,"
    "  event.user AS user,"
    "  event.comment AS comment,"
    "  (SELECT value FROM tagxref WHERE tagid=%d AND rid=blob.rid) AS euser,"
    "  (SELECT value FROM tagxref WHERE tagid=%d AND rid=blob.rid) AS ecomment,"
    "  CAST(coalesce("
    "    (SELECT value FROM tagxref WHERE tagid=%d AND rid=blob.rid),"
    "    event.user) AS TEXT) AS displayUser,"
    "  CAST(coalesce("
    "    (SELECT value FROM tagxref WHERE tagid=%d AND rid=blob.rid),"
    "    event.comment) AS TEXT) AS displayComment,"
    "  (SELECT CAST(value AS TEXT) FROM tagxref"
    "    WHERE tagid=%d AND rid=blob.rid AND tagtype>0) AS branch,"
    "  (SELECT uuid FROM plink, blob AS B"
    "    WHERE cid=blob.rid AND isprim AND B.rid=pid) AS parent,"
    "  (SELECT json_group_array(uuid ORDER BY mtime)"
    "     FROM plink, blob AS B"
    "    WHERE cid=blob.rid AND NOT isprim AND B.rid=pid) AS mergedFromJson,"
    "  (SELECT CASE WHEN count(*)=0 THEN NULL ELSE json_group_array(uuid) END"
    "     FROM (SELECT B.uuid AS uuid FROM plink, blob AS B"
    "            WHERE plink.cid=blob.rid AND B.rid=plink.pid"
    "            ORDER BY plink.isprim DESC)) AS parentsJson,"
    "  (SELECT CASE WHEN count(*)=0 THEN NULL"
    "          ELSE json_group_array(substr(tagname,5)) END"
    "     FROM tagxref, tag"
    "    WHERE tagxref.rid=blob.rid AND tagxref.tagtype>0"
    "      AND tag.tagid=tagxref.tagid"
    "      AND tag.tagname GLOB 'sym-*') AS tagsJson,"
    "  (SELECT json_group_array(uuid ORDER BY mtime)"
    "     FROM plink, blob AS B"
    "    WHERE pid=blob.rid AND isprim AND B.rid=cid) AS childrenJson,"
    "  (SELECT json_group_array(uuid ORDER BY mtime)"
    "     FROM plink, blob AS B"
    "    WHERE pid=blob.rid AND NOT isprim AND B.rid=cid) AS mergedIntoJson,"
    "  blob.rid IN leaf AS leaf,"
    "  EXISTS(SELECT 1 FROM tagxref WHERE tagid=%d AND rid=blob.rid"
    "          AND tagtype>0) AS closed,"
    "  blob.rid IN private AS private"
    " FROM blob LEFT JOIN event ON event.objid=blob.rid",
    TAG_USER, TAG_COMMENT, TAG_USER, TAG_COMMENT, TAG_BRANCH, TAG_CLOSED
  );
}

/*
** Add the remaining rows of pStmt under zKey.  If bObject is true, each
** row is an object whose keys are the column names; if two columns share
** a name, the last one counts.  A BLOB becomes a string.  nLimit>0 stops
** after that many rows.  Return the number of rows added.
**
** An empty result is an empty array, or JSON null if bNullIfEmpty is true.
** The conversion SELECT uses only bound values and JSON functions, so it
** can run while a ticket-report authorizer is in force.
*/
int json_add_stmt_rows(
  Json *p,
  const char *zKey,
  Stmt *pStmt,
  int bObject,
  int nLimit,
  int bNullIfEmpty
){
  int nCol = db_column_count(pStmt);
  int n = 0;
  int nOut = 0;
  int i;
  int bOpen = 0;
  Blob sql = empty_blob;
  Blob text = empty_blob;
  Stmt qj = empty_Stmt;

  if( bObject ){
    /* json_object() keeps a NULL value.  json_patch() would drop that key.
    ** If two columns share a name, only the last one is bound. */
    blob_append(&sql, "SELECT json_object(", -1);
    for(i=0; i<nCol; i++){
      const char *zName = db_column_name(pStmt, i);
      int j, iValue = i;
      for(j=0; j<i; j++){
        if( fossil_strcmp(db_column_name(pStmt, j), zName)==0 ){
          iValue = -1;
          break;
        }
      }
      if( iValue<0 ) continue;
      for(j=i+1; j<nCol; j++){
        if( fossil_strcmp(db_column_name(pStmt, j), zName)==0 ) iValue = j;
      }
      blob_append_sql(&sql, "%s:k%d,:v%d", nOut++ ? "," : "", i, iValue);
    }
    blob_append(&sql, ")", -1);
  }else{
    blob_append(&sql, "SELECT json_array(", -1);
    for(i=0; i<nCol; i++){
      blob_append_sql(&sql, "%s:v%d", i ? "," : "", i);
    }
    blob_append(&sql, ")", -1);
  }
  db_prepare(&qj, "%s", blob_sql_text(&sql));
  blob_reset(&sql);

  while( (nLimit<=0 || n<nLimit) && db_step(pStmt)==SQLITE_ROW ){
    n++;
    for(i=0; i<nCol; i++){
      char *zKeyParam = mprintf(":k%d", i);
      char *zValParam;
      int iValue = i;
      if( bObject ){
        const char *zName = db_column_name(pStmt, i);
        int j;
        for(j=0; j<i; j++){
          if( fossil_strcmp(db_column_name(pStmt, j), zName)==0 ){
            iValue = -1;
            break;
          }
        }
        if( iValue<0 ){
          fossil_free(zKeyParam);
          continue;
        }
        for(j=i+1; j<nCol; j++){
          if( fossil_strcmp(db_column_name(pStmt, j), zName)==0 ) iValue = j;
        }
        db_bind_text(&qj, zKeyParam, zName);
      }
      zValParam = mprintf(":v%d", iValue);
      switch( db_column_type(pStmt, iValue) ){
        case SQLITE_NULL:
          db_bind_null(&qj, zValParam);
          break;
        case SQLITE_INTEGER:
          db_bind_int64(&qj, zValParam, db_column_int64(pStmt, iValue));
          break;
        case SQLITE_FLOAT:
          db_bind_double(&qj, zValParam, db_column_double(pStmt, iValue));
          break;
        default: {
          const char *z = db_column_text(pStmt, iValue);
          db_bind_text(&qj, zValParam, z ? z : "");
          break;
        }
      }
      fossil_free(zKeyParam);
      fossil_free(zValParam);
    }
    if( db_step(&qj)==SQLITE_ROW && db_column_text(&qj, 0)!=0 ){
      if( !bOpen ){
        json_open_array(p, zKey);
        bOpen = 1;
      }
      blob_append(&text, db_column_text(&qj, 0), db_column_bytes(&qj, 0));
      json_repair_utf8(&text);
      json_add_raw(p, 0, blob_str(&text));
      blob_reset(&text);
    }
    db_reset(&qj);
  }
  db_finalize(&qj);
  if( bOpen ){
    json_close(p);
  }else if( bNullIfEmpty ){
    json_add_null(p, zKey);
  }else{
    json_open_array(p, zKey);
    json_close(p);
  }
  return n;
}

/*
** Finish the document p, and set pOut to its text.  zIndent is the text by
** which to indent each level, or 0 to have the document on one line.
**
** The text is always valid JSON in valid UTF-8.  If p is not valid, which is
** a bug in the caller, pOut is an object with an error message in the format
** of the JSON API, and the result is 0.  Otherwise the result is 1.
*/
int json_finish(Json *p, const char *zIndent, Blob *pOut){
  int bValid;
  json_repair_utf8(&p->out);
  bValid = p->nDepth==0 && json_is_valid(&p->out);
  if( !bValid ){
    json_reset(p);
    json_open_object(p, 0);
    json_add_str(p, "fossil", MANIFEST_UUID);
    json_add_int(p, "timestamp", (sqlite3_int64)time(0));
    json_add_str(p, "resultCode", "FOSSIL-1103");
    json_add_str(p, "resultText",
                 "Internal error: the reply is not valid JSON");
    json_close(p);
    g.iResultCode = 1;
  }
  blob_init(pOut, 0, 0);
  if( zIndent ){
    sqlite3_stmt *pStmt;
    pStmt = json_sql(JSON_SQL_PRETTY, blob_str(&p->out), blob_size(&p->out));
    sqlite3_bind_text(pStmt, 2, zIndent, -1, SQLITE_STATIC);
    json_sql_step(pStmt);
    json_sql_append(pOut, pStmt);
    json_sql_done(pStmt);
    blob_reset(&p->out);
  }else{
    *pOut = p->out;
  }
  json_init(p);
  return bValid;
}

/*
** Finish the document p, and print it as the output of a command.
*/
void json_print(Json *p, const char *zIndent){
  Blob out;
  json_finish(p, zIndent, &out);
  fossil_print("%b\n", &out);
  blob_reset(&out);
}

/*
** Reading JSON.
**
** Check text from outside with json_parse_error() before any other use.
*/

/*
** Return 0 if the text in p is valid JSON by RFC 8259.  Otherwise return a
** message from fossil_malloc() that says where it is not.
*/
char *json_parse_error(Blob *p){
  sqlite3_stmt *pStmt;
  const char *z;
  int iPos, i;
  int nLine = 1, nCol = 1;

  if( strlen(blob_str(p))==blob_size(p) && json_is_valid(p) ) return 0;
  pStmt = json_sql(JSON_SQL_ERRPOS, blob_str(p), blob_size(p));
  iPos = json_sql_step(pStmt) ? sqlite3_column_int(pStmt, 0) : 0;
  json_sql_done(pStmt);
  if( iPos<=0 ){
    /* SQLite can read it, but only as JSON5 */
    return mprintf("JSON parse error: this is not standard JSON");
  }
  z = blob_str(p);
  for(i=0; z[i] && iPos>1; i++){
    if( (z[i+1]&0xc0)==0x80 ) continue;     /* Inside a character */
    iPos--;
    if( z[i]=='\n' ){
      nLine++;
      nCol = 1;
    }else{
      nCol++;
    }
  }
  return mprintf("JSON parse error at line %d, column %d, byte offset %d",
                 nLine, nCol, i);
}

/*
** Return the JSON_TYPE for the name that SQLite has for it.
*/
static int json_type_code(const char *zType){
  static const struct {
    const char *zType;
    int eType;
  } aType[] = {
    { "null",    JSON_TYPE_NULL    },
    { "true",    JSON_TYPE_TRUE    },
    { "false",   JSON_TYPE_FALSE   },
    { "integer", JSON_TYPE_INTEGER },
    { "real",    JSON_TYPE_REAL    },
    { "text",    JSON_TYPE_STRING  },
    { "array",   JSON_TYPE_ARRAY   },
    { "object",  JSON_TYPE_OBJECT  },
  };
  int i;
  for(i=0; i<count(aType); i++){
    if( fossil_strcmp(zType, aType[i].zType)==0 ) return aType[i].eType;
  }
  return JSON_TYPE_NONE;
}

/*
** Return the type of the JSON document zJson.
*/
int json_type(const char *zJson){
  sqlite3_stmt *pStmt = json_sql(JSON_SQL_TYPE, zJson, -1);
  int eType = JSON_TYPE_NONE;
  if( json_sql_step(pStmt) ){
    eType = json_type_code((const char*)sqlite3_column_text(pStmt, 0));
  }
  json_sql_done(pStmt);
  return eType;
}

/*
** Return column iCol of the current row as valid UTF-8, in memory from
** fossil_malloc().
*/
static char *json_sql_text(sqlite3_stmt *pStmt, int iCol){
  const char *z = (const char*)sqlite3_column_text(pStmt, iCol);
  Blob text;
  char *zResult;
  blob_init(&text, z ? z : "", -1);
  json_repair_utf8(&text);
  zResult = fossil_strdup(blob_str(&text));
  blob_reset(&text);
  return zResult;
}

/*
** Return a list of the members of the JSON object zJson, in their order
** there.  json_free_members() frees it.
**
** In JsonMember.zValue, a string is without its quotes and escapes.  True is
** "1", and false is "0".  Null is a null pointer.  Any other value is JSON.
*/
JsonMember *json_members(const char *zJson){
  JsonMember *pFirst = 0;
  JsonMember **ppNext = &pFirst;
  sqlite3_stmt *pStmt = json_sql(JSON_SQL_MEMBERS, zJson, -1);
  while( json_sql_step(pStmt) ){
    JsonMember *p = fossil_malloc_zero(sizeof(*p));
    p->eType = json_type_code((const char*)sqlite3_column_text(pStmt, 0));
    p->zKey = json_sql_text(pStmt, 1);
    if( p->eType!=JSON_TYPE_NULL ) p->zValue = json_sql_text(pStmt, 2);
    *ppNext = p;
    ppNext = &p->pNext;
  }
  json_sql_done(pStmt);
  return pFirst;
}

/*
** Free a list of members.
*/
void json_free_members(JsonMember *p){
  while( p ){
    JsonMember *pNext = p->pNext;
    fossil_free(p->zKey);
    fossil_free(p->zValue);
    fossil_free(p);
    p = pNext;
  }
}

/*
** Return the first member in the list p with the key zKey, or 0 if there is
** none.
*/
JsonMember *json_find_member(JsonMember *p, const char *zKey){
  while( p && fossil_strcmp(p->zKey, zKey)!=0 ) p = p->pNext;
  return p;
}

/*
** Set the member zKey in the list *pp.  This replaces its value, or else adds
** it at the end.  zValue is copied.
*/
void json_set_member(
  JsonMember **pp,
  const char *zKey,
  int eType,
  const char *zValue
){
  JsonMember *p;
  while( (p = *pp)!=0 && fossil_strcmp(p->zKey, zKey)!=0 ) pp = &p->pNext;
  if( p==0 ){
    p = *pp = fossil_malloc_zero(sizeof(*p));
    p->zKey = fossil_strdup(zKey);
  }
  fossil_free(p->zValue);
  p->eType = eType;
  p->zValue = zValue ? fossil_strdup(zValue) : 0;
}

/*
** Remove the member zKey, if there is one, from the list *pp.
*/
void json_unset_member(JsonMember **pp, const char *zKey){
  JsonMember *p;
  while( (p = *pp)!=0 && fossil_strcmp(p->zKey, zKey)!=0 ) pp = &p->pNext;
  if( p ){
    *pp = p->pNext;
    p->pNext = 0;
    json_free_members(p);
  }
}

/*
** Return the value of p if p is a string, or else 0.  p can be 0.
*/
const char *json_member_str(const JsonMember *p){
  return p && p->eType==JSON_TYPE_STRING ? p->zValue : 0;
}

/*
** Return the value of p as an integer if p is a number, without its fraction,
** or a Boolean, or else 0.  p can be 0.
*/
sqlite3_int64 json_member_int64(const JsonMember *p){
  if( p==0 ) return 0;
  if( p->eType==JSON_TYPE_TRUE ) return 1;
  if( p->eType==JSON_TYPE_INTEGER && strpbrk(p->zValue, ".eE")==0 ){
    return strtoll(p->zValue, 0, 10);
  }
  if( p->eType==JSON_TYPE_INTEGER || p->eType==JSON_TYPE_REAL ){
    double r = atof(p->zValue);
    if( r>=9.2e18 ) return 0x7fffffffffffffffLL;
    if( r<=-9.2e18 ) return -0x7fffffffffffffffLL - 1;
    return (sqlite3_int64)r;
  }
  return 0;
}

/*
** Return true if p is true, a number that is not zero, a string that is not
** empty, an array or an object.  p can be 0.
*/
int json_member_bool(const JsonMember *p){
  if( p==0 ) return 0;
  switch( p->eType ){
    case JSON_TYPE_TRUE:
    case JSON_TYPE_ARRAY:
    case JSON_TYPE_OBJECT:   return 1;
    case JSON_TYPE_INTEGER:
    case JSON_TYPE_REAL:     return atof(p->zValue)!=0.0;
    case JSON_TYPE_STRING:   return p->zValue[0]!=0;
    default:                 return 0;
  }
}

/*
** Add the member p to a document that is being written.
*/
void json_add_member(Json *pJson, const char *zKey, const JsonMember *p){
  switch( p->eType ){
    case JSON_TYPE_NULL:    json_add_null(pJson, zKey);                break;
    case JSON_TYPE_TRUE:    json_add_bool(pJson, zKey, 1);             break;
    case JSON_TYPE_FALSE:   json_add_bool(pJson, zKey, 0);             break;
    case JSON_TYPE_STRING:  json_add_str(pJson, zKey, p->zValue);      break;
    default:                json_add_raw(pJson, zKey, p->zValue);      break;
  }
}

/*
** Return the member zKey of the JSON object zJson as JSON, just as it is
** written there, in memory from fossil_malloc().  Return 0 if there is none.
** json_add_raw() can add the result to another document.
*/
char *json_member_raw(const char *zJson, const char *zKey){
  char *zResult = 0;
  sqlite3_stmt *pStmt = json_sql(JSON_SQL_RAW, zJson, -1);
  sqlite3_bind_text(pStmt, 2, zKey, -1, SQLITE_STATIC);
  if( json_sql_step(pStmt) ){
    zResult = fossil_strdup((const char*)sqlite3_column_text(pStmt, 0));
  }
  json_sql_done(pStmt);
  return zResult;
}

/*
** COMMAND: test-json
**
** Usage: %fossil test-json write|raw FILE ?OPTIONS?
**    or: %fossil test-json read FILE KEY
**    or: %fossil test-json row FILE
**
** Test the functions that write and read JSON.  FILE can be "-" for standard
** input.
**
**    write     Write a document with a value of each type, in which each
**              string and one key is the content of FILE.
**
**    raw       Write the content of FILE as if it were JSON, to test what
**              happens when a document is not valid.
**
**    read      Check that FILE is valid JSON, and write the type and the
**              value of its member KEY, also as JSON.  Also write the
**              members after changes to "remove", "replace" and "added".
**
**    row       Run the SQL in FILE on the repository and write the first
**              row as a JSON object, the way json_add_row() does.
**
** Options:
**    --indent TEXT        Indent each level of the output by TEXT
**    --lines              Use a line for each member
**    --shutdown           Close the database connection for JSON between
**                         the values
*/
void test_json_cmd(void){
  const char *zIndent = find_option("indent", 0, 1);
  int bShutdown = find_option("shutdown", 0, 0)!=0;
  int bLines = find_option("lines", 0, 0)!=0;
  const char *zOp;
  Blob in;
  Json j;
  verify_all_options();
  if( g.argc<4 ) usage("write|raw|read|row FILE ...");
  zOp = g.argv[2];
  blob_read_from_file(&in, g.argv[3], ExtFILE);
  if( bLines ) json_init_lines(&j); else json_init(&j);
  if( fossil_strcmp(zOp, "write")==0 ){
    Json inner;
    json_open_object(&j, 0);
    json_add_str(&j, blob_str(&in), "key");
    json_add_str(&j, "string", blob_str(&in));
    json_add_str(&j, "omitted", 0);
    json_add_str_or_null(&j, "missing", 0);
    json_add_strf(&j, "format", "<%s>", blob_str(&in));
    if( bShutdown ) json_shutdown();
    json_add_bool(&j, "true", 2);
    json_add_bool(&j, "false", 0);
    json_add_null(&j, "null");
    json_open_array(&j, "integers");
    json_add_int(&j, 0, 0);
    json_add_int(&j, 0, -1);
    json_add_int(&j, 0, (((sqlite3_int64)0x7fffffff)<<32)|0xffffffff);
    json_close(&j);
    json_open_array(&j, "reals");
    json_add_double(&j, 0, 0.0);
    json_add_double(&j, 0, 0.1);
    json_add_double(&j, 0, -1.5e300);
    json_close(&j);
    json_open_object(&j, "empty");
    json_open_array(&j, "array");
    json_close(&j);
    json_open_object(&j, "object");
    json_close(&j);
    json_close(&j);
    json_init(&inner);
    json_add_json(&j, "omitted", &inner);
    json_open_array(&inner, 0);
    json_add_str(&inner, 0, blob_str(&in));
    json_close(&inner);
    json_add_json(&j, "json", &inner);
    json_close(&j);
  }else if( fossil_strcmp(zOp, "raw")==0 ){
    json_add_raw(&j, 0, blob_str(&in));
  }else if( fossil_strcmp(zOp, "read")==0 && g.argc>=5 ){
    char *zErr = json_parse_error(&in);
    char *zRaw;
    JsonMember *pList;
    JsonMember *p;
    if( zErr ) fossil_fatal("%s", zErr);
    json_open_object(&j, 0);
    json_add_int(&j, "document", json_type(blob_str(&in)));
    pList = json_members(blob_str(&in));
    p = json_find_member(pList, g.argv[4]);
    json_add_int(&j, "type", p ? p->eType : JSON_TYPE_NONE);
    if( p ){
      json_add_str(&j, "value", p->zValue);
      json_add_int(&j, "integer", json_member_int64(p));
      json_add_member(&j, "member", p);
    }
    zRaw = json_member_raw(blob_str(&in), g.argv[4]);
    if( zRaw ) json_add_raw(&j, "raw", zRaw);
    /* Change the list, and then show all of it */
    json_unset_member(&pList, "remove");
    json_set_member(&pList, "replace", JSON_TYPE_STRING, "replaced");
    json_set_member(&pList, "added", JSON_TYPE_TRUE, "1");
    json_open_object(&j, "changed");
    for(p=pList; p; p=p->pNext) json_add_member(&j, p->zKey, p);
    json_close(&j);
    json_close(&j);
    json_free_members(pList);
    fossil_free(zRaw);
  }else if( fossil_strcmp(zOp, "row")==0 ){
    Stmt q = empty_Stmt;
    db_find_and_open_repository(0, 0);
    db_prepare(&q, "%s", blob_str(&in) /*safe-for-%s*/);
    if( db_step(&q)==SQLITE_ROW ){
      json_add_row(&j, 0, &q);
    }else{
      json_open_object(&j, 0);
      json_close(&j);
    }
    db_finalize(&q);
  }else{
    usage("write|raw|read|row FILE ...");
  }
  json_print(&j, zIndent);
  blob_reset(&in);
}

/*
** The JSON API.
*/
#if INTERFACE
#include "json_detail.h" /* workaround for apparent enum limitation
                            in makeheaders */
#endif

const FossilJsonKeys_ FossilJsonKeys = {
  "anonymousSeed" /*anonymousSeed*/,
  "authToken"  /*authToken*/,
  "COMMAND_PATH" /*commandPath*/,
  "mtime" /*mtime*/,
  "payload" /* payload */,
  "requestId" /*requestId*/,
  "resultCode" /*resultCode*/,
  "resultText" /*resultText*/,
  "timestamp" /*timestamp*/
};

/*
** Given the current request path string, this function returns true
** if it refers to a JSON API path. i.e. if (1) it starts with /json
** or (2) g.zCmdName is "server" or "cgi" and the path starts with
** /somereponame/json. Specifically, it returns 1 in the former case
** and 2 for the latter.
*/
int json_request_is_json_api(const char * zPathInfo){
  int rc = 0;
  if(zPathInfo==0){
    rc = 0;
  }else if(0==strncmp("/json",zPathInfo,5)
           && (zPathInfo[5]==0 || zPathInfo[5]=='/')){
    rc = 1;
  }else if(g.zCmdName!=0 && (0==strcmp("server",g.zCmdName)
                             || 0==strcmp("ui",g.zCmdName)
                             || 0==strcmp("cgi",g.zCmdName)
                             || 0==strcmp("http",g.zCmdName)) ){
    /* When running in server/cgi "directory" mode, zPathInfo is
    ** prefixed with the repository's name, so in order to determine
    ** whether or not we're really running in json mode we have to try
    ** a bit harder. Problem reported here:
    ** https://fossil-scm.org/forum/forumpost/e4953666d6
    */
    ReCompiled * pReg = 0;
    const char * zErr = fossil_re_compile(&pReg, "^/[^/]+/json(/.*)?", 0);
    assert(zErr==0 && "Regex compilation failed?");
    if(zErr==0 &&
         re_match(pReg, (const unsigned char *)zPathInfo, -1)){
      rc = 2;
    }
    re_free(pReg);
  }
  return rc;
}

/*
** Returns true (non-0) if fossil appears to be running in JSON mode.
** and either has JSON POSTed input awaiting consumption or fossil is
** running in HTTP mode (in which case certain JSON data *might* be
** available via GET parameters).
*/
int fossil_has_json(){
  return g.json.isJsonMode && (g.isHTTP || g.json.zPost);
}

/*
** Placeholder /json/XXX page impl for NYI (Not Yet Implemented)
** (but planned) pages/commands.
*/
void json_page_nyi(Json *pPay){
  g.json.resultCode = FSL_JSON_E_NYI;
}

/*
** Given a FossilJsonCodes value, it returns a string suitable for use
** as a resultCode string. Returns some unspecified non-empty string
** if errCode is not one of the FossilJsonCodes values.
*/
static char const * json_err_cstr( int errCode ){
  switch( errCode ){
    case 0: return "Success";
#define C(X,V) case FSL_JSON_E_ ## X: return V

    C(GENERIC,"Generic error");
    C(INVALID_REQUEST,"Invalid request");
    C(UNKNOWN_COMMAND,"Unknown command or subcommand");
    C(UNKNOWN,"Unknown error");
    C(TIMEOUT,"Timeout reached");
    C(ASSERT,"Assertion failed");
    C(ALLOC,"Resource allocation failed");
    C(NYI,"Not yet implemented");
    C(PANIC,"x");
    C(MANIFEST_READ_FAILED,"Reading artifact manifest failed");
    C(FILE_OPEN_FAILED,"Opening file failed");

    C(AUTH,"Authentication error");
    C(MISSING_AUTH,"Authentication info missing from request");
    C(DENIED,"Access denied");
    C(WRONG_MODE,"Request not allowed (wrong operation mode)");
    C(LOGIN_FAILED,"Login failed");
    C(LOGIN_FAILED_NOSEED,"Anonymous login attempt was missing password seed");
    C(LOGIN_FAILED_NONAME,"Login failed - name not supplied");
    C(LOGIN_FAILED_NOPW,"Login failed - password not supplied");
    C(LOGIN_FAILED_NOTFOUND,"Login failed - no match found");

    C(USAGE,"Usage error");
    C(INVALID_ARGS,"Invalid argument(s)");
    C(MISSING_ARGS,"Missing argument(s)");
    C(AMBIGUOUS_UUID,"Resource identifier is ambiguous");
    C(UNRESOLVED_UUID,"Provided uuid/tag/branch could not be resolved");
    C(RESOURCE_ALREADY_EXISTS,"Resource already exists");
    C(RESOURCE_NOT_FOUND,"Resource not found");

    C(DB,"Database error");
    C(STMT_PREP,"Statement preparation failed");
    C(STMT_BIND,"Statement parameter binding failed");
    C(STMT_EXEC,"Statement execution/stepping failed");
    C(DB_LOCKED,"Database is locked");
    C(DB_NEEDS_REBUILD,"Fossil repository needs to be rebuilt");
    C(DB_NOT_FOUND,"Fossil repository db file could not be found.");
    C(DB_NOT_VALID, "Fossil repository db file is not valid.");
    C(DB_NEEDS_CHECKOUT, "Command requires a local check-out.");
#undef C
    default:
      return "Unknown Error";
  }
}

/*
** Returns a string in the form FOSSIL-XXXX, where XXXX is a
** left-zero-padded value of code. The returned buffer is static, and
** must be copied if needed for later.  The returned value will always
** be 11 bytes long (not including the trailing NUL byte).
**
** In practice we will only ever call this one time per app execution
** when constructing the JSON response envelope, so the static buffer
** "shouldn't" be a problem.
**
*/
char const * json_rc_cstr( int code ){
  enum { BufSize = 13 };
  static char buf[BufSize] = {'F','O','S','S','I','L','-',0};
  assert((code >= 1000) && (code <= 9999) && "Invalid Fossil/JSON code.");
  sqlite3_snprintf((int)BufSize, buf+7,"%04d", code);
  return buf;
}

/*
** Returns the member zKey of the request's payload, or NULL if the
** payload is not an object or has no such member.
*/
JsonMember *json_req_payload_get(const char *zKey){
  return json_find_member(g.json.pPayload, zKey);
}

/*
** Returns the request's payload if it is a string, else NULL.
*/
const char *json_req_payload_str(void){
  return g.json.ePayload==JSON_TYPE_STRING ? g.json.zPayload : 0;
}

/*
** Gets a POST/POST.payload/GET/COOKIE/ENV value. The returned memory
** is owned by the g.json object. Returns NULL if no match is found.
**
** ENV means the system environment (getenv()).
**
** Precedence: POST.payload, GET/COOKIE/non-JSON POST, JSON POST, ENV.
**
** FIXME: the precedence SHOULD be: GET, POST.payload, POST, COOKIE,
** ENV, but the amalgamation of the GET/POST vars makes it effectively
** impossible to do that. Since fossil only uses one cookie, cookie
** precedence isn't a real/high-priority problem.
*/
JsonMember *json_getenv(const char *zKey){
  JsonMember *p;
  const char *zVal;
  p = json_req_payload_get(zKey);
  if( p==0 ) p = json_find_member(g.json.pParam, zKey);
  if( p==0 ) p = json_find_member(g.json.pPost, zKey);
  if( p ) return p;
  zVal = PD(zKey,NULL);
  if( zVal==0 && !g.isHTTP ){
    /* reminder to self: in CLI mode i'd like to try
       find_option(zKey,NULL,XYZ) here, but we don't have a sane
       default for the XYZ param here.
    */
    zVal = fossil_getenv(zKey);
  }
  /* Keep it for later use. It is a string even if it looks like a number,
  ** just as parameters in a query string are. */
  if( zVal ) return json_setenv(zKey, JSON_TYPE_STRING, zVal);
  return 0;
}

/*
** Wrapper around json_getenv() which...
**
** If it finds a value and that value is-a JSON number or is a string
** which looks like an integer or is-a JSON bool/null then it is
** converted to an int. If none of those apply then dflt is returned.
*/
int json_getenv_int(const char *zKey, int dflt){
  const JsonMember *p = json_getenv(zKey);
  switch( p ? p->eType : JSON_TYPE_NONE ){
    case JSON_TYPE_NULL:
    case JSON_TYPE_TRUE:
    case JSON_TYPE_FALSE:
    case JSON_TYPE_INTEGER:
    case JSON_TYPE_REAL:
      return (int)json_member_int64(p);
    case JSON_TYPE_STRING:
      return atoi(p->zValue);
    default:
      return dflt;
  }
}


/*
** Wrapper around json_getenv() which tries to evaluate a payload/env
** value as a boolean. Uses mostly the same logic as
** json_getenv_int(), with the addition that string values which
** either start with a digit 1..9 or the letters [tTyY], or are "on",
** are considered to be true. If this function cannot find a matching
** key/value then dflt is returned. e.g. if it finds the key but the
** value is-a Object then dftl is returned.
**
** If an entry is found, this function guarantees that it will return
** either 0 or 1, as opposed to "0 or non-zero", so that clients can
** pass a different value as dflt. Thus they can use, e.g. -1 to know
** whether or not this function found a match (it will return -1 in
** that case).
*/
int json_getenv_bool(const char *zKey, int dflt){
  const JsonMember *p = json_getenv(zKey);
  switch( p ? p->eType : JSON_TYPE_NONE ){
    case JSON_TYPE_NULL:
    case JSON_TYPE_TRUE:
    case JSON_TYPE_FALSE:
    case JSON_TYPE_INTEGER:
    case JSON_TYPE_REAL:
      return json_member_int64(p)!=0;
    case JSON_TYPE_STRING: {
      char c = p->zValue[0];
      return (c>='1' && c<='9') || c=='t' || c=='T' || c=='y' || c=='Y'
          || fossil_stricmp(p->zValue, "on")==0;
    }
    default:
      return dflt;
  }
}

/*
** Returns the string form of a json_getenv() value, but ONLY If that
** value is-a String. Non-strings are not converted to strings for
** this purpose. Returned memory is owned by g.json or fossil and is
** valid until end-of-app or the given key is replaced in fossil's
** internals via cgi_replace_parameter() and friends or json_setenv().
*/
char const * json_getenv_cstr( char const * zKey ){
  return json_member_str(json_getenv(zKey));
}

/*
** An extended form of find_option() which tries to look up a combo
** GET/POST/CLI argument.
**
** zKey must be the GET/POST parameter key. zCLILong must be the "long
** form" CLI flag (NULL means to use zKey). zCLIShort may be NULL or
** the "short form" CLI flag (if NULL, no short form is used).
**
** If argPos is >=0 and no other match is found,
** json_command_arg(argPos) is also checked.
**
** On error (no match found) NULL is returned.
**
** This ONLY works for String JSON/GET/CLI values, not JSON
** booleans and whatnot.
*/
char const * json_find_option_cstr2(char const * zKey,
                                    char const * zCLILong,
                                    char const * zCLIShort,
                                    int argPos){
  char const * rc = NULL;
  assert(NULL != zKey);
  if(!g.isHTTP){
    rc = find_option(zCLILong ? zCLILong : zKey,
                     zCLIShort, 1);
  }
  if(!rc && fossil_has_json()){
    rc = json_getenv_cstr(zKey);
    if(!rc && zCLIShort){
      rc = json_member_str(json_find_member(g.json.pParam, zCLIShort));
    }
  }
  if(!rc && (argPos>=0)){
    rc = json_command_arg((unsigned char)argPos);
  }
  return rc;
}

/*
** Short-hand form of json_find_option_cstr2(zKey,zCLILong,zCLIShort,-1).
*/
char const * json_find_option_cstr(char const * zKey,
                                   char const * zCLILong,
                                   char const * zCLIShort){
  return json_find_option_cstr2(zKey, zCLILong, zCLIShort, -1);
}

/*
** The boolean equivalent of json_find_option_cstr().
** If the option is not found, dftl is returned.
*/
int json_find_option_bool(char const * zKey,
                          char const * zCLILong,
                          char const * zCLIShort,
                          int dflt ){
  int rc = -1;
  if(!g.isHTTP){
    if(NULL != find_option(zCLILong ? zCLILong : zKey,
                           zCLIShort, 0)){
      rc = 1;
    }
  }
  if((-1==rc) && fossil_has_json()){
    rc = json_getenv_bool(zKey,-1);
  }
  return (-1==rc) ? dflt : rc;
}

/*
** The integer equivalent of json_find_option_cstr2().
** If the option is not found, dftl is returned.
*/
int json_find_option_int(char const * zKey,
                         char const * zCLILong,
                         char const * zCLIShort,
                         int dflt ){
  enum { Magic = -1947854832 };
  int rc = Magic;
  if(!g.isHTTP){
    /* FIXME: use strtol() for better error/dflt handling. */
    char const * opt = find_option(zCLILong ? zCLILong : zKey,
                                   zCLIShort, 1);
    if(NULL!=opt){
      rc = atoi(opt);
    }
  }
  if(Magic==rc){
    rc = json_getenv_int(zKey,Magic);
  }
  return (Magic==rc) ? dflt : rc;
}


/*
** Sets the value which json_getenv() finds for zKey, unless the
** request's payload has a value for it. The strings are copied.
** Returns the new value.
**
** The new value goes to the start of the list, to hide any earlier one.
** That takes the same time no matter how many parameters there are.
*/
JsonMember *json_setenv(const char *zKey, int eType, const char *zValue){
  JsonMember *p = 0;
  json_set_member(&p, zKey, eType, zValue);
  p->pNext = g.json.pParam;
  g.json.pParam = p;
  return p;
}

/*
** Undoes all calls of json_setenv() for zKey.
*/
void json_unsetenv(const char *zKey){
  while( json_find_member(g.json.pParam, zKey) ){
    json_unset_member(&g.json.pParam, zKey);
  }
}

/*
** Guesses a RESPONSE Content-Type value based (primarily) on the
** HTTP_ACCEPT header.
**
** It will try to figure out if the client can support
** application/json, text/javascript, and will fall back to
** text/plain if it cannot figure out anything more specific.
**
** The reply is always UTF-8. That goes without saying for
** application/json, which has no charset parameter (RFC 8259), and
** cgi_reply() says it for the text types.
**
** Returned memory is static and immutable, but if the environment
** changes after calling this then subsequent calls to this function
** might return different (also static/immutable) values.
*/
char const * json_guess_content_type(){
  const char *zAccept;
  if( g.json.jsonp ) return "text/javascript";
  zAccept = PD("HTTP_ACCEPT",NULL);
  if( zAccept==0
   || strstr(zAccept, "application/json")!=0
   || strstr(zAccept, "*/*")!=0
  ){
    return "application/json";
  }
  return "text/plain";
}

/*
 ** Given a request CONTENT_TYPE value, this function returns true
 ** if it is of a type which the JSON API can ostensibly read.
 **
 ** It accepts any of application/json, text/plain,
 ** application/javascript, or text/javascript. The former is
 ** preferred, but was not widespread when this API was initially
 ** built, so the latter forms are permitted as fallbacks.
 */
int json_can_consume_content_type(const char * zType){
  return fossil_strcmp(zType, "application/json")==0
    || fossil_strcmp(zType,"text/plain")==0/*assume this MIGHT be JSON*/
    || fossil_strcmp(zType,"text/javascript")==0
    || fossil_strcmp(zType,"application/javascript")==0;
}

/*
** Finishes pResponse and sends it to the output stream as the response
** object. The caller is responsible for ensuring that it meets API
** response envelope conventions.
**
** In CLI mode pResponse is sent to stdout immediately. In HTTP
** mode pResponse replaces any current CGI content but cgi_reply()
** is not called to flush the output.
**
** If g.json.jsonp is not NULL then the output is wrapped in a call of
** that function.
*/
static void json_write_response(Json *pResponse){
  Blob out;
  Blob indent;
  int i;
  blob_init(&indent, 0, 0);
  if( g.json.nIndent==1 ){
    blob_append_char(&indent, '\t');
  }else{
    for(i=0; i<g.json.nIndent; i++) blob_append_char(&indent, ' ');
  }
  json_finish(pResponse, g.json.nIndent ? blob_str(&indent) : 0, &out);
  if( g.isHTTP ){
    cgi_reset_content();
    if( g.json.jsonp ) cgi_printf("%s(",g.json.jsonp);
    cgi_append_content(blob_buffer(&out), blob_size(&out));
    if( g.json.jsonp ) cgi_append_content(")",1);
  }else{
    if( g.json.jsonp ) fossil_print("%s(", g.json.jsonp);
    fossil_print("%b%s\n", &out, g.json.jsonp ? ")" : "");
  }
  blob_reset(&indent);
  blob_reset(&out);
}

/*
** Sends pResponse with json_write_response().
**
** This function works only the first time it is called. It "should
** not" ever be called more than once but certain calling
** constellations might trigger that, in which case the second and
** subsequent calls are no-ops.
*/
static void json_send_response(Json *pResponse){
  static int once = 0;
  if( once++ ){
    json_reset(pResponse);
    return;
  }
  if( g.isHTTP && g.json.jsonp ){
    cgi_set_content_type("text/javascript");
  }
  json_write_response(pResponse);
}

/*
** Returns the current request's JSON authentication token, or NULL if
** none is found. The token's memory is owned by (or shared with)
** g.json.
**
** If an auth token is found in the GET/POST request data then fossil
** is given that data for use in authentication for this
** session. i.e. the GET/POST data overrides fossil's authentication
** cookie value (if any) and also works with clients which do not
** support cookies.
**
** Must be called once before login_check_credentials() is called or
** we will not be able to replace fossil's internal idea of the auth
** info in time (and future changes to that state may cause unexpected
** results).
**
** The result of this call are cached for future calls.
**
** Special case: if g.useLocalauth is true (i.e. the --localauth flag
** was used to start the fossil server instance) and the current
** connection is "local", any authToken provided by the user is
** ignored and no new token is created: localauth mode trumps the
** authToken.
*/
JsonMember *json_auth_token(void){
  assert(g.json.isInit && "json_bootstrap_early() was not called!");
  if( g.json.pAuthToken==0 && g.noPswd==0
      /* g.noPswd!=0 means the user was logged in via a local
         connection using --localauth. */
      ){
    /* Try to get an authorization token from GET parameter, POSTed
       JSON, or fossil cookie (in that order). */
    g.json.pAuthToken = json_getenv(FossilJsonKeys.authToken);
    if( json_member_str(g.json.pAuthToken)
       && !PD(login_cookie_name(),NULL)){
      /* tell fossil to use this login info.

         FIXME?: because the JSON bits don't carry around
         login_cookie_name(), there is(?) a potential(?) login hijacking
         window here. We may need to change the JSON auth token to be in
         the form: login_cookie_name()=...

         Then again, the hardened cookie value helps ensure that
         only a proper key/value match is valid.
      */
      cgi_replace_parameter( login_cookie_name(),
                             json_member_str(g.json.pAuthToken) );
    }else if( g.isHTTP ){
      /* try fossil's conventional cookie. */
      /* Reminder: chicken/egg scenario regarding db access in CLI
         mode because login_cookie_name() needs the db. CLI
         mode does not use any authentication, so we don't need
         to support it here.
      */
      char const * zCookie = P(login_cookie_name());
      if( zCookie && *zCookie ){
        /* Transfer fossil's cookie to JSON for downstream convenience... */
        json_set_member(&g.json.pCookieToken, FossilJsonKeys.authToken,
                        JSON_TYPE_STRING, zCookie);
        g.json.pAuthToken = g.json.pCookieToken;
      }
    }
  }
  return g.json.pAuthToken;
}

/*
** Returns non-zero if the json_bootstrap_early() function has already
** been called.  In general, this function should be used sparingly,
** e.g. from low-level support functions like fossil_warning() where
** there is genuine uncertainty about whether (or not) the JSON setup
** has already been called.
*/
int json_is_bootstrapped_early(void){
  return g.json.isInit;
}

/*
** Initializes some JSON bits which need to be initialized relatively
** early on. It should be called by any routine which might need to
** call into JSON relatively early on in the init process.
** Specifically, early on in cgi_init() and json_cmd_top(), but also
** from any error reporting routines which might be triggered (early
** on in those functions).
**
** This code does not (and must not) rely on any of the fossil
** environment having been set up. e.g. it must not use cgi_parameter()
** and friends because this must be called before those data are
** initialized.
**
** If called multiple times, calls after the first are a no-op.
*/
void json_bootstrap_early(void){
  if( g.json.isInit ) return;
  g.json.isInit = 1;
  blob_init(&g.json.warnings, 0, 0);
  g.json.timerId = fossil_timer_start();
}

/*
** Frees the data of the current request.
*/
void json_free_request(void){
  int i;
  if( !g.json.isInit ) return;
  json_free_members(g.json.pParam);
  json_free_members(g.json.pPost);
  json_free_members(g.json.pPayload);
  json_free_members(g.json.pCookieToken);
  fossil_free(g.json.zPost);
  fossil_free(g.json.zPayload);
  for(i=0; i<g.json.nCmd; i++) fossil_free(g.json.azCmd[i]);
  fossil_free(g.json.azCmd);
  blob_reset(&g.json.warnings);
  memset(&g.json, 0, sizeof(g.json));
}

/*
** Reads the request envelope from pIn, which holds the body of a POST
** request or the file of the --json-input option. If it is not a JSON
** object, sends an error response of type FSL_JSON_E_INVALID_REQUEST
** and exits (in HTTP mode with exit code 0).
*/
void json_read_request(Blob *pIn){
  char *zErr = json_parse_error(pIn);
  JsonMember *p;
  if( zErr==0 && json_type(blob_str(pIn))!=JSON_TYPE_OBJECT ){
    zErr = fossil_strdup("Request envelope must be a JSON Object"
                         " (not array).");
  }
  if( zErr ){
    cgi_set_content_type(json_guess_content_type());
    json_err(FSL_JSON_E_INVALID_REQUEST, zErr, 1);
    if( g.isHTTP ) cgi_reply();
    fossil_exit(g.isHTTP ? 0 : 1);
  }
  g.json.zPost = fossil_strdup(blob_str(pIn));
  g.json.pPost = json_members(g.json.zPost);
  p = json_find_member(g.json.pPost, FossilJsonKeys.payload);
  if( p ){
    g.json.ePayload = p->eType;
    g.json.zPayload = fossil_strdup(p->zValue);
    if( p->eType==JSON_TYPE_OBJECT ){
      g.json.pPayload = json_members(g.json.zPayload);
    }
  }
}

/*
** Appends a warning object to the (pending) JSON response.
**
** Code must be a FSL_JSON_W_xxx value from the FossilJsonCodes enum.
**
** A Warning object has this JSON structure:
**
** { "code":integer, "text":"string" }
**
** But the text part is optional.
**
** If msg is non-NULL and not empty then it is used as the "text"
** property's value. It is copied, and need not refer to static
** memory.
**
** CURRENTLY this code only allows a given warning code to be
** added one time, and elides subsequent warnings. The intention
** is to remove that burden from loops which produce warnings.
**
** FIXME: if msg is NULL then use a standard string for
** the given code. If !*msg then elide the "text" property,
** for consistency with how json_err() works.
*/
void json_warn( int code, char const * fmt, ... ){
  Json warning;
  assert( (code>FSL_JSON_W_START)
          && (code<FSL_JSON_W_END)
          && "Invalid warning code.");
  assert(g.json.isInit && "json_bootstrap_early() was not called!");
  json_init(&warning);
  json_open_object(&warning, 0);
  json_add_int(&warning, "code", code);
  if(fmt && *fmt){
    /* FIXME: treat NULL fmt as standard warning message for
       the code, but we don't have those yet.
    */
    va_list vargs;
    char * msg;
    va_start(vargs,fmt);
    msg = vmprintf(fmt,vargs);
    va_end(vargs);
    json_add_str(&warning, "text", msg);
    fossil_free(msg);
  }
  json_close(&warning);
  if( blob_size(&g.json.warnings) ) blob_append_char(&g.json.warnings, ',');
  blob_append(&g.json.warnings, blob_buffer(&warning.out),
              blob_size(&warning.out));
  json_reset(&warning);
}

/*
** Adds the array of all warnings so far.
*/
static void json_add_warnings(Json *p, const char *zKey){
  Blob list;
  blob_init(&list, 0, 0);
  blob_appendf(&list, "[%s]", blob_str(&g.json.warnings));
  json_add_raw(p, zKey, blob_str(&list));
  blob_reset(&list);
}

/*
** Finds the next token in *pz, which is a list with separators cSep,
** and moves *pz to the end of it. Skips whitespace at its start, and
** skips empty tokens. Returns the token in memory from fossil_malloc(),
** or NULL if there are no more.
*/
static char *json_next_token(const char **pz, char cSep){
  const char *z = *pz;
  const char *zStart;
  while( z[0] && (z[0]==cSep || fossil_isspace(z[0])) ) z++;
  zStart = z;
  while( z[0] && z[0]!=cSep ) z++;
  *pz = z;
  return z>zStart ? fossil_strndup(zStart, (int)(z-zStart)) : 0;
}

/*
** Adds an element to the command path. See json_command_arg(). zPart
** must be from fossil_malloc(), and is owned by g.json then.
*/
static void json_append_command(char *zPart){
  g.json.azCmd = fossil_realloc(g.json.azCmd,
                                sizeof(char*)*(g.json.nCmd+1));
  g.json.azCmd[g.json.nCmd++] = zPart;
}

/*
** SETTING: json-jsonp    boolean default=off
**
** If this setting is on, HTTP JSON requests may wrap the reply in a
** JavaScript callback named by the "jsonp" parameter.  The default is
** off, so a foreign page cannot read a JSON reply by loading it as a
** script.  Same-origin pages use ordinary fetch() instead.  The
** command-line option --jsonp is not affected.
*/
/*
** True if HTTP may honor the jsonp parameter.  CLI always may.
*/
static int json_jsonp_allowed(void){
  return !g.isHTTP || db_get_boolean("json-jsonp", 0);
}

/*
** True if zName may be the name of a JSONP callback. It goes into a
** script, so it must be nothing but a name such as "a", "a.b" or "a[1]".
** NULL counts as valid.
*/
static int json_is_jsonp_name(const char *zName){
  int i;
  for(i=0; zName && zName[i]; i++){
    if( !fossil_isalnum(zName[i]) && strchr("_$.[]", zName[i])==0 ) return 0;
  }
  return 1;
}

/*
** Performs some common initialization of JSON-related state.  Must be
** called by the json_page_top() and json_cmd_top() dispatching
** functions to set up the JSON stat used by the dispatched functions.
**
** Implicitly sets up the login information state in CGI mode, but
** does not perform any permissions checking. It _might_ (haven't
** tested this) die with an error if an auth cookie is malformed.
**
** This must be called by the top-level JSON command dispatching code
** before they do any work.
**
** This must only be called once, or an assertion may be triggered.
*/
void json_bootstrap_late(){
  static char once = 0  /* guard against multiple runs */;
  char const * zPath = P("PATH_INFO");
  assert(g.json.isInit && "json_bootstrap_early() was not called!");
  assert( (0==once) && "json_bootstrap_late() called too many times!");
  if( once ){
    return;
  }else{
    once = 1;
  }
  assert(g.json.isJsonMode
         && "g.json.isJsonMode should have been set up by now.");
  g.json.resultCode = 0;
  g.json.iCmdOffset = -1;
  if( !g.isHTTP && g.fullHttpReply ){
    /* workaround for server mode, so we see it as CGI mode. */
    g.isHTTP = 1;
  }
  g.json.jsonp = 0;
  if( json_jsonp_allowed() ){
    g.json.jsonp = PD("jsonp",NULL);
    if( !json_is_jsonp_name(g.json.jsonp) ){
      g.json.jsonp = 0;  /* found again below, for the error message */
    }
  }

  if(g.isHTTP){
    cgi_set_content_type(json_guess_content_type())
      /* reminder: must be done after g.json.jsonp is initialized */
      ;
#if 0
    /* Calling this seems to trigger an SQLITE_MISUSE warning???
       Maybe it's not legal to set the logger more than once?
    */
    sqlite3_config(SQLITE_CONFIG_LOG, NULL, 0)
        /* avoids debug messages on stderr in JSON mode */
        ;
#endif
  }

  /*
    The following if/else block translates the PATH_INFO path (in
    CLI/server modes) or g.argv (CLI mode) into an internal list so
    that we can simplify command dispatching later on.

    Note that translating g.argv this way is overkill but allows us to
    avoid CLI-only special-case handling in other code, e.g.
    json_command_arg().
  */
  if( zPath ){/* Either CGI or server mode... */
    /* Translate PATH_INFO into a list for later convenience. */
    char *zPart;
    while( (zPart = json_next_token(&zPath, '/'))!=0 ){
      dehttpize(zPart);
      json_append_command(zPart);
    }
  }else{/* assume CLI mode */
    int i;
    char const * arg;
    for(i = 1/*skip argv[0]*/; i < g.argc; ++i ){
      arg = g.argv[i];
      if( !arg || !*arg ){
        continue;
      }
      if('-' == *arg){
        /* workaround to skip CLI args so that
           json_command_arg() does not see them.
           This assumes that all arguments come LAST
           on the command line.
        */
        break;
      }
      json_append_command(fossil_strdup(arg));
    }
  }

  while(!g.isHTTP){
    /* Simulate JSON POST data via input file.  Pedantic reminder:
       error handling does not honor user-supplied g.json.nIndent
       because that cannot (generically) be configured until after
       POST-reading is finished.
    */
    FILE * inFile = NULL;
    char const * jfile = find_option("json-input",NULL,1);
    Blob json = BLOB_INITIALIZER;
    if(!jfile || !*jfile){
      break;
    }
    inFile = (0==strcmp("-",jfile))
      ? stdin
      : fossil_fopen(jfile,"rb");
    if(!inFile){
      g.json.resultCode = FSL_JSON_E_FILE_OPEN_FAILED;
      fossil_fatal("Could not open JSON file [%s].",jfile)
        /* Does not return. */
        ;
    }
    blob_read_from_channel(&json, inFile, -1);
    fossil_fclose(inFile);
    json_read_request(&json);
    blob_reset(&json);
    break;
  }

  /* Anything which needs json_getenv() and friends should go after
     this point.
  */

  if( g.json.nCmd==1 ){
    /* special case: if we're at the top path, look for
       a "command" request arg which specifies which command
       to run.
    */
    char const * cmd = json_getenv_cstr("command");
    if(cmd){
      const char *z = cmd;
      char *zPart;
      while( (zPart = json_next_token(&z, '/'))!=0 ) json_append_command(zPart);
      g.json.zCommand = cmd;
    }
  }


  if(!g.json.jsonp && json_jsonp_allowed()){
    const char *zJsonp = json_find_option_cstr("jsonp",NULL,NULL);
    if( !json_is_jsonp_name(zJsonp) ){
      json_err(FSL_JSON_E_INVALID_ARGS,
               "The name in 'jsonp' may have only letters, digits and"
               " the characters _ $ . [ ]", 1);
      if( g.isHTTP ) cgi_reply();
      fossil_exit(g.isHTTP ? 0 : 1);
    }
    g.json.jsonp = zJsonp;
  }
  if(!g.isHTTP){
    g.json.errorDetailParanoia = 0;/*disable error code dumb-down for CLI mode*/
  }

  {/* set up JSON output formatting options. */
    int indent = -1;
    indent = json_find_option_int("indent",NULL,"I",-1);
    g.json.nIndent = (0>indent)
      ? (g.isHTTP ? 0 : 1)
      : (unsigned char)indent;
  }

  if( g.isHTTP ){
    json_auth_token()/* will copy our auth token, if any, to fossil's
                        core, which we need before we call
                        login_check_credentials(). */;
    login_check_credentials()/* populates g.perm */;
  }
  else{
    /* FIXME: we need an option which allows us to skip this. At least
       one known command (/json/version) does not need an opened
       repo. The problem here is we cannot know which functions need
       it from here (because command dispatching hasn't yet happened)
       and all other commands rely on the repo being opened before
       they are called. A textbook example of lack of foresight :/.
     */
    db_find_and_open_repository(OPEN_ANY_SCHEMA,0);
  }
}

/*
** Returns the ndx'th item in the "command path", where index 0 is the
** position of the "json" part of the path. Returns NULL if ndx is out
** of bounds or there is no "json" path element.
**
** In CLI mode the "path" is the list of arguments (skipping argv[0]).
** In server/CGI modes the path is taken from PATH_INFO.
**
** The returned bytes are owned by g.json.
**
** Note that CLI options are not included in the command path. Use
** find_option() to get those.
**
*/
char const * json_command_arg(unsigned short ndx){
  int i;
  assert( g.json.azCmd && "Internal error. Was json_bootstrap_late() called?");
  for(i=0; g.json.iCmdOffset<0 && i<g.json.nCmd; i++){
    /* first-time setup. */
    if( g.isHTTP/*workaround for "abbreviated name" in CLI mode*/
        ? (0==strncmp("json",g.json.azCmd[i],4))
        : (0==strcmp(g.argv[1],g.json.azCmd[i]))
    ){
      g.json.iCmdOffset = i;
    }
  }
  if( g.json.iCmdOffset<0 ) return 0;
  i = g.json.iCmdOffset + ndx;
  return i<g.json.nCmd ? g.json.azCmd[i] : 0;
}

/* Returns the C-string form of json_auth_token(), or NULL
** if json_auth_token() returns NULL.
*/
char const * json_auth_token_cstr(){
  return json_member_str(json_auth_token());
}

/*
** Returns the JsonPageDef with the given name, or NULL if no match is
** found.
**
** head must be a pointer to an array of JsonPageDefs in which the
** last entry has a NULL name.
*/
JsonPageDef const * json_handler_for_name( char const * name,
                                           JsonPageDef const * head ){
  JsonPageDef const * pageDef = head;
  assert( head != NULL );
  if(name && *name) for( ; pageDef->name; ++pageDef ){
    if( 0 == strcmp(name, pageDef->name) ){
      return pageDef;
    }
  }
  return NULL;
}

/*
** Given a Fossil/JSON result code, this function "dumbs it down"
** according to the current value of g.json.errorDetailParanoia. The
** dumbed-down value is returned.
**
** This function assert()s that code is in the inclusive range 0 to
** 9999.
**
** Note that WARNING codes (1..999) are never dumbed down.
**
*/
static int json_dumbdown_rc( int code ){
  if(!g.json.errorDetailParanoia
     || !code
     || ((code>=FSL_JSON_W_START) && (code<FSL_JSON_W_END))){
    return code;
  }else{
    int modulo = 0;
    assert((code >= 1000) && (code <= 9999) && "Invalid Fossil/JSON code.");
    switch( g.json.errorDetailParanoia ){
      case 1: modulo = 10; break;
      case 2: modulo = 100; break;
      case 3: modulo = 1000; break;
      default: break;
    }
    if( modulo ) code = code - (code % modulo);
    return code;
  }
}

/*
** Internal helper for json_create_response(). Adds the member
** "command": the first g.json.dispatchDepth elements of the command
** path, without the "json" part.
*/
static void json_add_command_path(Json *p){
  Blob path = empty_blob;
  int i;
  for(i=1; i<=g.json.dispatchDepth && i<g.json.nCmd; i++){
    blob_appendf(&path,"%s%s", (i>1 ? "/": ""), g.json.azCmd[i]);
  }
  json_add_str(p, "command", blob_str(&path));
  blob_reset(&path);
}

/*
** Returns the current user's capabilities, in memory from fossil_malloc(),
** or NULL if g.userUid is invalid. That is so in CLI mode (where there is
** no logged-in user).
*/
static char *json_user_cap(void){
  if( g.userUid<=0 ) return 0;
  return db_text(0, "SELECT cap FROM user WHERE uid=%d", g.userUid);
}

/*
** Adds an object with the members in the list pList. If a key is there
** more than once, only its first value counts.
*/
static void json_add_members(Json *p, const char *zKey, JsonMember *pList){
  JsonMember *pMember;
  json_open_object(p, zKey);
  for(pMember=pList; pMember; pMember=pMember->pNext){
    if( json_find_member(pList, pMember->zKey)==pMember ){
      json_add_member(p, pMember->zKey, pMember);
    }
  }
  json_close(p);
}

/*
** Adds a JSON Object representation of the global g object.
*/
static void json_add_g(Json *p, const char *zKey){
  char *zCap = json_user_cap();
  int i;
  json_open_object(p, zKey);
#define INT(OBJ,K) json_add_int(p, #K, OBJ.K)
#define CSTR(OBJ,K) json_add_str_or_null(p, #K, OBJ.K)
  json_add_str_or_null(p, "capabilities", zCap);
  fossil_free(zCap);
  INT(g, argc);
  INT(g, isConst);
  CSTR(g, zConfigDbName);
  INT(g, repositoryOpen);
  INT(g, localOpen);
  INT(g, minPrefix);
  INT(g, fSqlTrace);
  INT(g, fSqlStats);
  INT(g, fSqlPrint);
  INT(g, fQuiet);
  INT(g, fHttpTrace);
  INT(g, fSystemTrace);
  INT(g, fNoSync);
  INT(g, iErrPriority);
  INT(g, sslNotAvailable);
  INT(g, cgiOutput);
  INT(g, xferPanic);
  INT(g, fullHttpReply);
  INT(g, xlinkClusterOnly);
  INT(g, fTimeFormat);
  INT(g, markPrivate);
  INT(g, clockSkewSeen);
  INT(g, isHTTP);
  INT(g.url, isFile);
  INT(g.url, isHttps);
  INT(g.url, isSsh);
  INT(g.url, port);
  INT(g.url, dfltPort);
  INT(g, useLocalauth);
  INT(g, noPswd);
  INT(g, userUid);
  INT(g, rcvid);
  INT(g, okCsrf);
  INT(g, thTrace);
  INT(g, isHome);
  INT(g, nAux);
  INT(g, allowSymlinks);

  CSTR(g, zOpenRevision);
  CSTR(g, zLocalRoot);
  CSTR(g, zPath);
  CSTR(g, zExtra);
  CSTR(g, zBaseURL);
  CSTR(g, zTop);
  CSTR(g, zContentType);
  CSTR(g, zErrMsg);
  CSTR(g.url, name);
  CSTR(g.url, hostname);
  CSTR(g.url, protocol);
  CSTR(g.url, path);
  CSTR(g.url, canonical);
  CSTR(g.url, fossil);
  CSTR(g, zLogin);
  CSTR(g, zSSLIdentity);
  CSTR(g, zIpAddr);
  json_open_object(p, "json");
  INT(g.json, isJsonMode);
  INT(g.json, resultCode);
  INT(g.json, errorDetailParanoia);
  INT(g.json, dispatchDepth);
  CSTR(g.json, jsonp);
  /* This was the list of the values which the JSON library kept.  There is
  ** no such list now. */
  json_open_array(p, "gc");
  json_close(p);
  json_open_array(p, "cmd");
  for(i=0; i<g.json.nCmd; i++) json_add_str(p, 0, g.json.azCmd[i]);
  json_close(p);
  json_add_members(p, "param", g.json.pParam);
  if( g.json.zPost ){
    json_add_members(p, "POST", g.json.pPost);
  }else{
    json_add_null(p, "POST");
  }
  if( blob_size(&g.json.warnings) ){
    json_add_warnings(p, "warnings");
  }else{
    json_add_null(p, "warnings");
  }
  json_close(p);
#undef INT
#undef CSTR
  json_close(p);
}


/*
** Adds the request's "requestId", just as it is there. The search order
** is the one of json_getenv().
*/
static void json_add_request_id(Json *p){
  const char *zKey = FossilJsonKeys.requestId;
  JsonMember *pId = json_getenv(zKey);
  const char *zFrom = 0;
  char *zRaw;
  if( pId==0 ) return;
  if( pId==json_req_payload_get(zKey) ){
    zFrom = g.json.zPayload;
  }else if( pId==json_find_member(g.json.pPost, zKey) ){
    zFrom = g.json.zPost;
  }
  zRaw = zFrom ? json_member_raw(zFrom, zKey) : 0;
  if( zRaw ){
    json_add_raw(p, zKey, zRaw);
    fossil_free(zRaw);
  }else{
    json_add_member(p, zKey, pId);
  }
}

/*
** Writes a Fossil/JSON response envelope to p, which must be empty.
**
** If resultCode is 0 then it defaults to g.json.resultCode. If that is
** 0 too and pPayload is not NULL and not empty, then it becomes the
** "payload" property. On an error it is discarded. In either case,
** pPayload is empty afterwards.
**
** pMsg is an optional message string property (resultText) of the
** response. If resultCode is non-0 and pMsg is NULL then
** json_err_cstr() is used to get the error string. The caller may
** provide his own or may use an empty string to suppress the
** resultText property.
*/
static void json_create_response(
  Json *p,
  int resultCode,
  const char *pMsg,
  Json *pPayload
){
  resultCode = json_dumbdown_rc(resultCode ? resultCode : g.json.resultCode);
  json_init(p);
  json_open_object(p, 0);
  json_add_str(p, "fossil", MANIFEST_UUID);
  json_add_int(p, FossilJsonKeys.timestamp, (sqlite3_int64)time(0));
  if( 0 != resultCode ){
    if( ! pMsg ){
      pMsg = g.zErrMsg;
      if(!pMsg){
        pMsg = json_err_cstr(resultCode);
      }
    }
    json_add_str(p, FossilJsonKeys.resultCode, json_rc_cstr(resultCode));
  }
  if( pMsg && *pMsg ){
    json_add_str(p, FossilJsonKeys.resultText, pMsg);
  }
  if( g.json.zCommand ){
    json_add_str(p, "command", g.json.zCommand);
  }else{
    json_add_command_path(p);
  }
  json_add_request_id(p);
  if(fossil_timer_is_active(g.json.timerId)){
    /* This is, philosophically speaking, not quite the right place
       for ending the timer, but this is the one function which all of
       the JSON exit paths use (and they call it after processing,
       just before they end).
    */
    sqlite3_uint64 span = fossil_timer_stop(g.json.timerId);
    json_add_int(p, "procTimeUs", (sqlite3_int64)span);
    json_add_int(p, "procTimeMs", (sqlite3_int64)(span/1000));
    assert(!fossil_timer_is_active(g.json.timerId));
    g.json.timerId = -1;
  }
  if( blob_size(&g.json.warnings) ) json_add_warnings(p, "warnings");

  /* Only add the payload to SUCCESS responses. Else delete it. */
  if( pPayload ){
    if( resultCode ){
      json_reset(pPayload);
    }else{
      json_add_json(p, FossilJsonKeys.payload, pPayload);
    }
  }

  if((g.perm.Admin||g.perm.Setup)
     && json_find_option_bool("debugFossilG","json-debug-g",NULL,0)
     ){
    json_add_g(p, "g");
  }
  json_close(p);
}

/*
** Outputs a JSON error response to either the cgi_xxx() family of
** buffers (in CGI/server mode) or stdout (in CLI mode). If rc is 0
** then g.json.resultCode is used. If that is also 0 then the "Unknown
** Error" code is used.
**
** If g.isHTTP then the generated JSON error response object replaces
** any currently buffered page output. Because the output goes via
** the cgi_xxx() family of functions, this function inherits any
** compression which fossil does for its output.
**
** If alsoOutput is true AND g.isHTTP then cgi_reply() is called to
** flush the output (and headers). Generally only do this if you are
** about to call exit().
**
** If !g.isHTTP then alsoOutput is ignored and all output is sent to
** stdout immediately.
**
** For generating the resultText property: if msg is not NULL then it
** is used as-is. If it is NULL then g.zErrMsg is checked, and if that
** is NULL then json_err_cstr(code) is used.
*/
void json_err( int code, char const * msg, int alsoOutput ){
  int rc = code ? code : (g.json.resultCode
                          ? g.json.resultCode
                          : FSL_JSON_E_UNKNOWN);
  Json resp;
  if(g.json.isJsonMode==0) return;
  rc = json_dumbdown_rc(rc);
  if( rc && !msg ){
    msg = g.zErrMsg;
    if(!msg){
      msg = json_err_cstr(rc);
    }
  }
  json_create_response(&resp, rc, msg, NULL);
  if( g.isHTTP && !alsoOutput ){
    json_write_response(&resp);
  }else{
    json_send_response(&resp);
  }
}

/*
** Sets g.json.resultCode and g.zErrMsg, but does not report the error
** via json_err(). Returns the code passed to it.
**
** code must be in the inclusive range 1000..9999.
*/
int json_set_err( int code, char const * fmt, ... ){
  assert( (code>=1000) && (code<=9999) );
  fossil_free(g.zErrMsg);
  g.json.resultCode = code;
  if(!fmt || !*fmt){
    g.zErrMsg = fossil_strdup(json_err_cstr(code));
  }else{
    va_list vargs;
    char * msg;
    va_start(vargs,fmt);
    msg = vmprintf(fmt, vargs);
    va_end(vargs);
    g.zErrMsg = msg;
  }
  return code;
}

/*
** Adds an array with the names of the tags of the check-in rid, unless
** it has none. See info_tags_of_checkin() for more details.
*/
void json_add_tags(Json *p, const char *zKey, int rid){
  json_add_sql(p, zKey,
    "SELECT CASE WHEN count(*)=0 THEN NULL"
    " ELSE json_group_array(substr(tagname,5)) END"
    " FROM tagxref, tag"
    " WHERE tagxref.rid=%d AND tagxref.tagtype>0"
    "   AND tag.tagid=tagxref.tagid"
    "   AND tag.tagname GLOB 'sym-*'",
    rid);
}

/*
** Adds a Julian day as a Unix Epoch timestamp.
*/
void json_add_julian(Json *p, const char *zKey, double rDate){
  json_add_int(p, zKey,
      db_int64(0,"SELECT cast(strftime('%%s',%lf) as int)", rDate));
}

/*
** Impl of /json/resultCodes
**
*/
static void json_page_resultCodes(Json *pPay){
  json_open_array(pPay, 0);
#define C(K) \
  json_open_object(pPay, 0); \
  json_add_str(pPay, "resultCode", json_rc_cstr(FSL_JSON_E_##K)); \
  json_add_str(pPay, "cSymbol", "FSL_JSON_E_"#K); \
  json_add_int(pPay, "number", FSL_JSON_E_##K); \
  json_add_str(pPay, "description", json_err_cstr(FSL_JSON_E_##K)); \
  json_close(pPay)

  C(GENERIC);
  C(INVALID_REQUEST);
  C(UNKNOWN_COMMAND);
  C(UNKNOWN);
  C(TIMEOUT);
  C(ASSERT);
  C(ALLOC);
  C(NYI);
  C(PANIC);
  C(MANIFEST_READ_FAILED);
  C(FILE_OPEN_FAILED);

  C(AUTH);
  C(MISSING_AUTH);
  C(DENIED);
  C(WRONG_MODE);
  C(LOGIN_FAILED);
  C(LOGIN_FAILED_NOSEED);
  C(LOGIN_FAILED_NONAME);
  C(LOGIN_FAILED_NOPW);
  C(LOGIN_FAILED_NOTFOUND);

  C(USAGE);
  C(INVALID_ARGS);
  C(MISSING_ARGS);
  C(AMBIGUOUS_UUID);
  C(UNRESOLVED_UUID);
  C(RESOURCE_ALREADY_EXISTS);
  C(RESOURCE_NOT_FOUND);

  C(DB);
  C(STMT_PREP);
  C(STMT_BIND);
  C(STMT_EXEC);
  C(DB_LOCKED);
  C(DB_NEEDS_REBUILD);
  C(DB_NOT_FOUND);
  C(DB_NOT_VALID);
#undef C
  json_close(pPay);
}


/*
** /json/version implementation.
*/
static void json_page_version(Json *pPay){
  json_open_object(pPay, 0);
  json_add_str(pPay, "manifestUuid", MANIFEST_UUID);
  json_add_str(pPay, "manifestVersion", MANIFEST_VERSION);
  json_add_str(pPay, "manifestDate", MANIFEST_DATE);
  json_add_str(pPay, "manifestYear", MANIFEST_YEAR);
  json_add_str(pPay, "releaseVersion", RELEASE_VERSION);
  json_add_int(pPay, "releaseVersionNumber", RELEASE_VERSION_NUMBER);
  json_add_int(pPay, "resultCodeParanoiaLevel", g.json.errorDetailParanoia);
  json_add_str(pPay, "jsonApiVersion", FOSSIL_JSON_API_VERSION);
  json_close(pPay);
}

/*
** Implementation for /json/cap
**
** Returned object contains details about the "capabilities" of the
** current user (what he may/may not do).
**
** This is primarily intended for debuggering, but may have
** a use in client code. (?)
*/
static void json_page_cap(Json *pPay){
  Stmt q;
  json_open_object(pPay, 0);
  db_prepare(&q, "SELECT login, cap FROM user WHERE uid=%d", g.userUid);
  if( db_step(&q)==SQLITE_ROW ){
    /* reminder: we don't use g.zLogin because it's 0 for the guest
       user and the HTML UI appears to currently allow the name to be
       changed (but doing so would break other code). */
    json_add_str(pPay, "name", db_column_text(&q, 0));
    json_add_str(pPay, "capabilities", db_column_text(&q, 1));
  }
  db_finalize(&q);
  json_open_object(pPay, "permissionFlags");
#define ADD(X,K) json_add_bool(pPay, K, g.perm.X)
  ADD(Setup,"setup");
  ADD(Admin,"admin");
  ADD(Password,"password");
  ADD(Write,"checkin");
  ADD(Read,"checkout");
  ADD(Hyperlink,"history");
  ADD(Clone,"clone");
  ADD(RdWiki,"readWiki");
  ADD(NewWiki,"createWiki");
  ADD(ApndWiki,"appendWiki");
  ADD(WrWiki,"editWiki");
  ADD(ModWiki,"moderateWiki");
  ADD(RdTkt,"readTicket");
  ADD(NewTkt,"createTicket");
  ADD(ApndTkt,"appendTicket");
  ADD(WrTkt,"editTicket");
  ADD(ModTkt,"moderateTicket");
  ADD(Attach,"attachFile");
  ADD(TktFmt,"createTicketReport");
  ADD(RdAddr,"readPrivate");
  ADD(Zip,"zip");
  ADD(Private,"xferPrivate");
  ADD(WrUnver,"writeUnversioned");
  ADD(RdForum,"readForum");
  ADD(WrForum,"writeForum");
  ADD(WrTForum,"writeTrustedForum");
  ADD(ModForum,"moderateForum");
  ADD(AdminForum,"adminForum");
  ADD(EmailAlert,"emailAlert");
  ADD(Announce,"announce");
  ADD(Debug,"debug");
  ADD(Chat,"chat");
#undef ADD
  json_close(pPay);
  json_close(pPay);
}

/*
** Implementation of the /json/stat page/command.
**
*/
static void json_page_stat(Json *pPay){
  i64 fsize;
  int n;
  int full;
  char *z;
  if( !g.perm.Read ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'o' permissions.");
    return;
  }
  full = json_find_option_bool("full",NULL,"f",
              json_find_option_bool("verbose",NULL,"v",0));

  json_open_object(pPay, 0);
  z = db_get("project-name",NULL);
  json_add_str(pPay, "projectName", z);
  fossil_free(z);
  z = db_get("project-description",NULL);
  json_add_str(pPay, "projectDescription", z);
  fossil_free(z);
  fsize = file_size(g.zRepositoryName, ExtFILE);
  json_add_int(pPay, "repositorySize", fsize);

  if(full){
    n = db_int(0, "SELECT count(*) FROM blob");
    json_add_int(pPay, "blobCount", n);
    json_add_int(pPay, "deltaCount", db_int(0, "SELECT count(*) FROM delta"));
    if( n>0 ){
      i64 t;
      int a, b;
      Stmt q;
      db_prepare(&q, "SELECT total(size), avg(size), max(size)"
                 " FROM blob WHERE size>0");
      db_step(&q);
      t = db_column_int64(&q, 0);
      json_add_int(pPay, "uncompressedArtifactSize", t);
      json_add_int(pPay, "averageArtifactSize", db_column_int(&q, 1));
      json_add_int(pPay, "maxArtifactSize", db_column_int(&q, 2));
      db_finalize(&q);
      if( t/fsize < 5 ){
        b = 10;
        fsize /= 10;
      }else{
        b = 1;
      }
      a = t/fsize;
      json_add_strf(pPay, "compressionRatio", "%d:%d", a, b);
    }
    json_add_int(pPay, "checkinCount",
       db_int(0, "SELECT count(distinct mid) FROM mlink /*scan*/"));
    json_add_int(pPay, "fileCount",
       db_int(0, "SELECT count(*) FROM filename /*scan*/"));
    json_add_int(pPay, "wikiPageCount",
       db_int(0, "SELECT count(*) FROM tag  /*scan*/"
                 " WHERE +tagname GLOB 'wiki-*'"));
    json_add_int(pPay, "ticketCount",
       db_int(0, "SELECT count(*) FROM tag  /*scan*/"
                 " WHERE +tagname GLOB 'tkt-*'"));
  }/*full*/
  n = db_int(0, "SELECT julianday('now') - (SELECT min(mtime) FROM event)"
                " + 0.99");
  json_add_int(pPay, "ageDays", n);
  json_add_double(pPay, "ageYears", n/365.2425);
  z = db_get("project-code","");
  json_add_str(pPay, "projectCode", z);
  fossil_free(z);
  json_add_str(pPay, "compiler", COMPILER_NAME);

  json_open_object(pPay, "sqlite");
  json_add_strf(pPay, "version", "%.19s [%.10s] (%s)", sqlite3_sourceid(),
                &sqlite3_sourceid()[20], sqlite3_libversion());
  json_add_int(pPay, "pageCount", db_int(0, "PRAGMA repository.page_count"));
  json_add_int(pPay, "pageSize", db_int(0, "PRAGMA repository.page_size"));
  json_add_int(pPay, "freeList",
               db_int(0, "PRAGMA repository.freelist_count"));
  z = db_text(0, "PRAGMA repository.encoding");
  json_add_str(pPay, "encoding", z);
  fossil_free(z);
  z = db_text(0, "PRAGMA repository.journal_mode");
  json_add_str_or_null(pPay, "journalMode", z && z[0] ? z : 0);
  fossil_free(z);
  json_close(pPay);
  json_close(pPay);
}




/*
** Creates a comma-separated list of command names
** taken from zPages. zPages must be an array of objects
** whose final entry MUST have a NULL name value or results
** are undefined.
**
** The list is appended to pOut. The number of items (not bytes)
** appended are returned. If filterByMode is non-0 then the result
** list will contain only commands which are able to run in the
** current run mode (CLI vs. HTTP).
*/
static int json_pagedefs_to_string(JsonPageDef const * zPages,
                                   Blob * pOut, int filterByMode){
  int i = 0;
  for( ; zPages->name; ++zPages, ++i ){
    if(filterByMode){
      if(g.isHTTP && zPages->runMode < 0) continue;
      else if(zPages->runMode > 0) continue;
    }
    blob_append(pOut, zPages->name, -1);
    if((zPages+1)->name){
      blob_append(pOut, ", ",2);
    }
  }
  return i;
}

/*
** Creates an error message using zErrPrefix and the given array of
** JSON command definitions, and sets the g.json error state to
** reflect FSL_JSON_E_MISSING_ARGS. If zErrPrefix is NULL then
** some default is used (e.g. "Try one of: "). If it is "" then
** no prefix is used.
**
** The intention is to provide the user (via the response.resultText)
** a list of available commands/subcommands.
**
*/
void json_dispatch_missing_args_err( JsonPageDef const * pCommands,
                                     char const * zErrPrefix ){
  Blob cmdNames = empty_blob;
  blob_init(&cmdNames,NULL,0);
  if( !zErrPrefix ) {
    zErrPrefix = "Try one of: ";
  }
  blob_append( &cmdNames, zErrPrefix, strlen(zErrPrefix) );
  json_pagedefs_to_string(pCommands, &cmdNames, 1);
  json_set_err(FSL_JSON_E_MISSING_ARGS, "%s",
               blob_str(&cmdNames));
  blob_reset(&cmdNames);
}

/*
** Runs the page in the list "pages" with the name that is next in the
** command path.
*/
void json_page_dispatch_helper(JsonPageDef const * pages, Json *pPay){
  JsonPageDef const * def;
  char const * cmd = json_command_arg(1+g.json.dispatchDepth);
  assert( NULL != pages );
  if( ! cmd ){
    json_dispatch_missing_args_err(pages,
                                   "No subcommand specified. "
                                   "Try one of: ");
    return;
  }
  def = json_handler_for_name( cmd, pages );
  if(!def){
    json_set_err(FSL_JSON_E_UNKNOWN_COMMAND,
                 "Unknown subcommand: %s", cmd);
    return;
  }
  ++g.json.dispatchDepth;
  def->func(pPay);
}


/*
** Impl of /json/rebuild. Requires admin privileges.
*/
static void json_page_rebuild(Json *pPay){
  if( !g.perm.Admin ){
    json_set_err(FSL_JSON_E_DENIED,"Requires 'a' privileges.");
  }else{
  /* Reminder: the db_xxx() ops "should" fail via the fossil core
     error handlers, which will cause a JSON error and exit(). i.e. we
     don't handle the errors here. TODO: confirm that all these db
     routine fail gracefully in JSON mode.

     On large repos (e.g. fossil's) this operation is likely to take
     longer than the client timeout, which will cause it to fail (but
     it's sqlite3, so it'll fail gracefully).
  */
    db_close(1);
    db_open_repository(g.zRepositoryName);
    db_begin_transaction();
    rebuild_db(0, 0, 0);
    db_end_transaction(0);
  }
}

/*
** Impl of /json/g. Requires admin/setup rights.
*/
static void json_page_g(Json *pPay){
  if(!g.perm.Admin || !g.perm.Setup){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'a' or 's' privileges.");
    return;
  }
  json_add_g(pPay, 0);
}

/*
** Mapping of names to JSON pages/commands.  Each name is a subpath of
** /json (in CGI mode) or a subcommand of the json command in CLI mode
*/
static const JsonPageDef JsonPageDefs[] = {
/* please keep alphabetically sorted (case-insensitive)
   for maintenance reasons. */
{"anonymousPassword", json_page_anon_password, 0},
{"artifact", json_page_artifact, 0},
{"branch", json_page_branch,0},
{"cap", json_page_cap, 0},
{"config", json_page_config, 0 },
{"diff", json_page_diff, 0},
{"dir", json_page_dir, 0},
{"finfo", json_page_finfo, 0},
{"g", json_page_g, 0},
{"HAI",json_page_version,0},
{"login",json_page_login,0},
{"logout",json_page_logout,0},
{"query", json_page_query, 0},
{"rebuild",json_page_rebuild,0},
{"report", json_page_report, 0},
{"resultCodes", json_page_resultCodes,0},
{"settings",json_page_settings,0},
{"stat",json_page_stat,0},
{"status", json_page_status, 0},
{"tag", json_page_tag,0},
/*{"ticket", json_page_nyi,0},*/
{"timeline", json_page_timeline,0},
{"user",json_page_user,0},
{"version",json_page_version,0},
{"whoami",json_page_whoami,0},
{"wiki",json_page_wiki,0},
/* Last entry MUST have a NULL name. */
{NULL,NULL,0}
};

/*
** True if the tag "json" of the robot-restrict setting keeps the client
** from using the page pDef. The pages for logging in are exempt, just as
** /login is, because they are the way to show that it is no robot.
*/
static int json_is_robot_restricted(const JsonPageDef *pDef){
  return g.isHTTP
      && g.zLogin==0
      && fossil_strcmp(pDef->name, "login")!=0
      && fossil_strcmp(pDef->name, "anonymousPassword")!=0
      && robot_would_be_restricted("json");
}

/*
** True if Z is not NULL and equal to WANT.
*/
static int json_cmd_eq(const char *z, const char *zWant){
  return z!=0 && fossil_strcmp(z, zWant)==0;
}

/*
** True if this HTTP JSON request would change the repository or the
** login cookie.  Reads stay open.  Login and logout are writes because
** they set or clear a cookie.
*/
static int json_http_is_write(void){
  const char *z1 = json_command_arg(1);
  const char *z2 = json_command_arg(2);
  if( z1==0 ) return 0;
  if( json_cmd_eq(z1,"login") || json_cmd_eq(z1,"logout")
   || json_cmd_eq(z1,"query") || json_cmd_eq(z1,"rebuild") ){
    return 1;
  }
  if( z2==0 ) return 0;
  if( json_cmd_eq(z1,"wiki")
   && (json_cmd_eq(z2,"create") || json_cmd_eq(z2,"save")) ){
    return 1;
  }
  if( json_cmd_eq(z1,"tag")
   && (json_cmd_eq(z2,"add") || json_cmd_eq(z2,"cancel")) ){
    return 1;
  }
  if( json_cmd_eq(z1,"branch")
   && (json_cmd_eq(z2,"create") || json_cmd_eq(z2,"new")) ){
    return 1;
  }
  if( json_cmd_eq(z1,"user") && json_cmd_eq(z2,"save") ) return 1;
  if( json_cmd_eq(z1,"settings") && json_cmd_eq(z2,"set") ) return 1;
  if( json_cmd_eq(z1,"config") && json_cmd_eq(z2,"save") ) return 1;
  return 0;
}

/*
** Internal helper for json_cmd_top() and json_page_top().
**
** Searches JsonPageDefs for a command with the given name. If found,
** it is used to generate and output a JSON response. If not found, it
** generates a JSON-style error response. Returns 0 on success, non-0
** on error. On error it will set g.json's error state.
*/
static int json_dispatch_root_command( char const * zCommand ){
  int rc = 0;
  Json payload;
  Json response;
  JsonPageDef const * pageDef = NULL;
  json_init(&payload);
  pageDef = json_handler_for_name(zCommand,&JsonPageDefs[0]);
  if( ! pageDef ){
    rc = FSL_JSON_E_UNKNOWN_COMMAND;
    json_set_err( rc, "Unknown command: %s", zCommand );
  }else if( pageDef->runMode < 0 /*CLI only*/){
    rc = FSL_JSON_E_WRONG_MODE;
  }else if( (g.isHTTP && (pageDef->runMode < 0 /*CLI only*/))
            ||
            (!g.isHTTP && (pageDef->runMode > 0 /*HTTP only*/))
            ){
    rc = FSL_JSON_E_WRONG_MODE;
  }else if( json_is_robot_restricted(pageDef) ){
    rc = FSL_JSON_E_DENIED;
    json_set_err( rc, "This server requires a login for the JSON API." );
  }else if( g.isHTTP && json_http_is_write() && !cgi_csrf_safe(1) ){
    rc = FSL_JSON_E_DENIED;
    json_set_err( rc, "CSRF validation failure" );
  }
  else{
    rc = 0;
    g.json.dispatchDepth = 1;
    pageDef->func(&payload);
  }
  /* Handlers report API errors with json_set_err() and return.  CLI mode
  ** then exits non-zero, the same way a dispatch-level error does. */
  if( rc==0 && g.json.resultCode ) rc = g.json.resultCode;
  json_create_response(&response, rc, NULL, &payload);
  json_send_response(&response);
  return rc;
}

/*
** WEBPAGE: json
**
** Pages under /json/... must be entered into JsonPageDefs.
** This function dispatches them, and is the HTTP equivalent of
** json_cmd_top().
*/
void json_page_top(void){
  char const * zCommand;
  assert(g.json.isInit && "json_bootstrap_early() was not called!");
  assert(g.json.azCmd && "json_bootstrap_late() was not called!");
  zCommand = json_command_arg(1);
  if(!zCommand || !*zCommand){
    Json response;
    json_dispatch_missing_args_err( JsonPageDefs,
                                    "No command (sub-path) specified."
                                    " Try one of: ");
    json_create_response(&response, 0, NULL, NULL);
    json_send_response(&response);
    return;
  }
  json_dispatch_root_command( zCommand );
}

/*
** This function dispatches json commands and is the CLI equivalent of
** json_page_top().
**
** COMMAND: json
**
** Usage: %fossil json SUBCOMMAND ?OPTIONS?
**
** In CLI mode, the -R REPO common option is supported. Due to limitations
** in the argument dispatching code, any -FLAGS must come after the final
** sub- (or subsub-) command.
**
** The -json-input FILE option can be used to read JSON data and process
** it like the HTTP interface would. For example:
**
**   %fossil json -json-input my.json
**
** The commands include:
**
**   anonymousPassword
**   artifact
**   branch
**   cap
**   config
**   diff
**   dir
**   g
**   login
**   logout
**   query
**   rebuild
**   report
**   resultCodes
**   stat
**   tag
**   timeline
**   user
**   version (alias: HAI)
**   whoami
**   wiki
**
** Run '%fossil json' without any subcommand to see the full list (but be
** aware that some listed might not yet be fully implemented).
**
*/
void json_cmd_top(void){
  char const * cmd = NULL;
  int rc = 0;
  memset( &g.perm, 0xff, sizeof(g.perm) )
    /* In CLI mode fossil does not use permissions
       and they all default to false. We enable them
       here because (A) fossil doesn't use them in local
       mode but (B) having them set gives us one less
       difference in the CLI/CGI/Server-mode JSON
       handling.
    */
    ;
  json_bootstrap_early();
  json_bootstrap_late();
  if( g.json.nCmd<2 ){
    goto usage;
  }
#if 0
  json_warn(FSL_JSON_W_ROW_TO_JSON_FAILED, "Just testing.");
  json_warn(FSL_JSON_W_ROW_TO_JSON_FAILED, "Just testing again.");
#endif
  cmd = json_command_arg(1);
  if( !cmd || !*cmd ){
    goto usage;
  }
  rc = json_dispatch_root_command( cmd );
  if(0 != rc){
    /* FIXME: we need a way of passing this error back
       up to the routine which called this callback.
       e.g. add g.errCode.
    */
    fossil_exit(1);
  }
  return;
  usage:
  {
    Json response;
    json_dispatch_missing_args_err( JsonPageDefs,
                                    "No subcommand specified."
                                    " Try one of: ");
    json_create_response(&response, 0, NULL, NULL);
    json_send_response(&response);
    fossil_exit(1);
  }
}
