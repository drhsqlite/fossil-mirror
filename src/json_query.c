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

#include "config.h"
#include "json_query.h"

#if INTERFACE
#include "json_detail.h"
#endif


/*
** Implementation of the /json/query page.
**
** Requires admin privileges. Intended primarily to assist me in
** coming up with JSON output structures for pending features.
**
** Options/parameters:
**
** sql=string - a SELECT statement
**
** format=string 'a' means each row is an Array of values, 'o'
** (default) creates each row as an Object.
**
** TODO: in CLI mode (only) use -S FILENAME to read the sql
** from a file.
*/
int raw_sql_query_authorizer(void*,int,const char*,const char*,
                             const char*,const char*);

void json_page_query(Json *pPay){
  char const * zSql = NULL;
  char const * zFmt;
  Stmt q = empty_Stmt;
  if( !g.perm.Setup ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 's' privileges.");
    return;
  }

  zSql = json_req_payload_str();
  if( zSql==0 ) zSql = json_find_option_cstr2("sql",NULL,"s",2);

  if(!zSql || !*zSql){
    json_set_err(FSL_JSON_E_MISSING_ARGS,
                 "'sql' (-s) argument is missing.");
    return;
  }

  zFmt = json_find_option_cstr2("format",NULL,"f",3);
  if(!zFmt) zFmt = "o";
  sqlite3_set_authorizer(g.db, raw_sql_query_authorizer, 0);
  db_prepare(&q,"%s", zSql/*safe-for-%s*/);
  if( 0 == sqlite3_column_count( q.pStmt ) ){
      json_set_err(FSL_JSON_E_USAGE,
                   "Input query has no result columns. "
                   "Only SELECT-like queries are supported.");
      db_finalize(&q);
      sqlite3_set_authorizer(g.db, 0, 0);
      return;
  }
  json_open_object(pPay, 0);
  json_add_column_names(pPay, "columns", &q);
  json_open_array(pPay, "rows");
  while( db_step(&q)==SQLITE_ROW ){
    if( zFmt[0]=='a' ){
      json_add_row_array(pPay, 0, &q);
    }else{
      json_add_row(pPay, 0, &q);
    }
  }
  json_close(pPay);
  json_close(pPay);
  db_finalize(&q);
  sqlite3_set_authorizer(g.db, 0, 0);
}
