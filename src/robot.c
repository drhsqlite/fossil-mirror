/*
** Copyright (c) 2025 D. Richard Hipp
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
** This file contains code that attempts to prevent robots and
** especially bot-nets from consume excess CPU and bandwidth when
** Fossil is run as a service.
*/
#include "config.h"
#include "robot.h"
#include <assert.h>
#include <time.h>

/*
** The name of the cookie used to demonstrate that the client has been
** tested and is believed to be operated by a human, not by a robot.
*/
#if INTERFACE
#define ROBOT_COOKIE  "fossil-client-ok"
#endif

/*
** Values computed only once and then cached.
*/
static struct RobotCache {
  unsigned int resultCache;  /* 0: unknown.  1: human  2: might-be-robot */
  unsigned int eProof;       /* How KNOWN_NOT_ROBOT was established */
  int cCookie;               /* robot_cookie_kind() result, or -1 */
  const char *zWhy;          /* Why the robot cookie was not accepted */
} robot = { 0, 0, -1, 0 };

/*
** Allowed values for robot.eProof
*/
#define PROOF_NONE       0   /* Not known to be human */
#define PROOF_LOGIN      1   /* Logged in, or a command-line command */
#define PROOF_COOKIE     2   /* Passed the captcha: ROBOT_COOKIE or proof= */
#define PROOF_TOKEN      3   /* An access token, from /tokens */
#define PROOF_EXCEPTION  4   /* URL matches robot-exception */

/*
** Allowed values for robot.resultCache.
**
** The names are slightly misleading.  KNOWN_NOT_ROBOT might be set even
** if the client is a robot, but only if the robot is an approved robot.
** A better name might be "KNOWN_NOT_UNAUTHORIZED_ROBOT", but that is too
** long of a name.
*/
#define KNOWN_NOT_ROBOT  1   /* Approved to consume CPU and bandwidth */
#define MIGHT_BE_ROBOT   2   /* Might be an unapproved robot */

/*
** SETTING: robot-captcha-difficulty    width=10 default=18
**
** The amount of work, in bits, which the robot captcha asks of the
** web browser.  Each additional bit doubles the work.  The default,
** 18, takes a fraction of a second on a desktop computer and perhaps
** a second on a phone.  The captcha asks for [[robot-captcha-escalation]]
** more bits while the load average is above [[robot-restrict-load]] or
** while clients which might be robots are over their
** [[robot-budget-all]] or [[robot-budget-ip]] budget.  The maximum is 32.
**
** The work varies from one solution to the next: about one in twenty
** takes three times the average.  On a site which crawlers visit
** constantly, the budgets are likely to be exceeded most of the time,
** so choose this value for what people will see with the escalation
** added.
*/
/*
** SETTING: robot-captcha-escalation    width=10 default=2
**
** The number of bits added to [[robot-captcha-difficulty]] while robot
** defenses are escalated: while the load average is above
** [[robot-restrict-load]] or clients which might be robots are over
** their [[robot-budget-all]] or [[robot-budget-ip]] budget.  Each bit
** doubles the work, so 2 means four times the work and 4 means sixteen
** times.  0 disables the escalation.
*/
/*
** SETTING: robot-cookie-lifespan       width=10 default=240
**
** The number of minutes for which passing the robot captcha remains
** valid.  The cookie which records it is tied to the client's
** User-Agent and its IPv4 /24 or IPv6 /64 network, and is specific to
** one repository.  See also [[robot-budget-proven]], which limits
** how much a client that has passed the captcha may use.
*/

static int robot_ip_prefix(const char*, char*, int);  /* Forward refs */
static int robot_budget_enabled(void);
static int robot_load_is_high(void);

/*
** Return the name of the cookie which records that the client has
** passed the robot captcha.  It is specific to this repository, so that
** repositories sharing a website, each with their own secret, do not
** overwrite each other's cookies.
*/
const char *robot_cookie_name(void){
  static char *zName = 0;
  if( zName==0 ){
    char *zCode = db_get("project-code", "");
    zName = mprintf("%s-%.16s", ROBOT_COOKIE, zCode);
  }
  return zName;
}

/*
** Return the N-th captcha-secret, the secret also used by the text
** captcha for anonymous logins, in memory obtained from fossil_malloc().
** If there is none and N is 0 and bCreate is true, create one.
** Otherwise return NULL if there is none.
*/
static char *robot_secret(int N, int bCreate){
  char *z = captcha_secret(N);
  if( z==0 && N==0 && bCreate ){
    db_unprotect(PROTECT_CONFIG);
    db_multi_exec(
      "INSERT OR IGNORE INTO config(name,value,mtime)"
      " VALUES('captcha-secret', lower(hex(randomblob(20))), now());"
    );
    db_protect_pop();
    z = captcha_secret(0);
  }
  return z;
}

/*
** Write into zOut, which must have room for 17 bytes, a message
** authentication code for zData which also covers the client's network
** prefix and User-Agent.  Use the N-th captcha-secret, creating the
** current one if bCreate is true.  Return false if there is no such
** secret.
**
** SHA3 is not subject to length-extension, so a plain hash of the
** secret followed by the data is a sound MAC.
*/
static int robot_mac(int N, int bCreate, const char *zData, char *zOut){
  char zPrefix[64];
  char *zSecret = robot_secret(N, bCreate);
  if( zSecret==0 ) return 0;
  robot_ip_prefix(PD("REMOTE_ADDR",""), zPrefix, sizeof(zPrefix));
  sha3sum_init(256);
  sha3sum_step_text(zSecret, -1);
  sha3sum_step_text("\n", 1);
  sha3sum_step_text(zData, -1);
  sha3sum_step_text("\n", 1);
  sha3sum_step_text(zPrefix, -1);
  sha3sum_step_text("\n", 1);
  sha3sum_step_text(PD("HTTP_USER_AGENT",""), -1);
  memcpy(zOut, sha3sum_finish(0), 16);
  zOut[16] = 0;
  fossil_free(zSecret);
  return 1;
}

/*
** Return true if the 16 characters at zMac are the MAC of zData under
** either of the two most recent captcha-secrets.
*/
static int robot_mac_ok(const char *zData, const char *zMac){
  char zExpect[17];
  int N, i, x;
  for(N=0; N<2; N++){
    if( !robot_mac(N, 0, zData, zExpect) ) break;
    for(i=x=0; i<16; i++) x |= zExpect[i] ^ zMac[i];
    if( x==0 ) return 1;
  }
  return 0;
}

/*
** Set the cookie which records that the client has passed the captcha
** (cKind=='p') or presented an access token (cKind=='t').  Its value is
** "EXPIRES.KIND.MAC", where EXPIRES is a unix timestamp.
*/
static void robot_set_cookie(char cKind){
  int nMin = db_get_int("robot-cookie-lifespan", 240);
  sqlite3_int64 iExp;
  char zMac[17];
  char *zData;
  if( nMin<=0 ) nMin = 15;
  iExp = (sqlite3_int64)time(0) + nMin*60;
  zData = mprintf("robot-cookie/%lld/%c", iExp, cKind);
  if( robot_mac(0, 1, zData, zMac) ){
    char *zVal = mprintf("%lld.%c.%s", iExp, cKind, zMac);
    cgi_set_cookie(robot_cookie_name(), zVal, 0, nMin*60);
    fossil_free(zVal);
  }
  fossil_free(zData);
}

/*
** Examine the robot cookie, if there is one.  Return 'p' if it shows
** that the client passed the captcha, 't' if it shows that the client
** presented an access token, or 0 if there is no valid robot cookie.
** This has no side effects other than caching its result.
*/
static int robot_cookie_kind(void){
  const char *z;
  sqlite3_int64 iExp = 0;
  int i, cKind;
  char *zData;

  if( robot.cCookie>=0 ) return robot.cCookie;
  robot.cCookie = 0;
  z = P(robot_cookie_name());
  if( z==0 ){ robot.zWhy = "no-cookie"; return 0; }
  if( cgi_is_qp(robot_cookie_name()) ){ robot.zWhy = "query-param"; return 0; }
  robot.zWhy = "malformed";
  for(i=0; fossil_isdigit(z[i]) && i<12; i++) iExp = iExp*10 + z[i]-'0';
  if( i==0 || z[i]!='.' ) return 0;
  cKind = z[i+1];
  if( (cKind!='p' && cKind!='t') || z[i+2]!='.' ) return 0;
  z += i+3;
  if( strlen(z)!=16 || !validate16(z, 16) ) return 0;
  if( iExp < (sqlite3_int64)time(0) ){ robot.zWhy = "expired"; return 0; }
  zData = mprintf("robot-cookie/%lld/%c", iExp, cKind);
  if( robot_mac_ok(zData, z) ){
    robot.cCookie = cKind;
    robot.zWhy = 0;
  }else{
    /* Different User-Agent or network than when it was issued, or the
    ** captcha-secret has changed twice since. */
    robot.zWhy = "mac-mismatch";
  }
  fossil_free(zData);
  return robot.cCookie;
}

