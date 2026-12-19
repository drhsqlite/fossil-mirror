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
** Number of seconds suggested to clients, via the Retry-After header,
** to wait before retrying a request refused by load_control().
*/
#ifndef FOSSIL_OVERLOAD_RETRY_AFTER
# define FOSSIL_OVERLOAD_RETRY_AFTER 120
#endif

/*
** Replace the current reply with the "server overload" page.  If
** bDetails is true, include the current load average and its limit.
**
** This page is deliberately self-contained: it does not use the skin
** and loads no CSS, Javascript, or images, and it says that it has no
** icon so that browsers do not request /favicon.ico.  It is served
** when the server is already overloaded, so it must not cause any
** follow-up requests.  This is also what allows load_control_robots()
** to refuse /style.css to possible robots.
*/
static void overload_reply(int bDetails){
  cgi_reset_content();
  cgi_set_content_type("text/html");
  @ <!DOCTYPE html>
  @ <html><head><meta charset="UTF-8">
  @ <meta name="viewport" content="width=device-width, initial-scale=1.0">
  @ <link rel="icon" href="data:,">
  @ <title>Server Overload</title>
  @ <style>body{font-family:sans-serif;margin:2em;}</style>
  @ </head><body>
  @ <h1>%h(db_get("project-name","Fossil"))</h1>
  @ <h2>The server load is currently too high.
  @ Please try again later.</h2>
  if( bDetails ){
    @ <p>Current load average: %f(load_average())<br>
    @ Load average limit: %f(atof(db_get("max-loadavg", "0.0")))<br>
    @ URL: %h(g.zBaseURL)%h(P("PATH_INFO"))<br>
    @ Timestamp: %h(db_text("","SELECT datetime()"))Z</p>
  }
  @ </body></html>
}

/*
** WEBPAGE:  test-overload
**
** Generate the response that would normally be shown only when
** service is denied due to an overload condition.  This is for
** testing of the overload warning page.  The test version also
** shows the current load average and its limit.
*/
void overload_page(void){
  overload_reply(1);
}

/*
** Refuse the current request with the overload page.  Does not return.
*/
static void overload_refuse(void){
  overload_reply(0);
  cgi_set_status(503,"Server Overload");
  cgi_printf_header("Retry-After: %d\r\n", FOSSIL_OVERLOAD_RETRY_AFTER);
  cgi_reply();
  exit(0);
}

/*
** A variant of load_control() for the resources which pages exempt
** from load_control(), such as /chat, depend on: /style.css and
** /builtin.  Those resources are themselves exempt from
** load_control() so that such pages keep working while the server is
** overloaded, but they are also requested by crawlers on almost every
** page they visit.  So while the load average is above its limit,
** this serves the overload page to any client which might be a robot,
** that is, which has neither a login (including "anonymous") nor
** passed the robot captcha nor presented an access token.
*/
void load_control_robots(void){
  double mxLoad = atof(db_get("max-loadavg", "0.0"));
  if( mxLoad<=0.0 || mxLoad>=load_average() ) return;
  login_check_credentials_no_robot();
  if( !client_might_be_a_robot() ) return;
  overload_refuse();
}

/*
** Abort the current page request if the load average of the host
** computer is too high. Admin and Setup users are exempt from this
** restriction.
*/
void load_control(void){
  double mxLoad = atof(db_get("max-loadavg", "0.0"));
#if 1
  /* Disable this block only to test load restrictions */
  if( mxLoad<=0.0 || mxLoad>=load_average() ) return;

  /* Do not let login_check_credentials() serve the robot captcha:
  ** anyone who is not an administrator gets the overload page, which
  ** is cheaper. */
  login_check_credentials_no_robot();
  if(g.perm.Admin || g.perm.Setup){
    return;
  }
#endif
  overload_refuse();
}
