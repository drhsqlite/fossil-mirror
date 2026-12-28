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

#include "config.h"
#include "json_report.h"

#if INTERFACE
#include "json_detail.h"
#endif


static void json_report_get(Json *pPay);
static void json_report_list(Json *pPay);
static void json_report_run(Json *pPay);
static void json_report_save(Json *pPay);

/*
** Mapping of /json/report/XXX commands/paths to callbacks.
*/
static const JsonPageDef JsonPageDefs_Report[] = {
{"create", json_page_nyi, 0},
{"get", json_report_get, 0},
{"list", json_report_list, 0},
{"run", json_report_run, 0},
{"save", json_report_save, 0},
/* Last entry MUST have a NULL name. */
{NULL,NULL,0}
};
/*
** Implementation of the /json/report page.
**
**
*/
void json_page_report(Json *pPay){
  if(!g.perm.RdTkt && !g.perm.NewTkt ){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'r' or 'n' permissions.");
    return;
  }
  json_page_dispatch_helper(JsonPageDefs_Report, pPay);
}

/*
** Searches the environment for a "report" parameter
** (CLI: -report/-r #).
**
** If one is not found and argPos is >0 then json_command_arg()
** is checked.
**
** Returns >0 (the report number) on success .
*/
static int json_report_get_number(int argPos){
  int nReport = json_find_option_int("report",NULL,"r",-1);
  if( nReport<=0 && g.json.ePayload==JSON_TYPE_INTEGER ){
    nReport = atoi(g.json.zPayload);
  }
  if( (nReport <= 0) && (argPos>0) ){
    char const * arg = json_command_arg(argPos);
    if(arg && fossil_isdigit(*arg)) {
      nReport = atoi(arg);
    }
  }
  return nReport;
}

static void json_report_get(Json *pPay){
  int nReport;
  Stmt q = empty_Stmt;

  if(!g.perm.TktFmt){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 't' privileges.");
    return;
  }
  nReport = json_report_get_number(3);
  if(nReport <=0){
    json_set_err(FSL_JSON_E_MISSING_ARGS,
                 "Missing or invalid 'report' (-r) parameter.");
    return;
  }

  db_prepare(&q,"SELECT rn AS report,"
             " owner AS owner,"
             " title AS title,"
             /* A Unix time, but a Julian day in the built-in report. */
             " cast(strftime('%%s',mtime,'auto') as int) as timestamp,"
             " cols as columns,"
             " sqlcode as sqlCode"
             " FROM reportfmt"
             " WHERE rn=%d",
             nReport);
  if( SQLITE_ROW != db_step(&q) ){
    db_finalize(&q);
    json_set_err(FSL_JSON_E_RESOURCE_NOT_FOUND,
                 "Report #%d not found.", nReport);
    return;
  }
  json_add_row(pPay, 0, &q);
  db_finalize(&q);
}

/*
** Impl of /json/report/list.
*/
static void json_report_list(Json *pPay){
  Stmt q;
  if(!g.perm.RdTkt){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'r' privileges.");
    return;
  }
  db_prepare(&q, "SELECT"
             " rn AS report,"
             " title as title,"
             " owner as owner"
             " FROM reportfmt"
             " ORDER BY title");
  if( json_add_rows(pPay, 0, &q)==0 ){
    json_set_err(FSL_JSON_E_UNKNOWN,
                 "Quite unexpected: no ticket reports found.");
  }
  db_finalize(&q);
}

/*
** Impl for /json/report/run
**
** Options/arguments:
**
** report=int (CLI: -report # or -r #) is the report number to run.
**
** limit=int (CLI: -limit # or -n #) -n is for compat. with other commands.
**
** format=a|o Specifies result format: a=each row is an array, o=each
** row is an object.  Default=o.
*/
static void json_report_run(Json *pPay){
  int nReport;
  Stmt q = empty_Stmt;
  char const * zFmt;
  char * zTitle = NULL;
  char * zErr = NULL;
  Blob sql = empty_blob;
  int limit = 0;
  int i;

  if(!g.perm.RdTkt){
    json_set_err(FSL_JSON_E_DENIED,
                 "Requires 'r' privileges.");
    return;
  }
  nReport = json_report_get_number(3);
  if(nReport <=0){
    json_set_err(FSL_JSON_E_MISSING_ARGS,
                 "Missing or invalid 'number' (-n) parameter.");
    goto error;
  }
  zFmt = json_find_option_cstr2("format",NULL,"f",3);
  if(!zFmt) zFmt = "o";
  db_prepare(&q,
             "SELECT sqlcode, "
             " title"
             " FROM reportfmt"
             " WHERE rn=%d",
             nReport);
  if(SQLITE_ROW != db_step(&q)){
    json_set_err(FSL_JSON_E_INVALID_ARGS,
                 "Report number %d not found.",
                 nReport);
    db_finalize(&q);
    goto error;
  }

  limit = json_find_option_int("limit",NULL,"n",-1);


  /* Copy over report's SQL...*/
  blob_append(&sql, db_column_text(&q,0), -1);
  zTitle = fossil_strdup(db_column_text(&q,1));
  db_finalize(&q);

  /* As in /rptview.  Stays in force until the last row is read because
  ** sqlite3_step() may re-prepare the statement. */
  report_restrict_sql(&zErr);
  if( SQLITE_OK!=db_prepare_ignore_error(&q, "%s", blob_sql_text(&sql)) ){
    report_unrestrict_sql();
    if( !zErr ){
      /* Not a refusal, but broken SQL: fail as db_prepare() does. */
      fossil_fatal("%s\n%s", sqlite3_errmsg(g.db), blob_str(&sql));
    }
    json_set_err(FSL_JSON_E_DENIED, "%s", zErr);
    db_finalize(&q);
    goto error;
  }

  /** Build the response... */
  json_open_object(pPay, 0);
  json_add_int(pPay, "report", nReport);
  json_add_str(pPay, "title", zTitle);
  if(limit>0){
    json_add_int(pPay, "limit", limit);
  }
  if(g.perm.TktFmt){
    json_add_str(pPay, "sqlcode", blob_str(&sql));
  }
  json_add_column_names(pPay, "columnNames", &q);
  for( i = 0 ; (limit<=0 || i<limit) && SQLITE_ROW==db_step(&q); ++i ){
    if( i==0 ) json_open_array(pPay, "tickets");
    if( 'a'==*zFmt ){
      json_add_row_array(pPay, 0, &q);
    }else{
      json_add_row(pPay, 0, &q);
    }
  }
  report_unrestrict_sql();
  db_finalize(&q);
  if( i>0 ){
    json_close(pPay);
  }else{
    json_add_null(pPay, "tickets");
  }
  json_close(pPay);
  goto end;

error:
  assert(0 != g.json.resultCode);
end:
  blob_reset(&sql);
  fossil_free(zTitle);
  fossil_free(zErr);
}

static void json_report_save(Json *pPay){
}
#endif /* FOSSIL_ENABLE_JSON */