/*
** Return the number of bits of work the captcha should ask for.
*/
static int robot_difficulty(void){
  int d = db_get_int("robot-captcha-difficulty", 18);
  if( robot_load_is_high()
   || (robot_budget_enabled() && robot_budget_exceeded(0))
  ){
    d += db_get_int("robot-captcha-escalation", 2);
  }
  if( d<0 ) d = 0;
  if( d>32 ) d = 32;
  return d;
}

/*
** Return a captcha challenge, in memory from fossil_malloc(), for the
** current hour and the given difficulty: "HOUR.D.MAC", where HOUR is
** hexadecimal.  The browser must find a decimal NONCE such that
** the SHA1 hash of "HOUR.D.MAC.NONCE" begins with D zero bits.
*/
static char *robot_challenge(int d){
  unsigned int iHour = (unsigned int)(time(0)/3600);
  char zMac[17];
  char *zData = mprintf("robot-pow/%x/%d", iHour, d);
  char *zRes = 0;
  if( robot_mac(0, 1, zData, zMac) ){
    zRes = mprintf("%x.%d.%s", iHour, d, zMac);
  }
  fossil_free(zData);
  return zRes;
}

/*
** Return true if zProof is a solved challenge, "HOUR.D.MAC.NONCE",
** issued to this client in the current or previous hour.
*/
static int robot_proof_is_valid(const char *zProof){
  unsigned int iHour = 0, iNow = (unsigned int)(time(0)/3600);
  unsigned int h0 = 0;
  int d = 0, i, n;
  const char *z = zProof;
  const char *zMac;
  char *zData;
  int ok;

  for(n=0; fossil_isXdigit(*z) && n<8; n++, z++){
    iHour = iHour*16 + (*z<='9' ? *z-'0' : (*z|0x20)-'a'+10);
  }
  if( n==0 || *z!='.' ) return 0;
  z++;
  for(n=0; fossil_isdigit(*z) && n<2; n++, z++) d = d*10 + *z-'0';
  if( n==0 || *z!='.' || d>32 ) return 0;
  z++;
  zMac = z;
  if( !validate16(zMac, 16) || zMac[16]!='.' ) return 0;
  z += 17;
  for(n=0; fossil_isdigit(z[n]); n++){}
  if( n==0 || n>12 || z[n]!=0 ) return 0;
  if( iHour!=iNow && iHour+1!=iNow ) return 0;
  zData = mprintf("robot-pow/%x/%d", iHour, d);
  ok = robot_mac_ok(zData, zMac);
  fossil_free(zData);
  if( !ok ) return 0;
  if( d==0 ) return 1;
  sha1sum_step_text(zProof, -1);
  z = sha1sum_finish(0);
  for(i=0; i<8; i++){
    h0 = h0*16 + (z[i]<='9' ? z[i]-'0' : z[i]-'a'+10);
  }
  return (h0 >> (32-d))==0;
}

/*
** Remember that the client is human, as evidenced by the presence of
** the robot cookie or a solved captcha.  Enable hyperlinks if
** auto-hyperlink is turned on.
*/
static void remember_is_human(void){
  robot.resultCache = KNOWN_NOT_ROBOT;
  robot.eProof = PROOF_COOKIE;
  if( g.perm.Hyperlink==0 ){
    int autoLink = db_get_int("auto-hyperlink",1);
    if( autoLink==1 ){
      g.jsHref = 1;
      g.perm.Hyperlink = 1;
    }else if( autoLink==2 ){
      g.perm.Hyperlink = 1;
    }
  }    
}

/*
** Return true if the HTTP client has not demonstrated that it is
** human interactive.  Return false is the HTTP client might be
** a non-interactive robot.
**
** For this routine, any of the following is considered proof that
** the HTTP client is not a robot:
**
**   1.   There is a valid login, including "anonymous".  User "nobody"
**        is not a valid login, but every other user is.
**
**   2.   There exists a valid robot cookie (see robot_cookie_name()),
**        set when the client passed the captcha or presented a token.
**
**   3.   There exists a proof=VALUE query parameter where VALUE is
**        a solved captcha challenge (see robot_challenge()).
**
**   4.   There exists a valid token=VALUE query parameter.
**
** After being run once, this routine caches its findings and
** returns very quickly on subsequent invocations.
*/
int client_might_be_a_robot(void){
  const char *z;

  /* Only do this computation once, then cache the results for future
  ** use */
  if( robot.resultCache ){
    return robot.resultCache==MIGHT_BE_ROBOT;
  }

  /* A command run from the command line has no web client. */
  if( !g.isHTTP ){
    robot.resultCache = KNOWN_NOT_ROBOT;
    robot.eProof = PROOF_LOGIN;
    return 0;
  }

  /* Condition 1:  Is there a valid login?
  */
  if( g.userUid==0 ){
    login_check_credentials();
  }
  if( g.zLogin!=0 ){
    robot.resultCache = KNOWN_NOT_ROBOT;
    robot.eProof = PROOF_LOGIN;
    return 0;
  }

  /* Condition 2:  If there is already a proof-of-work cookie
  ** with a correct value, then the user agent has been authenticated.
  */
  switch( robot_cookie_kind() ){
    case 'p':
      remember_is_human();
      return 0;
    case 't':
      robot.resultCache = KNOWN_NOT_ROBOT;
      robot.eProof = PROOF_TOKEN;
      return 0;
  }

  /* Condition 3:  There is a "proof=VALUE" query parameter with a
  ** solved captcha challenge.  If this is the case, also set the robot
  ** cookie so that future requests will hit condition 2 above.
  */
  z = P("proof");
  if( z ){
    if( robot_proof_is_valid(z) ){
      robot_set_cookie('p');
      remember_is_human();
      return 0;
    }
    cgi_tag_query_parameter("proof");
  }

  /* Condition 4:  If there is a "token=VALUE" query parameter with a
  ** valid VALUE argument, then assume that the request is coming from
  ** either an interactive human session, or an authorized robot that we
  ** want to treat as human.  Allow it through and also set the robot cookie.
  */
  z = P("token");
  if( z!=0 ){
    if( db_exists("SELECT 1 FROM config"
                  " WHERE name='token-%q'"
                  "   AND json_valid(value,6)"
                  "   AND value->>'user' IS NOT NULL", z)
    ){
      robot_set_cookie('t');
      robot.resultCache = KNOWN_NOT_ROBOT;
      robot.eProof = PROOF_TOKEN;
      return 0;                /* There is a valid token= query parameter */
    }
    cgi_tag_query_parameter("token");
  }

  /* We have no proof that the request is coming from an interactive
  ** human session, so assume the request comes from a robot.
  */
  robot.resultCache = MIGHT_BE_ROBOT;
  return 1;
}

/*
** The captcha solver, run by the browser: find the smallest NONCE>=n,
** trying at most lim values, such that the SHA1 hash of c+"."+NONCE
** begins with d zero bits.  Return -1 if there is none.  This is a
** minimal SHA1 which handles only messages shorter than 56 bytes, which
** a challenge and nonce always are.  It is tested against the C
** implementation by the /test-robotck page.
*/
static const char zRobotPowJs[] =
@ function robotPow(c,d,n,lim){
@ var w=new Int32Array(80),p=c+".",L,i,s,a,b,e,f,g,t;
@ for(;lim>0;lim-=1,n++){
@ s=p+n;L=s.length;
@ for(i=0;i<16;i++)w[i]=0;
@ for(i=0;i<L;i++)w[i>>2]|=s.charCodeAt(i)<<(24-8*(i&3));
@ w[L>>2]|=0x80<<(24-8*(L&3));w[15]=L*8;
@ for(i=16;i<80;i++){t=w[i-3]^w[i-8]^w[i-14]^w[i-16];w[i]=(t<<1)|(t>>>31);}
@ a=0x67452301;b=0xefcdab89|0;e=0x98badcfe|0;f=0x10325476;g=0xc3d2e1f0|0;
@ for(i=0;i<80;i++){
@ if(i<20)t=((b&e)|(~b&f))+0x5a827999;
@ else if(i<40)t=(b^e^f)+0x6ed9eba1;
@ else if(i<60)t=((b&e)|(b&f)|(e&f))+0x8f1bbcdc;
@ else t=(b^e^f)+0xca62c1d6;
@ t=(((a<<5)|(a>>>27))+t+g+w[i])|0;
@ g=f;f=e;e=(b<<30)|(b>>>2);b=a;a=t;
@ }
@ if(d===0||(((a+0x67452301)>>>0)>>>(32-d))===0)return n;
@ }
@ return -1;
@ }
;

