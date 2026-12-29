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
#include "json_login.h"

#if INTERFACE
#include "json_detail.h"
#endif


/*
** Implementation of the /json/login page.
**
*/
void json_page_login(Json *pPay){
  char preciseErrors = /* if true, "complete" JSON error codes are used,
                          else they are "dumbed down" to a generic login
                          error code.
                       */
#if 1
    g.json.errorDetailParanoia ? 0 : 1
#else
    0
#endif
    ;
  /*
    FIXME: we want to check the GET/POST args in this order:

    - GET: name, n, password, p
    - POST: name, password

    but fossil's age-old behaviour of treating the last element of
    PATH_INFO as the value for the name parameter breaks that.

    Summary: If we check for P("name") first, then P("n"), then ONLY a
    GET param of "name" will match ("n" is not recognized). If we
    reverse the order of the checks then both forms work. The
    "p"/"password" check is not affected by this.
  */
  char const * name = json_member_str(json_req_payload_get("name"));
  char const * pw = NULL;
  char const * anonSeed = NULL;
  int uid = 0;
  /* reminder to self: Fossil internally (for the sake of /wiki)
     interprets paths in the form /foo/bar/baz such that P("name") ==
     "bar/baz". This collides with our name/password checking, and
     thus we do some rather elaborate name=... checking.
  */
  pw = json_member_str(json_req_payload_get("password"));
  if( !pw ){
    pw = PD("p",NULL);
    if( !pw ){
      pw = PD("password",NULL);
    }
  }
  if(!pw){
    g.json.resultCode = preciseErrors
      ? FSL_JSON_E_LOGIN_FAILED_NOPW
      : FSL_JSON_E_LOGIN_FAILED;
    return;
  }

  if( !name ){
    name = PD("n",NULL);
    if( !name ){
      name = PD("name",NULL);
      if( !name ){
        g.json.resultCode = preciseErrors
          ? FSL_JSON_E_LOGIN_FAILED_NONAME
          : FSL_JSON_E_LOGIN_FAILED;
        return;
      }
    }
  }

  if(0 == strcmp("anonymous",name)){
    /* check captcha/seed values... */
    enum { SeedBufLen = 100 /* in some JSON tests i once actually got an
                           80-digit number.
                        */
    };
    static char seedBuffer[SeedBufLen];
    JsonMember *pSeed = json_getenv(FossilJsonKeys.anonymousSeed);
    seedBuffer[0] = 0;
    if( pSeed==0 ) pSeed = json_getenv("cs") /* name used by HTML interface */;
    anonSeed = json_member_str(pSeed);
    if( pSeed
     && (pSeed->eType==JSON_TYPE_INTEGER || pSeed->eType==JSON_TYPE_REAL)
    ){
      sqlite3_snprintf((int)SeedBufLen, seedBuffer, "%lld",
                       json_member_int64(pSeed));
      anonSeed = seedBuffer;
    }
    if(!anonSeed){
      g.json.resultCode = preciseErrors
        ? FSL_JSON_E_LOGIN_FAILED_NOSEED
        : FSL_JSON_E_LOGIN_FAILED;
      return;
    }
  }

  uid = anonSeed
    ? login_is_valid_anonymous(name, pw, anonSeed)
    : login_search_uid(&name, pw)
    ;
  if( !uid ){
    g.json.resultCode = preciseErrors
      ? FSL_JSON_E_LOGIN_FAILED_NOTFOUND
      : FSL_JSON_E_LOGIN_FAILED;
    return;
  }else{
    char * cookie = NULL;
    char * cap = NULL;
    if(anonSeed){
      login_set_anon_cookie(&cookie, 0);
    }else{
      login_set_user_cookie(name, uid, &cookie, 0);
    }
    json_open_object(pPay, 0);
    json_add_str(pPay, "authToken", cookie);
    free(cookie);
    json_add_str(pPay, "name", name);
    cap = db_text(NULL, "SELECT cap FROM user WHERE login=%Q", name);
    json_add_str_or_null(pPay, "capabilities", cap);
    free(cap);
    json_add_str(pPay, "loginCookieName", login_cookie_name());
    json_close(pPay);
    /* TODO: add loginExpiryTime to the payload. To do this properly
       we "should" add an ([unsigned] int *) to
       login_set_user_cookie() and login_set_anon_cookie(), to which
       the expiry time is assigned. (Remember that JSON doesn't do
       unsigned int.)

       For non-anonymous users we could also simply query the
       user.cexpire db field after calling login_set_user_cookie(),
       but for anonymous we need to get the time when the cookie is
       set because anon does not get a db entry like normal users
       do. Anonymous cookies currently have a hard-coded lifetime in
       login_set_anon_cookie() (currently 6 hours), which we "should
       arguably" change to use the time configured for non-anonymous
       users (see login_set_user_cookie() for details).
    */
  }
}

/*
** Impl of /json/logout.
**
*/
void json_page_logout(Json *pPay){
    /* Remember that json_bootstrap_late() replaces the login cookie
       with the JSON auth token if the request contains it. If the
       request is missing the auth token then this will fetch fossil's
       original cookie. Either way, it's what we want :).

       We require the auth token to avoid someone maliciously
       trying to log someone else out (not 100% sure if that
       would be possible, given fossil's hardened cookie, but
       I'll assume it would be for the time being).
    */
  if( g.json.pAuthToken==0 ){
    g.json.resultCode = FSL_JSON_E_MISSING_AUTH;
  }else{
    login_clear_login_data();
    g.json.pAuthToken = NULL /* memory is owned elsewhere.*/;
    json_unsetenv(FossilJsonKeys.authToken);
  }
  json_page_whoami(pPay);
}

/*
** Implementation of the /json/anonymousPassword page.
*/
void json_page_anon_password(Json *pPay){
  unsigned const int seed = captcha_seed();
  json_open_object(pPay, 0);
  json_add_int(pPay, "seed", seed);
  if( !g.isHTTP ){
    /* CLI has the repository, so it may print the captcha answer.
    ** HTTP returns only the seed.  The client solves the captcha,
    ** as HTML anonymous login does. */
    json_add_str(pPay, "password", captcha_decode(seed, 0));
  }
  json_close(pPay);
}



/*
** Implements the /json/whoami page/command.
*/
void json_page_whoami(Json *pPay){
  Stmt q;
  if(!g.json.pAuthToken && g.userUid==0){
      /* assume we just logged out. */
      db_prepare(&q, "SELECT login, cap FROM user WHERE login='nobody'");
  }
  else{
      db_prepare(&q, "SELECT login, cap FROM user WHERE uid=%d",
                 g.userUid);
  }
  if( db_step(&q)==SQLITE_ROW ){

    /* reminder: we don't use g.zLogin because it's 0 for the guest
       user and the HTML UI appears to currently allow the name to be
       changed (but doing so would break other code). */
    json_open_object(pPay, 0);
    json_add_str(pPay, "name", db_column_text(&q, 0));
    json_add_str(pPay, "capabilities", db_column_text(&q, 1));
    if( g.json.pAuthToken ){
      json_add_member(pPay, "authToken", g.json.pAuthToken);
    }
    json_close(pPay);
  }else{
    g.json.resultCode = FSL_JSON_E_RESOURCE_NOT_FOUND;
  }
  db_finalize(&q);
}
