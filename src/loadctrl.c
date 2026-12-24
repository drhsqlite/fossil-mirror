/*
** Copyright (c) 2014 D. Richard Hipp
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
** This file contains code to check the host load-average and abort
** CPU-intensive operations if the load-average is too high.
*/
#include "config.h"
#include "loadctrl.h"
#include <assert.h>
#ifndef _WIN32
# include <unistd.h>
#endif

/*
** Return the load average for the host processor
*/
double load_average(void){
#if !defined(_WIN32) && !defined(FOSSIL_OMIT_LOAD_AVERAGE)
  double a[3];
  if( getloadavg(a, 3)>0 ){
    return a[0]>=0.000001 ? a[0] : 0.000001;
  }
#endif
  return 0.0;
}

/*
** Return the number of processor cores that are online, or 0 if that
** cannot be determined.
*/
int processor_count(void){
#if !defined(_WIN32) && defined(_SC_NPROCESSORS_ONLN)
  long n = sysconf(_SC_NPROCESSORS_ONLN);
  if( n>0 ) return (int)n;
#endif
  return 0;
}

/*
** COMMAND: test-loadavg
**
** %fossil test-loadavg
**
** Print the load average on the host machine.
*/
void loadavg_test_cmd(void){
  fossil_print("load-average: %f\n", load_average());
}

/*
** Generate the "Server Overload" page.  mxLoad is the load average limit
** that is reported as having been exceeded.  If bInvite is true, then
** logging in would bypass the limit, so invite the user to do that.
*/
static void overload_reply(double mxLoad, int bInvite){
  style_set_current_feature("test");
  style_header("Server Overload");
  @ <h2>The server load is currently too high.</h2>
  if( !bInvite ){
    @ <p>Please try again later.</p>
  }else{
    /* After login, return to the page that was originally requested */
    const char *zPathInfo = PD("PATH_INFO","");
    const char *zQS = PD("QUERY_STRING","");
    char *zGoto;
    int bCanAnon;

    bCanAnon = anon_cookie_lifespan()>0
            && db_exists("SELECT 1 FROM user WHERE login='anonymous'"
                         " AND octet_length(pw)>0 AND octet_length(cap)>0");
    if( zPathInfo[0]=='/' ) zPathInfo++;
    zGoto = mprintf("%s%s%s", zPathInfo, zQS[0] ? "?" : "", zQS);
    @ <p><a href="%R/login?g=%T(zGoto)">Log in</a>
    @ to bypass this restriction.
    if( bCanAnon ){
      @ <a href="%R/login?g=%T(zGoto)&anon=1">Anonymous login</a>
      @ is available if you do not have a user id.
    }
    @ Or try again later.</p>
    fossil_free(zGoto);
  }
  @ <p>Current load average: %f(load_average())<br>
  @ Load average limit: %f(mxLoad)<br>
  @ URL: %h(g.zBaseURL)%h(P("PATH_INFO"))<br>
  @ Timestamp: %h(db_text("","SELECT datetime()"))Z</p>
  style_finish_page();
}

/*
** WEBPAGE:  test-overload
**
** Generate the response that would normally be shown only when
** service is denied due to an overload condition.  This is for
** testing of the overload warning page.
*/
void overload_page(void){
  overload_reply(atof(db_get("max-loadavg", "0.0")), 0);
}

/*
** Return the number of seconds that a client should wait before retrying
** a request that was refused because the load average is greater than mxLoad,
** for use in the Retry-After header.
**
** The delay is proportional to the ratio of the load average to its limit.
** Up to 50% is added at random, so that clients which are refused at the
** same time do not all come back at the same time.  The delay is never more
** than one hour.
*/
static int overload_retry_after(double mxLoad){
  double rDelay = 120.0*load_average()/mxLoad;
  unsigned int x;
  sqlite3_randomness(sizeof(x), &x);
  rDelay *= 1.0 + (x%500)/1000.0;
  return rDelay<3600.0 ? (int)rDelay : 3600;
}

/*
** Refuse the current request because the load average is greater
** than mxLoad, which must be positive.  Invite the user to log in if
** bInvite is true.  This routine does not return.
*/
static void overload_refuse(double mxLoad, int bInvite){
  overload_reply(mxLoad, bInvite);
  cgi_set_status(503,"Server Overload");
  cgi_printf_header("Retry-After: %d\r\n", overload_retry_after(mxLoad));
  cgi_reply();
  exit(0);
}

/*
** Return true if load average rLoad exceeds the limit mxLoad.  A limit
** of zero or less means "no limit".
*/
static int load_exceeds(double rLoad, double mxLoad){
  return mxLoad>0.0 && rLoad>mxLoad;
}

/*
** Abort the current page request if the load average of the host
** computer is too high for the current user:
**
**    max-loadavg       Applies to everyone except users with Admin
**                      or Setup privilege
**
**    nobody-loadavg    Applies only to requests that are not logged in.
**                      Normally less than max-loadavg, so that these
**                      requests are the first to be refused.
**
** Users with Admin or Setup privilege are never restricted.  So that they
** cannot be locked out, the /login page is marked "loadavg-exempt" and
** hence this routine is not called for it.
*/
void load_control(void){
  double rLoad = load_average();
  double mxAll = atof(db_get("max-loadavg", "0.0"));
  double mxNobody = atof(db_get("nobody-loadavg", "0.0"));
  int bAll = load_exceeds(rLoad, mxAll);
  int bNobody = load_exceeds(rLoad, mxNobody);

  if( !bAll && !bNobody ) return;

#ifdef FOSSIL_ENABLE_JSON
  /* Must precede login_check_credentials(), or else a JSON client that
  ** identifies itself using an authToken is mistaken for "nobody". */
  if( g.json.isJsonMode ) json_auth_token();
#endif
  login_check_credentials();
  if( g.perm.Admin || g.perm.Setup ) return;
  if( bAll ) overload_refuse(mxAll, 0);

  /* Only nobody-loadavg is exceeded, so logging in gets past the limit */
  if( g.zLogin==0 ) overload_refuse(mxNobody, 1);
}