/*
** Rewrite the current page with the robot captcha: a page which has
** the web browser solve a proof-of-work challenge (see
** robot_challenge()) and then reload the page with the solution in
** the proof= query parameter.  Passing it sets the robot cookie.
**
** The page is self-contained, like the overload page: it uses no skin
** and requests no stylesheet or icon, so that showing it costs a
** single request.
*/
static void ask_for_proof_that_client_is_not_robot(void){
  int d = robot_difficulty();
  char *zChal = robot_challenge(d);
  char *zCsp;

  cgi_reset_content();
  cgi_set_content_type("text/html");
  zCsp = style_csp(1);
  fossil_free(zCsp);
  {
    /* Say why the client was not accepted, to help diagnose captchas
    ** which appear when they should not.  It reveals nothing that the
    ** client could not work out for itself. */
    char zPrefix[64];
    robot_cookie_kind();
    robot_ip_prefix(PD("REMOTE_ADDR",""), zPrefix, sizeof(zPrefix));
    cgi_printf_header("X-Fossil-Robot-Check: %s; net=%s\r\n",
        robot.zWhy ? robot.zWhy :
          (robot_load_is_high() || robot_budget_exceeded(0))
            ? "escalated" : "accepted", zPrefix);
  }
  @ <!DOCTYPE html>
  @ <html><head><meta charset="UTF-8">
  @ <meta name="viewport" content="width=device-width, initial-scale=1.0">
  @ <meta name="robots" content="noindex,nofollow">
  @ <link rel="icon" href="data:,">
  @ <title>Browser Verification</title>
  @ <style>body{font-family:sans-serif;margin:2em;}</style>
  @ </head><body>
  @ <h1>%h(db_get("project-name","Fossil"))</h1>
  @ <p id="x1">Checking your browser<span id="x2"></span></p>
  @ <noscript><p>This check needs Javascript.  You can also
  @ <a href="%R/login">log in</a>, as "anonymous" if you have no
  @ account, instead.</p></noscript>
  if( g.perm.Clone ){
    @ <p><small>Automated agents: please clone this repository with
    @ <tt>fossil clone %h(g.zBaseURL)</tt> instead of crawling it.
    @ </small></p>
  }
  @ <form method="GET" id="x6">
  if( g.zExtra && g.zExtra[0] ) cgi_tag_query_parameter("name");
  cgi_query_parameters_to_hidden();
  @ <input id="x4" type="hidden" name="proof" value="">
  @ </form>
  @ <script nonce='%s(style_nonce())'>
  cgi_append_content(zRobotPowJs, -1);
  @ (function(){
  @ var c="%s(zChal ? zChal : "")",d=%d(d),n=0,k=0;
  @ function step(){
  @ var r=robotPow(c,d,n,20000);
  @ if(r<0){
  @ n+=20000;
  @ if(++k>=25){k=0;document.getElementById("x2").textContent+=".";}
  @ setTimeout(step,0);
  @ }else{
  @ document.getElementById("x4").value=c+"."+r;
  @ document.getElementById("x6").submit();
  @ }
  @ }
  @ if(c)setTimeout(step,0);
  @ })();
  /* Make the back and forward buttons start the check over rather than
  ** show a stale copy of this page. More information:
  ** <https://stackoverflow.com/a/43043658>. */
  @ window.addEventListener('pageshow',function(e){if(e.persisted)\
  @ window.location.reload();});
  @ </script>
  @ </body></html>
  fossil_free(zChal);
}

/*
** SETTING: robot-restrict                width=40 block-text
** The VALUE of this setting is a list of GLOB patterns that match
** pages for which complex HTTP requests from unauthenticated clients
** should be disallowed.  "Unauthenticated" means the user is "nobody".
** The recommended value for this setting is:
**
**   timelineX,diff,annotate,fileage,file,finfo,reports,tree,hexdump,download
**
** Usually the tag should exactly match the page name.  The "diff" tag
** covers all diffing pages such as /vdiff, /fdiff, and /vpatch.  The
** "annotate" tag also covers /blame and /praise.  "zip" also covers
** /tarball and /sqlar.  If a tag has an "X" character appended then it
** only applies if query parameters are such that the page is particularly
** difficult to compute.  Useful "X" tags include "timelineX" and "zipX".
** The "ext" tag matches all extension, but a tag of the form "ext/PATH"
** only matches the extension at PATH.
**
** See the [[robot-zip-leaf]] and [[robot-zip-tag]] settings
** for additional controls associated with the "zipX" restriction.
**
** Change this setting "off" to disable all robot restrictions.
*/
/*
** SETTING: robot-exception              width=40 block-text
**
** The value of this setting should be a regular expression.
** If it matches the REQUEST_URI without the SCRIPT_NAME prefix
** matches this regular expression, then the request is an exception
** to anti-robot defenses and should be allowed through.  For
** example, to allow robots to download tarballs or ZIP archives
** for named versions and releases, you could use an expression like
** this:
**
**     ^/tarball/(version-[0-9.]+|release)/
**
** This setting can hold multiple regular expressions, one
** regular expression per line.  The input URL is exempted from
** anti-robot defenses if any of the multiple regular expressions
** matches.
*/
/*
** SETTING: robot-zip-leaf               boolean
**
** If this setting is true, the robots are allowed to download tarballs,
** ZIP-archives, and SQL-archives even though "zipX" is found in
** the [[robot-restrict]] setting as long as the specific check-in being
** downloaded is a leaf check-in.
*/
/*
** SETTING: robot-zip-tag                width=40 block-text
**
** If this setting is a list of GLOB patterns matching tags,
** then robots are allowed to download tarballs, ZIP-archives, and
** SQL-archives even though "zipX" appears in [[robot-restrict]], as long as
** the specific check-in being downloaded has a tags that matches
** the GLOB list of this setting.  Recommended value:  
** "release,robot-access".
*/

/*
** SETTING: robot-restrict-load          width=25 default=0.0
**
** If this setting is greater than zero and the load average of the
** host is above it, then the [[robot-restrict]] setting is treated as
** if it were "*": clients which might be robots are given the captcha
** for every page other than /login and sync requests.  Clients which
** have already passed the captcha, or are logged in, are unaffected.
** This lets crawlers walk the site when the host has capacity to
** spare, but makes every crawler IP address pay for a captcha when
** it does not.
**
** Set this lower than [[max-loadavg]], which refuses all pages to
** everyone but administrators.  "0.0" disables this feature.  It has
** no effect if robot-restrict is "off".  This only works on unix.
*/

/*
** Return the default restriction GLOB
*/
const char *robot_restrict_default(void){
  /* NOTE: The default value is also mentioned in the online help screen of
  ** the "robot-restrict" setting, and in the www/antibot.wiki document. */
  return "timelineX,diff,annotate,fileage,file,finfo,reports,"
         "tree,hexdump,download";
}

/*
** Return true if robot-restrict-load is set and the load average is
** above it.
*/
static int robot_load_is_high(void){
  static int bLoadHigh = -1;
  if( bLoadHigh<0 ){
    double mxLoad = atof(db_get("robot-restrict-load","0.0"));
    bLoadHigh = mxLoad>0.0 && load_average()>mxLoad;
  }
  return bLoadHigh;
}

/*
** Return true if zTag matches one of the tags in the robot-restrict
** setting, or if robot defenses are escalated, which makes every tag
** match: see robot-restrict-load and robot-budget-all.
**
** A zTag of "*" matches anything.
*/
static int robot_restrict_has_tag(const char *zTag){
  static const char *zGlob = 0;
  if( zGlob==0 ){
    zGlob = db_get("robot-restrict",robot_restrict_default());
    if( zGlob==0 ) zGlob = "";
  }
  if( zGlob[0]==0 || fossil_strcmp(zGlob, "off")==0 ){
    return 0;
  }
  if( zTag==0 || (zTag[0]=='*' && zTag[1]==0) ){
    return 1;
  }
  if( robot_load_is_high() ){
    return 1;   /* Behave as if robot-restrict were "*" */
  }
  if( glob_multi_match(zGlob,zTag) ){
    return 1;
  }
  if( robot_budget_enabled()
   && client_might_be_a_robot()
   && robot_budget_exceeded(0)
  ){
    return 1;   /* Over budget: behave as if robot-restrict were "*" */
  }
  return 0;
}

/*
** Check the request URI to see if it matches one of the URI
** exceptions listed in the robot-exception setting.  Return true
** if it does.  Return false if it does not.
**
** For the purposes of this routine, the "request URI" means
** the REQUEST_URI value with the SCRIPT_NAME prefix removed and
** with QUERY_STRING appended with a "?" separator if QUERY_STRING
** is not empty.
**
** If the robot-exception setting does not exist or is an empty
** string, then return false.
*/
int robot_exception(void){
  const char *zRE = db_get("robot-exception",0);
  const char *zQS;    /* QUERY_STRING */
  const char *zURI;   /* REQUEST_URI */
  const char *zSN;    /* SCRIPT_NAME */
  const char *zNL;    /* Next newline character */
  char *zRequest;     /* REQUEST_URL w/o SCRIPT_NAME prefix + QUERY_STRING */
  int nRequest;       /* Length of zRequest in bytes */
  size_t nURI, nSN;   /* Length of zURI and zSN */
  int bMatch = 0;     /* True if there is a match */

  if( zRE==0 ) return 0;
  if( zRE[0]==0 ) return 0;
  zURI = PD("REQUEST_URI","");
  nURI = strlen(zURI);
  zSN = PD("SCRIPT_NAME","");
  nSN = strlen(zSN);
  if( nSN<=nURI ) zURI += nSN;
  zQS = P("QUERY_STRING");
  if( zQS && zQS[0] ){
    zRequest = mprintf("%s?%s", zURI, zQS);
  }else{
    zRequest = fossil_strdup(zURI);
  }
  nRequest = (int)strlen(zRequest);
  while( zRE[0] && bMatch==0 ){
    char *z;
    const char *zErr;
    size_t n;
    ReCompiled *pRe;
    zNL = strchr(zRE,'\n');
    if( zNL ){
      n = (size_t)(zNL - zRE)+1;
      while( zNL>zRE && fossil_isspace(zNL[0]) ) zNL--;
      if( zNL==zRE ){
        zRE += n;
        continue;
      }
    }else{
      n = strlen(zRE);
    }
    z = mprintf("%.*s", (int)(zNL - zRE)+1, zRE);
    zRE += n;
    zErr = fossil_re_compile(&pRe, z, 0);
    if( zErr ){
      fossil_warning("robot-exception error \"%s\" in expression \"%s\"\n",
                     zErr, z);
      fossil_free(z);
      continue;
    }
    fossil_free(z);
    bMatch = re_match(pRe, (const unsigned char*)zRequest, nRequest);
    re_free(pRe);
  }
  fossil_free(zRequest);
  return bMatch;
}

/*
** Return true if one or more of the conditions below are true.
** Return false if all of the following are false:
**
**   *  The zTag is on the robot-restrict list and there exists
**      some tags that do not match robot-restrict or else zTag is
**      neither "/" or "xfer" or "login".  
**      
**         The complication of the previous rule (everything after the
**         first "and") prevents a robot-restrict setting that contains
**         "*" from trying to bring up a robot-captcha for a "sync"
**         operation (the "/" or "xfer" page) or for the "login" page.
**
**   *  The client that submitted the HTTP request might be
**      a robot
**
**   *  The Request URI does not match any of the exceptions
**      in the robot-exception setting.
**
** In other words, return true if a call to robot_restrict() would
** return true and false if a call to robot_restrict() would return
** false.
**
** The difference between this routine an robot_restrict() is that
** this routine does not generate a proof-of-work captcha.  This
** routine does not change the HTTP reply in any way.  It simply
** returns true or false.
*/
int robot_would_be_restricted(const char *zTag){
  if( robot.resultCache==KNOWN_NOT_ROBOT ) return 0;
  if( !robot_restrict_has_tag(zTag) ) return 0;
  if( !client_might_be_a_robot() ) return 0;
  if( robot_exception() ){
    robot.resultCache = KNOWN_NOT_ROBOT;
    robot.eProof = PROOF_EXCEPTION;
    return 0;
  }
  if( robot_restrict_has_tag("-not-a-real-tag-")
   && (strcmp(zTag,"login")==0 || strcmp(zTag,"xfer")==0 || zTag[0]=='/')
  ){
    return 0;
  }
  return 1;
}

/*
** Check to see if the page named in the argument is on the
** robot-restrict list.  If it is on the list and if the user
** is might be a robot, then bring up a captcha to test to make
** sure that client is not a robot.
**
** This routine returns true if a captcha was rendered and if subsequent
** page generation should be aborted.  It returns false if the page
** should not be restricted and should be rendered normally.
*/
int robot_restrict(const char *zTag){
  if( robot_would_be_restricted(zTag) ){
    /* Generate the proof-of-work captcha */
    ask_for_proof_that_client_is_not_robot();
    return 1;
  }else if( !client_might_be_a_robot()
         && robot.eProof==PROOF_COOKIE
         && robot_budget_exceeded(1)
  ){
    /* Passed the captcha but has used up its budget */
    robot_budget_refuse();
    return 1;
  }else{
    return 0;
  }
}

/*
** Check to see if a robot is allowed to download a tarball, ZIP archive,
** or SQL Archive for a particular check-in identified by the "rid" 
** argument.  Return true to block the download.  Return false to
** continue.  Prior to returning true, a captcha is presented to the user.
** No output is generated when returning false.
**
** The rules:
**
** (1) If "zipX" is missing from the robot-restrict setting, then robots
**     are allowed to download any archive.  None of the remaining rules
**     below are consulted unless "zipX" is on the robot-restrict setting.
**
** (2) If the request URI matches the robot-exception setting, then
**     the download is allowed.  This is checked here because the
**     usual check, in robot_would_be_restricted(), is only reached
**     when the page name itself is on the robot-restrict list, which
**     is not the case when only "zipX" is.
**
** (3) If the robot-zip-leaf setting is true, then robots are allowed
**     to download archives for any leaf check-in.  This allows URL like
**     /tarball/trunk/archive.tar.gz to work since branch labels like "trunk"
**     always resolve to a leaf.
**
** (4) If the robot-zip-tag setting is a comma-separated tags, then any
**     check-in that contains one of the tags on that list is allowed to
**     be downloaded.  This allows check-ins with tags like "release" or
**     "robot-access" to be downloaded by robots.
*/
int robot_restrict_zip(int rid){
  const char *zTag;
  if( !robot_restrict_has_tag("zipX") || !client_might_be_a_robot() ){
    return 0;        /* Rule (1) */
  }

  if( robot_exception() ){
    robot.resultCache = KNOWN_NOT_ROBOT;
    robot.eProof = PROOF_EXCEPTION;
    return 0;        /* Rule (2) */
  }

  if( db_get_boolean("robot-zip-leaf",0) && is_a_leaf(rid) ){
    return 0;        /* Rule (3) */
  }

  zTag = db_get("robot-zip-tag",0);
  if( zTag && zTag[0] && fossil_strcmp(zTag,"off")!=0 ){
    int ok = 0;
    Stmt q;
    db_prepare(&q,
      "SELECT substr(tagname,5) FROM tagxref, tag"
      " WHERE tagxref.rid=%d"
      "   AND tag.tagid=tagxref.tagid"
      "   AND tagxref.tagtype=1"
      "   AND tag.tagname GLOB 'sym-*'",
      rid
    );
    while( !ok && db_step(&q)==SQLITE_ROW ){
      if( glob_multi_match(zTag, db_column_text(&q,0)) ) ok = 1;
    }
    db_finalize(&q);
    if( ok ) return 0; /* Rule (4) */
  }

  /* Generate the proof-of-work captcha */
  ask_for_proof_that_client_is_not_robot();
  return 1;
}

/*****************************************************************************
** CPU budgets for clients which might be robots.
**
** Each request from a client which is not logged in is charged with
** the CPU time it used, after the reply has been sent, in a database
** separate from the repository, named like the repository but with a
** ".budget" suffix in place of ".fossil", unless robot_budget_dbname()
** finds the name of a database shared by several repositories.
** Clients which exceed
** their budget are made to pass the captcha on every page, or, if
** they have already passed it, refused with a "429 Too Many Requests"
** reply.
**
** Budgets are measured as a fraction of one CPU core.  A budget of
** 0.1 allows a client to use, on average, 6 CPU-seconds per minute.
** A key may run up to robot-budget-burst seconds of use at its
** budgeted rate ahead of that average before it is over budget.
**
** Each key in the database has a single number, tfree: the time at
** which its debt will have been paid off.  A request which uses C
** CPU-seconds, charged against a budget of R, moves tfree to
** max(tfree,now)+C/R.  The key is over budget if tfree is more than
** robot-budget-burst seconds in the future.  So checking a budget
** needs only a read of the database, and does not need the rate.
**
** Keys:
**
**    "*"           All clients which might be robots, collectively.
**                  The budget is the robot-budget-all setting.
**
**    "i:PREFIX"    Clients which might be robots, from the IPv4 /24 or
**                  IPv6 /64 network PREFIX.  The budget is the
**                  robot-budget-ip setting.
**
**    "p:ADDRESS"   Clients which have passed the captcha, from the
**                  IPv4 address ADDRESS or the IPv6 /64 network
**                  ADDRESS.  The budget is robot-budget-proven.
**
**    "n:PREFIX"    Clients which have passed the captcha, from the
**                  IPv4 /24 network PREFIX.  The budget is
**                  ROBOT_BUDGET_NET_MULTIPLE times robot-budget-proven.
**
**    "p*"          All clients which have passed the captcha,
**                  collectively.  The budget is robot-budget-proven-all.
**
** Logged-in users, including "anonymous", clients with an access
** token, requests which match robot-exception, and sync and clone
** requests are not charged.
**
** The database is created when it is first needed, if any of the
** budgets is non-zero.  If it cannot be created or written, for
** example because the web server cannot write to the directory which
** holds the repository, budgets are not enforced.
*/

/*
** SETTING: robot-budget-all             width=10 default=0
**
** The share of one CPU core which clients that might be robots may
** use, all together.  Clients which "might be robots" are those which
** are not logged in, not even as "anonymous", and have not passed the
** robot captcha.  When they exceed this budget, every one of them
** must pass the captcha to see any page other than /login, as if
** [[robot-restrict]] were "*".  "0" disables this budget.
**
** The captcha itself costs CPU time, so set this well above the cost
** of serving captchas to the usual traffic from such clients, or the
** captcha will be required all the time.
*/
/*
** SETTING: robot-budget-ip              width=10 default=0
**
** The share of one CPU core which clients that might be robots may
** use from any one IPv4 /24 or IPv6 /64 network.  A network which
** exceeds this budget must pass the captcha to see any page other
** than /login, as if [[robot-restrict]] were "*".  "0" disables this
** budget.  See also [[robot-budget-all]].
*/
/*
** SETTING: robot-budget-proven          width=10 default=0
**
** The share of one CPU core which a client that is not logged in, but
** has passed the robot captcha, may use from any one IPv4 address or
** IPv6 /64 network.  Requests beyond that are refused with "429 Too
** Many Requests" until the client has slowed down.  "0" disables this
** budget.
**
** Passing the captcha is valid for a whole IPv4 /24 network, so the
** clients of each /24 network together also get four times this
** budget.  A crawler on one address is limited by its own budget and
** leaves its neighbors alone, while one which moves from address to
** address within its network is limited by the network's budget.
** See also [[robot-budget-all]].
*/

/*
** SETTING: robot-budget-proven-all      width=10 default=0
**
** The share of one CPU core which all clients that are not logged in,
** but have passed the robot captcha, may use together.  When they
** exceed it, all of them are refused with "429 Too Many Requests"
** until their use drops.  Crawlers which solve the captcha from many
** IP addresses each get a separate [[robot-budget-proven]] budget,
** and this is the limit on their sum.  Logged-in users, including
** "anonymous", are not affected, so people who are refused can still
** log in.  "0" disables this budget.  See also [[robot-budget-all]].
*/

/*
** SETTING: robot-budget-burst            width=10 default=60
**
** How far ahead of its budget a client may run, in seconds of use at
** the budgeted rate.  With [[robot-budget-ip]] at 0.05 and a burst of
** 60, a network may use 3 CPU-seconds all at once before it is over
** budget, then 0.05 CPU-seconds per second on average.  It applies to
** all of the robot-budget-* budgets.  Larger values tolerate brief
** bursts of activity, such as a person opening many pages at once,
** but let a crawler use more before it is stopped.  Values below 1
** are treated as 1.  See also [[robot-budget-all]].
*/

/*
** The budget of the clients of an IPv4 /24 network which have passed
** the captcha, as a multiple of robot-budget-proven.
*/
#define ROBOT_BUDGET_NET_MULTIPLE 4.0

/*
** Keys whose debt was paid off this many seconds ago are deleted.
*/
#define ROBOT_BUDGET_KEEP 600.0

/*
** State of the budget mechanism for the current process.
*/
static struct RobotBudget {
  int eState;          /* 0: not yet known.  1: disabled.  2: enabled */
  int bOpenFailed;     /* True if the database could not be opened */
  sqlite3 *db;         /* The budget database, or NULL */
  double rAll;         /* robot-budget-all */
  double rIp;          /* robot-budget-ip */
  double rProven;      /* robot-budget-proven */
  double rProvenAll;   /* robot-budget-proven-all */
  double rBurst;       /* robot-budget-burst */
  int bRefused;        /* This request was refused by robot_budget_refuse() */
  int bShared;         /* The database was named by setting or option */
  double tfree[2];     /* Cached results of robot_budget_tfree() */
  int bHaveTfree[2];   /* True if tfree[] is valid */
} budget;

/*
** SETTING: robot-budget-db               width=40 sensitive
**
** The name of the SQLite database in which the robot CPU budgets are
** kept.  Several repositories which name the same database share
** their budgets: a client's use of all of them is charged together,
** and the robot-budget-all budget applies to the whole server.  A
** relative name is relative to the directory of the repository.  The
** web server must be able to create and write the database, and its
** "-wal" and "-shm" files, in that directory.  The repositories should
** use the same budget settings, since each request is charged against
** the budgets of the repository which served it.
**
** If this is empty, the database is named by the "budget-db:" line of
** the CGI script or the --budget-db option of the "fossil server" or
** "fossil http" command which serves the repository.  If there is
** neither, it is a file next to the repository with the same name and
** a ".budget" suffix in place of ".fossil".
*/

/*
** Return the name of the budget database, in memory obtained from
** fossil_malloc(), or NULL if there is no repository.  See the
** robot-budget-db setting for how the name is chosen.
*/
static char *robot_budget_dbname(void){
  int i, n;
  char *zDb;
  if( g.zRepositoryName==0 ) return 0;
  zDb = db_get("robot-budget-db", 0);
  if( zDb && zDb[0] ){
    char *zDir;
    budget.bShared = 1;
    if( file_is_absolute_path(zDb) ) return zDb;
    zDir = file_dirname(g.zRepositoryName);
    if( zDir ){
      char *z = mprintf("%s/%s", zDir, zDb);
      fossil_free(zDir);
      fossil_free(zDb);
      return z;
    }
    return zDb;
  }
  fossil_free(zDb);
  if( g.zBudgetDb && g.zBudgetDb[0] ){
    budget.bShared = 1;
    return fossil_strdup(g.zBudgetDb);
  }
  n = (int)strlen(g.zRepositoryName);
  for(i=n-1; i>=0; i--){
    if( g.zRepositoryName[i]=='/' ){ i = n; break; }
    if( g.zRepositoryName[i]=='.' ) break;
  }
  if( i<0 ) i = n;
  return mprintf("%.*s.budget", i, g.zRepositoryName);
}

/*
** Return true if any budget is enabled for this repository.
*/
static int robot_budget_enabled(void){
  if( budget.eState==0 ){
    budget.eState = 1;
    if( g.isHTTP && g.repositoryOpen ){
      budget.rAll = atof(db_get("robot-budget-all","0"));
      budget.rIp = atof(db_get("robot-budget-ip","0"));
      budget.rProven = atof(db_get("robot-budget-proven","0"));
      budget.rProvenAll = atof(db_get("robot-budget-proven-all","0"));
      budget.rBurst = atof(db_get("robot-budget-burst","60"));
      if( !(budget.rBurst>=1.0) ) budget.rBurst = 1.0;
      if( budget.rAll>0.0 || budget.rIp>0.0 || budget.rProven>0.0
       || budget.rProvenAll>0.0
      ){
        budget.eState = 2;
      }
    }
  }
  return budget.eState==2;
}

/*
** Open the budget database, creating it if bCreate is true.  Return
** NULL if it cannot be opened.
*/
static sqlite3 *robot_budget_open(int bCreate){
  char *zName;
  int rc;
  if( budget.db ) return budget.db;
  if( budget.bOpenFailed ) return 0;
  zName = robot_budget_dbname();
  if( zName==0 ) return 0;
  if( !bCreate && file_size(zName, ExtFILE)<=0 ){
    fossil_free(zName);
    return 0;
  }
  rc = sqlite3_open_v2(zName, &budget.db,
                       SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE, 0);
  fossil_free(zName);
  if( rc==SQLITE_OK ){
    sqlite3_busy_timeout(budget.db, 250);
    rc = sqlite3_exec(budget.db,
       "PRAGMA journal_mode=WAL;"
       "PRAGMA synchronous=OFF;"
       "CREATE TABLE IF NOT EXISTS budget("
       "  key TEXT PRIMARY KEY,"  /* "*", "i:PREFIX", or "p:ADDRESS" */
       "  tfree REAL,"            /* When the debt will be paid off */
       "  nreq INT,"              /* Requests charged since row creation */
       "  cpu INT,"               /* Microseconds charged since creation */
       "  mtime REAL"             /* Time of the most recent charge */
       ") WITHOUT ROWID;",
       0, 0, 0);
  }
  if( rc!=SQLITE_OK ){
    robot_budget_close();
    budget.bOpenFailed = 1;
  }
  return budget.db;
}

/*
** Write into zBuf the network prefix of IP address zIp: the first three
** octets of an IPv4 address or the first four groups of an IPv6
** address, in canonical form.  An IPv4 address mapped into IPv6, such
** as "::ffff:1.2.3.4", is treated as IPv4.  An address which cannot
** be parsed is copied unchanged.
**
** Return 4 for an IPv4 address, 6 for an IPv6 address, or 0 if the
** address cannot be parsed.
*/
static int robot_ip_prefix(const char *zIp, char *zBuf, int nBuf){
  const char *zLastColon = strrchr(zIp, ':');
  if( zLastColon && strchr(zLastColon, '.') ){
    zIp = zLastColon+1;   /* IPv4 mapped into IPv6 */
    zLastColon = 0;
  }
  if( zLastColon==0 ){
    const char *zDot = strrchr(zIp, '.');
    if( zDot ){
      sqlite3_snprintf(nBuf, zBuf, "%.*s", (int)(zDot - zIp), zIp);
      return 4;
    }else{
      sqlite3_snprintf(nBuf, zBuf, "%s", zIp);
      return 0;
    }
  }else{
    unsigned int aGrp[8];
    int nHead = 0, nTail = 0, i;
    unsigned int aTail[8];
    const char *z = zIp;
    int bTail = 0;
    memset(aGrp, 0, sizeof(aGrp));
    while( *z ){
      if( z[0]==':' && z[1]==':' ){
        if( bTail ) break;            /* Two "::" is malformed */
        bTail = 1;
        z += 2;
        continue;
      }
      if( *z==':' ){ z++; continue; }
      if( !fossil_isXdigit(*z) ) break;
      i = 0;
      {
        unsigned int v = 0;
        while( fossil_isXdigit(*z) && i<4 ){
          char c = *z;
          v = v*16 + (c<='9' ? c-'0' : (c|0x20)-'a'+10);
          z++; i++;
        }
        if( bTail ){
          if( nTail<8 ) aTail[nTail++] = v;
        }else{
          if( nHead<8 ) aGrp[nHead++] = v;
        }
      }
    }
    if( *z!=0 || nHead+nTail>8 ){
      sqlite3_snprintf(nBuf, zBuf, "%s", zIp);
      return 0;
    }
    for(i=0; i<nTail; i++) aGrp[8-nTail+i] = aTail[i];
    sqlite3_snprintf(nBuf, zBuf, "%x:%x:%x:%x",
                     aGrp[0], aGrp[1], aGrp[2], aGrp[3]);
    return 6;
  }
}

/*
** Compute the keys of the robot-budget-proven budgets of the current
** client: "p:" with its IPv4 address or IPv6 /64 network into *pzAddr,
** and, for IPv4, "n:" with its /24 network into *pzNet, or else NULL.
** The caller must free both with fossil_free().
*/
static void robot_budget_proven_keys(char **pzAddr, char **pzNet){
  const char *zIp = PD("REMOTE_ADDR","");
  const char *zColon = strrchr(zIp, ':');
  char zPrefix[64];
  int eFamily = robot_ip_prefix(zIp, zPrefix, sizeof(zPrefix));
  *pzNet = 0;
  if( eFamily==6 ){
    *pzAddr = mprintf("p:%s", zPrefix);
  }else{
    if( eFamily==4 && zColon ) zIp = zColon+1;  /* IPv4 mapped into IPv6 */
    *pzAddr = mprintf("p:%s", zIp);
    if( eFamily==4 ) *pzNet = mprintf("n:%s", zPrefix);
  }
}

/*
** Return the latest tfree value of the keys which apply to the
** current client: the keys for clients which might be robots if
** bProven is 0, or the key for clients which have passed the captcha
** if bProven is 1.  Return 0.0 if there are none.
*/
static double robot_budget_tfree(int bProven){
  sqlite3 *db;
  sqlite3_stmt *pStmt = 0;
  double r = 0.0;
  const char *zIp = PD("REMOTE_ADDR","");
  char zPrefix[64];

  if( budget.bHaveTfree[bProven] ) return budget.tfree[bProven];
  budget.bHaveTfree[bProven] = 1;
  budget.tfree[bProven] = 0.0;
  if( (db = robot_budget_open(0))==0 ) return 0.0;
  if( sqlite3_prepare_v2(db,
        "SELECT max(tfree) FROM budget WHERE key IN (?1,?2,?3)",
        -1, &pStmt, 0)!=SQLITE_OK ){
    sqlite3_finalize(pStmt);
    return 0.0;
  }
  if( bProven ){
    if( budget.rProven>0.0 ){
      char *zAddr, *zNet;
      robot_budget_proven_keys(&zAddr, &zNet);
      sqlite3_bind_text(pStmt, 1, zAddr, -1, fossil_free);
      if( zNet ) sqlite3_bind_text(pStmt, 3, zNet, -1, fossil_free);
    }
    if( budget.rProvenAll>0.0 ){
      sqlite3_bind_text(pStmt, 2, "p*", -1, SQLITE_STATIC);
    }
  }else{
    if( budget.rAll>0.0 ){
      sqlite3_bind_text(pStmt, 1, "*", -1, SQLITE_STATIC);
    }
    if( budget.rIp>0.0 ){
      robot_ip_prefix(zIp, zPrefix, sizeof(zPrefix));
      sqlite3_bind_text(pStmt, 2, mprintf("i:%s", zPrefix), -1,
                        fossil_free);
    }
  }
  if( sqlite3_step(pStmt)==SQLITE_ROW ){
    r = sqlite3_column_double(pStmt, 0);
  }
  sqlite3_finalize(pStmt);
  budget.tfree[bProven] = r;
  return r;
}

/*
** Return the current time as a unix timestamp with sub-second
** precision.
*/
static double robot_budget_now(void){
  sqlite3_int64 t = 0;
  sqlite3_vfs *pVfs = sqlite3_vfs_find(0);
  if( pVfs && pVfs->iVersion>=2 && pVfs->xCurrentTimeInt64 ){
    pVfs->xCurrentTimeInt64(pVfs, &t);
    return (t - (sqlite3_int64)210866760000000)/1000.0;
  }
  return (double)time(0);
}

/*
** Return true if the current client has exceeded its budget.  The
** budgets checked are those for clients which might be robots if
** bProven is 0, or the budget for clients which have passed the
** captcha if bProven is 1.
*/
int robot_budget_exceeded(int bProven){
  if( !robot_budget_enabled() ) return 0;
  return robot_budget_tfree(bProven) > robot_budget_now()+budget.rBurst;
}

/*
** Refuse the current request with "429 Too Many Requests".  The
** reply is self-contained, like the overload page, so that it causes
** no further requests.
*/
void robot_budget_refuse(void){
  double rWait = robot_budget_tfree(1) - robot_budget_now()
                    - budget.rBurst;
  int nWait = rWait<1.0 ? 1 : (int)rWait + 1;
  budget.bRefused = 1;
  cgi_reset_content();
  cgi_set_content_type("text/html");
  @ <!DOCTYPE html>
  @ <html><head><meta charset="UTF-8">
  @ <meta name="viewport" content="width=device-width, initial-scale=1.0">
  @ <link rel="icon" href="data:,">
  @ <title>Too Many Requests</title>
  @ <style>body{font-family:sans-serif;margin:2em;}</style>
  @ </head><body>
  @ <h1>%h(db_get("project-name","Fossil"))</h1>
  @ <h2>Too many requests.  Please try again in %d(nWait) seconds.</h2>
  @ <p>Or <a href="%R/login">log in</a>, as "anonymous" if you have no
  @ account, which is not subject to this limit.</p>
  if( g.perm.Clone ){
    @ <p>This is a <a href="https://fossil-scm.org">Fossil</a> repository.
    @ To work with all of it, clone it with
    @ <tt>fossil clone %h(g.zBaseURL)</tt> instead of crawling it.</p>
  }
  @ </body></html>
  cgi_set_status(429, "Too Many Requests");
  cgi_printf_header("Retry-After: %d\r\n", nWait);
}

/*
** Close the budget database, if it is open.
**
** Every process which opens the database must close it.  When the last
** connection to a WAL database closes, SQLite checkpoints the WAL and
** deletes it.  Without that, each CGI process would leave its writes
** in the WAL, and the next process to open the database would have to
** rebuild the WAL index from the whole WAL ("recovered N frames"),
** which grows with every request.
*/
void robot_budget_close(void){
  if( budget.db ){
    sqlite3_close(budget.db);
    budget.db = 0;
  }
}

/*
** Charge the CPU time of the current request against the budgets
** which apply to the client, then close the budget database.  This is
** called after the reply has been sent.
*/
static void robot_budget_charge_inner(void);  /* Forward reference */
void robot_budget_charge(void){
  robot_budget_charge_inner();
  robot_budget_close();
}

/*
** The implementation of robot_budget_charge().
*/
static void robot_budget_charge_inner(void){
  enum { SKIP, UNPROVEN, PROVEN } eClass;
  sqlite3 *db;
  sqlite3_stmt *pStmt = 0;
  sqlite3_uint64 iUser = 0, iKernel = 0;
  double rCpu, rNow;
  const char *zIp;
  char zPrefix[64];
  char *zKey;
  unsigned int r;

  if( !robot_budget_enabled() ) return;

  /* Sync and clone requests are not charged.  They cannot be sent to
  ** the captcha, and cloning is what crawlers should be doing. */
  if( g.zContentType
   && strncmp(g.zContentType, "application/x-fossil", 20)==0
  ){
    return;
  }

  /* Classify the client, without checking credentials if the page
  ** did not do so. */
  if( robot.resultCache==KNOWN_NOT_ROBOT ){
    eClass = robot.eProof==PROOF_COOKIE ? PROVEN : SKIP;
  }else if( robot.resultCache==MIGHT_BE_ROBOT ){
    eClass = UNPROVEN;
  }else if( g.userUid!=0 && g.zLogin!=0 ){
    eClass = SKIP;
  }else if( g.userUid==0 && login_cookie_wellformed() ){
    eClass = SKIP;   /* Unverified, but probably a logged-in user */
  }else if( robot_cookie_kind()=='t' ){
    eClass = SKIP;
  }else if( robot_cookie_kind()=='p' ){
    eClass = PROVEN;
  }else{
    eClass = UNPROVEN;
  }
  if( eClass==SKIP ) return;
  if( eClass==PROVEN && budget.rProven<=0.0 && budget.rProvenAll<=0.0 ){
    return;
  }
  if( eClass==UNPROVEN && budget.rAll<=0.0 && budget.rIp<=0.0 ) return;

  db = robot_budget_open(1);
  if( db==0 ) return;
  if( sqlite3_prepare_v2(db,
       "INSERT INTO budget(key,tfree,nreq,cpu,mtime)"
       " VALUES(?1, ?2+?3/?4, 1, ?5, ?2)"
       " ON CONFLICT(key) DO UPDATE"
       "   SET tfree=max(tfree,?2)+?3/?4, nreq=nreq+1, cpu=cpu+?5, mtime=?2",
       -1, &pStmt, 0)!=SQLITE_OK ){
    sqlite3_finalize(pStmt);
    return;
  }
  fossil_cpu_times(&iUser, &iKernel);
  rCpu = (iUser + iKernel)/1000000.0;
  rNow = robot_budget_now();
  zIp = PD("REMOTE_ADDR","");
  sqlite3_bind_double(pStmt, 2, rNow);
  sqlite3_bind_double(pStmt, 3, rCpu);
  sqlite3_bind_int64(pStmt, 5, (sqlite3_int64)(iUser + iKernel));
  sqlite3_exec(db, "BEGIN IMMEDIATE", 0, 0, 0);
  if( eClass==PROVEN ){
    if( budget.rProvenAll>0.0 && !budget.bRefused ){
      /* Refusals are not charged to the shared budget.  Otherwise
      ** clients that keep retrying would keep it exhausted, refusing
      ** everyone indefinitely, instead of limiting what is served.
      ** They are still charged to their own address, below. */
      sqlite3_bind_text(pStmt, 1, "p*", -1, SQLITE_STATIC);
      sqlite3_bind_double(pStmt, 4, budget.rProvenAll);
      sqlite3_step(pStmt);
      sqlite3_reset(pStmt);
    }
    if( budget.rProven>0.0 ){
      /* Refusals are charged to the client's own address and network,
      ** so that a client which keeps retrying stays refused. */
      char *zAddr, *zNet;
      robot_budget_proven_keys(&zAddr, &zNet);
      sqlite3_bind_text(pStmt, 1, zAddr, -1, fossil_free);
      sqlite3_bind_double(pStmt, 4, budget.rProven);
      sqlite3_step(pStmt);
      if( zNet ){
        sqlite3_reset(pStmt);
        sqlite3_bind_text(pStmt, 1, zNet, -1, fossil_free);
        sqlite3_bind_double(pStmt, 4,
                            budget.rProven*ROBOT_BUDGET_NET_MULTIPLE);
        sqlite3_step(pStmt);
      }
    }
  }else{
    if( budget.rAll>0.0 ){
      sqlite3_bind_text(pStmt, 1, "*", -1, SQLITE_STATIC);
      sqlite3_bind_double(pStmt, 4, budget.rAll);
      sqlite3_step(pStmt);
      sqlite3_reset(pStmt);
    }
    if( budget.rIp>0.0 ){
      robot_ip_prefix(zIp, zPrefix, sizeof(zPrefix));
      zKey = mprintf("i:%s", zPrefix);
      sqlite3_bind_text(pStmt, 1, zKey, -1, fossil_free);
      sqlite3_bind_double(pStmt, 4, budget.rIp);
      sqlite3_step(pStmt);
    }
  }
  sqlite3_finalize(pStmt);
  sqlite3_randomness(sizeof(r), &r);
  if( (r % 64)==0 ){
    /* Now and then, forget keys which have long been paid off. */
    char *zSql = mprintf("DELETE FROM budget WHERE tfree<%.3f",
                         rNow - ROBOT_BUDGET_KEEP);
    sqlite3_exec(db, zSql, 0, 0, 0);
    fossil_free(zSql);
  }
  sqlite3_exec(db, "COMMIT", 0, 0, 0);
}

/*
** COMMAND: test-robot-ip-prefix
**
** Usage: %fossil test-robot-ip-prefix ADDRESS ...
**
** Show the network prefix which the robot CPU budgets use for each
** IP ADDRESS.
*/
void test_robot_ip_prefix_cmd(void){
  int i;
  char zBuf[64];
  for(i=2; i<g.argc; i++){
    robot_ip_prefix(g.argv[i], zBuf, sizeof(zBuf));
    fossil_print("%-40s %s\n", g.argv[i], zBuf);
  }
}

/*
** WEBPAGE: robot_budget
**
** Show the state of the robot CPU budgets: the keys which have been
** charged recently, and whether each is over its budget.  Requires
** Admin privilege.
*/
void robot_budget_page(void){
  sqlite3 *db;
  sqlite3_stmt *pStmt = 0;
  char *zName;
  double rNow;
  int n = 0;

  login_check_credentials();
  if( !g.perm.Admin ){
    login_needed(0);
    return;
  }
  style_set_current_feature("setup");
  style_header("Robot CPU Budgets");
  robot_budget_enabled();
  zName = robot_budget_dbname();
  @ <p>Budgets, as shares of one CPU core:
  @ all=%g(budget.rAll), per-network=%g(budget.rIp),
  @ proven=%g(budget.rProven) (per IPv4 /24 network:
  @ %g(budget.rProven*ROBOT_BUDGET_NET_MULTIPLE)),
  @ proven-all=%g(budget.rProvenAll).
  @ Burst: %g(budget.rBurst) seconds.  <a href="%R/setup_robot">Change</a><br>
  @ Database: %h(zName ? zName : "(none)")</p>
  if( zName && budget.bShared ){
    @ <p>This database may be shared with other repositories, whose
    @ clients are listed here too.</p>
  }
  fossil_free(zName);
  db = robot_budget_open(0);
  if( db==0 ){
    @ <p>The database does not exist yet, or cannot be opened.
    @ It is created when a request is first charged.</p>
    style_finish_page();
    return;
  }
  rNow = robot_budget_now();
  sqlite3_prepare_v2(db,
     "SELECT key, tfree, nreq, cpu, mtime FROM budget"
     " ORDER BY tfree DESC LIMIT 200", -1, &pStmt, 0);
  @ <table border="1" cellpadding="3" cellspacing="0">
  @ <tr><th>Key<th>Status<th>Debt (seconds at budget rate)
  @ <th>Requests<th>CPU seconds<th>CPU ms/request<th>Last charge
  @ (seconds ago)</tr>
  while( pStmt && sqlite3_step(pStmt)==SQLITE_ROW ){
    const char *zKey = (const char*)sqlite3_column_text(pStmt, 0);
    double tfree = sqlite3_column_double(pStmt, 1);
    sqlite3_int64 nReq = sqlite3_column_int64(pStmt, 2);
    double rCpu = sqlite3_column_int64(pStmt, 3)/1000000.0;
    double rAge = rNow - sqlite3_column_double(pStmt, 4);
    double rDebt = tfree>rNow ? tfree-rNow : 0.0;
    n++;
    @ <tr><td>%h(zKey)
    @ <td>%s(rDebt>budget.rBurst ? "<b>over</b>" : "ok")
    @ <td align="right">%.1f(rDebt)
    @ <td align="right">%lld(nReq)
    @ <td align="right">%.2f(rCpu)
    @ <td align="right">%.1f(nReq ? rCpu*1000.0/nReq : 0.0)
    @ <td align="right">%.0f(rAge)</tr>
  }
  sqlite3_finalize(pStmt);
  @ </table>
  if( n==0 ){
    @ <p>No requests have been charged recently.</p>
  }
  style_finish_page();
}

/*
** WEBPAGE: test-robotck
**
** Run the robot_restrict() function using the value of the "name="
** query parameter as an argument.  Used for testing the robot_restrict()
** logic.
**
** Whenever this page is successfully rendered (when it doesn't go to
** the captcha) it deletes the robot cookie.  So reloading the
** page will reset the cookie and restart the verification.
**
** For administrators, the page also checks that the Javascript captcha
** solver agrees with the C code which verifies its solutions.
**
** If the zip=CHECKIN query parameter is provided, then also invoke
** robot_restrict_archive() on the RID of CHECKIN.
*/
void robot_restrict_test_page(void){
  const char *zName = P("name");
  const char *zZip = P("zip");
  const char *zP1 = P("proof");
  const char *zP2 = P(robot_cookie_name());
  const char *z;
  int rid = 0;
  if( zName==0 || zName[0]==0 ) zName = g.zPath;
  login_check_credentials();
  if( g.zLogin==0 ){ login_needed(1); return; }
  g.zLogin = 0;
  if( robot_restrict(zName) ) return;
  if( zZip && zZip[0] ){
    rid = symbolic_name_to_rid(zZip, "ci");
    if( rid && robot_restrict_zip(rid) ) return;
  }
  style_set_current_feature("test");
  style_header("robot_restrict() test");
  @ <h1>Captcha passed</h1>
  @
  @ <p>
  if( zP1 && zP1[0] ){
     @ proof=%h(zP1)<br>
  }
  if( zP2 && zP2[0] ){
    @ %h(robot_cookie_name())=%h(zP2)<br>
    cgi_set_cookie(robot_cookie_name(),"",0,-1);
  }
  if( zZip && zZip[0] ){
    @ zip=%h(zZip)<br>
    @ rid=%d(rid)<br>
  }
  if( g.perm.Admin ){
    z = db_get("robot-restrict",robot_restrict_default());
    if( z && z[0] ){
      @ robot-restrict=%h(z)</br>
    }
    @ captcha difficulty=%d(robot_difficulty()) bits<br>
    {
      int c = robot_cookie_kind();
      const char *zKind = c=='p' ? "passed captcha" :
                          c=='t' ? "access token" : "none";
      @ robot cookie kind=%s(zKind)<br>
    }
    switch( robot.resultCache ){
      case MIGHT_BE_ROBOT: {
        @ robot.resultCache=MIGHT_BE_ROBOT<br>
        break;
      }
      case KNOWN_NOT_ROBOT: {
        @ robot.resultCache=KNOWN_NOT_ROBOT<br>
        break;
      }
      default: {
        @ robot.resultCache=OTHER (%d(robot.resultCache))<br>
        break;
      }
    }
  }
  @ </p>
  if( g.perm.Admin ){
    /* Solve a 12-bit challenge in C, then have the Javascript solver do
    ** the same and compare. */
    static const char zChal[] = "test.12.0123456789abcdef";
    int n;
    for(n=0; n<1000000; n++){
      char *zIn = mprintf("%s.%d", zChal, n);
      const char *zHash;
      sha1sum_step_text(zIn, -1);
      zHash = sha1sum_finish(0);
      fossil_free(zIn);
      if( zHash[0]=='0' && zHash[1]=='0' && zHash[2]=='0' ) break;
    }
    @ <p>Captcha solver self-test: C finds nonce %d(n),
    @ Javascript finds <span id="jsnonce">?</span>:
    @ <b id="jsresult">not run</b></p>
    @ <script nonce='%s(style_nonce())'>
    cgi_append_content(zRobotPowJs, -1);
    @ (function(){var r=robotPow("%s(zChal)",12,0,1000000);
    @ document.getElementById("jsnonce").textContent=r;
    @ document.getElementById("jsresult").textContent=
    @   (r===%d(n)) ? "OK" : "MISMATCH";})();
    @ </script>
  }
  @ <p><a href="%R/test-robotck/%h(zName)">Retry</a>
  style_finish_page();
}

/*
** WEBPAGE: tokens
**
** Allow users to create, delete, and view their access token.
**
** The access token is a string TOKEN which if included in a query
** parameter like "token=TOKEN" authenticates a request as coming
** from an authorized agent.  This can be used, for example, by
** script to access content without running into problems with
** robot defenses.
*/
void tokens_page(void){
  char *zMyToken;

  login_check_credentials();
  style_set_current_feature("tokens");
  style_header("Access Tokens");
  if( g.zLogin==0 || fossil_strcmp(g.zLogin,"anonymous")==0 ){
    @ User "%h(g.zLogin?g.zLogin:"anonymous")" is not allowed to
    @ own or use access tokens.
    style_finish_page();
    return;
  }
  if( g.perm.Admin && P("del")!=0 ){
    const char *zDel = P("del");
    db_unprotect(PROTECT_CONFIG);
    db_multi_exec(
      "DELETE FROM config WHERE name='token-%q'",
      zDel);
    db_protect_pop();
  }
  zMyToken = db_text(0,
    "SELECT substr(name,7) FROM config"
    " WHERE name GLOB 'token-*'"
    "   AND json_valid(value,6)"
    "   AND value->>'user' = %Q",
    g.zLogin
  );
  if( zMyToken==0 && P("new") ){
    sqlite3_uint64 r;
    sqlite3_randomness(sizeof(r),&r);
    zMyToken = mprintf("%016llx", r);
    db_unprotect(PROTECT_CONFIG);
    db_multi_exec(
      "INSERT INTO config(name,value,mtime)"
      "VALUES('token-%q','{user:%!j}',now())",
      zMyToken, g.zLogin
    );
    db_protect_pop();
  }else if( zMyToken!=0 && P("selfdel")
         && fossil_strcmp(zMyToken,P("selfdel"))==0 ){
    db_unprotect(PROTECT_CONFIG);
    db_multi_exec(
      "DELETE FROM config WHERE name='token-%q'",
      zMyToken);
    db_protect_pop();
    zMyToken = 0;
  }
  if( zMyToken==0 ){
    @ <p>You do not currently have an access token.
    @ <a href="%R/tokens?new=true">Create one</a>
  }else{
    @ <p>Your access token is "%h(zMyToken)". 
    @ <p>Use this token as the value of the token= query parameter
    @ to bypass robot defenses on unauthenticated queries to this
    @ server (%R).  Do not misuse your token.  Keep it confidential.
    @ If you misuse your token, or if somebody else steals your token
    @ and misuses, that can result in loss of access privileges to this
    @ server.
    @ <p><a href="%R/tokens?selfdel=%h(zMyToken)">Delete my token</a>
  }
  if( g.perm.Admin ){
    int nTok = 0;
    Stmt s;
    db_prepare(&s, 
      "SELECT substr(name,7), value->>'user', datetime(mtime,'unixepoch')"
      "  FROM config"
      " WHERE name GLOB 'token-*'"
      "   AND json_valid(value,6)"
    );
    while( db_step(&s)==SQLITE_ROW ){
      if( nTok==0 ){
        @ <hr>
        @ <p>All tokens</p>
        @ <table border="1" cellpadding="5" cellspacing="0">
        @ <tr><th>User <th>Token  <th>Date <th> &nbsp;</tr>
      }
      nTok++;
      @ <tr><td>%h(db_column_text(&s,1))
      @ <td>%h(db_column_text(&s,0))
      @ <td>%h(db_column_text(&s,2))
      @ <td><a href="%R/tokens?del=%h(db_column_text(&s,0))">delete</a>
      @ </tr>
    }
    db_finalize(&s);
    if( nTok==0 ){
      @ <hr>
      @ <p>There are access tokens defined for this repository.
    }else{
      @ </table>
    }
  }
  style_finish_page();
}
