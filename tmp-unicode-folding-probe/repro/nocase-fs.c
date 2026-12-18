/*
** LD_PRELOAD shim that makes the directory tree $NOCASE_ROOT behave as a
** case-insensitive file system, as NTFS and APFS do by default: every
** path beneath it is lower-cased with towlower() before the call, so
** "README" and "readme", and "\xc3\x84rger.txt" and "\xc3\xa4rger.txt"
** (Ärger.txt and ärger.txt), are the same file.  Used to test that
** Fossil refuses a check-out whose file names would overwrite each other.
**
** Build: cc -shared -fPIC -o nocase-fs.so nocase-fs.c -ldl
*/
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <locale.h>
#include <wctype.h>

/* Decode one UTF-8 character at z into *pc.  Return its length, or 0
** if z does not start with a valid character. */
static int utf8_get(const unsigned char *z, unsigned *pc){
  int n, i;
  unsigned c = z[0];
  if( c<0x80 ){ *pc = c; return 1; }
  if( (c&0xe0)==0xc0 ){ n = 2; c &= 0x1f; }
  else if( (c&0xf0)==0xe0 ){ n = 3; c &= 0x0f; }
  else if( (c&0xf8)==0xf0 ){ n = 4; c &= 0x07; }
  else return 0;
  for(i=1; i<n; i++){
    if( (z[i]&0xc0)!=0x80 ) return 0;
    c = (c<<6) | (z[i]&0x3f);
  }
  *pc = c;
  return n;
}

static int utf8_put(char *z, unsigned c){
  if( c<0x80 ){ z[0] = (char)c; return 1; }
  if( c<0x800 ){
    z[0] = (char)(0xc0|(c>>6)); z[1] = (char)(0x80|(c&0x3f));
    return 2;
  }
  if( c<0x10000 ){
    z[0] = (char)(0xe0|(c>>12)); z[1] = (char)(0x80|((c>>6)&0x3f));
    z[2] = (char)(0x80|(c&0x3f));
    return 3;
  }
  z[0] = (char)(0xf0|(c>>18)); z[1] = (char)(0x80|((c>>12)&0x3f));
  z[2] = (char)(0x80|((c>>6)&0x3f)); z[3] = (char)(0x80|(c&0x3f));
  return 4;
}

static const char *fold(const char *z, char *buf){
  static locale_t utf8 = 0;
  const char *zRoot = getenv("NOCASE_ROOT");
  const unsigned char *zIn;
  char *zOut;
  size_t n;
  char zAbs[PATH_MAX];
  const char *zOrig = z;
  if( !z || !zRoot ) return z;
  if( z[0]!='/' ){
    /* Fold a relative name too, as the absolute name it stands for. */
    if( getcwd(zAbs, sizeof(zAbs)/2)==0 ) return z;
    if( strlen(zAbs)+strlen(z)+2>=PATH_MAX/2 ) return z;
    strcat(zAbs, "/");
    strcat(zAbs, z);
    z = zAbs;
  }
  n = strlen(zRoot);
  if( strncmp(z, zRoot, n)!=0 || strlen(z)>=PATH_MAX/2 ) return zOrig;
  if( !utf8 ) utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", 0);
  if( !utf8 ) return z;
  memcpy(buf, z, n);
  zIn = (const unsigned char*)z+n;
  zOut = buf+n;
  while( *zIn ){
    unsigned c;
    int k = utf8_get(zIn, &c);
    if( k==0 ){
      *zOut++ = (char)*zIn++;
      continue;
    }
    zIn += k;
    zOut += utf8_put(zOut, (unsigned)towlower_l((wint_t)c, utf8));
  }
  *zOut = 0;
  return buf;
}

#define REAL(T, NAME, ARGS) \
  static T (*real) ARGS = 0; \
  if( !real ) real = (T (*) ARGS)dlsym(RTLD_NEXT, NAME)

int access(const char *z, int m){
  char b[PATH_MAX]; REAL(int, "access", (const char*, int));
  return real(fold(z,b), m);
}
int chmod(const char *z, mode_t m){
  char b[PATH_MAX]; REAL(int, "chmod", (const char*, mode_t));
  return real(fold(z,b), m);
}
FILE *fopen(const char *z, const char *m){
  char b[PATH_MAX]; REAL(FILE*, "fopen", (const char*, const char*));
  return real(fold(z,b), m);
}
FILE *fopen64(const char *z, const char *m){
  char b[PATH_MAX]; REAL(FILE*, "fopen64", (const char*, const char*));
  return real(fold(z,b), m);
}
int lstat64(const char *z, struct stat64 *s){
  char b[PATH_MAX]; REAL(int, "lstat64", (const char*, struct stat64*));
  return real(fold(z,b), s);
}
int stat64(const char *z, struct stat64 *s){
  char b[PATH_MAX]; REAL(int, "stat64", (const char*, struct stat64*));
  return real(fold(z,b), s);
}
int mkdir(const char *z, mode_t m){
  char b[PATH_MAX]; REAL(int, "mkdir", (const char*, mode_t));
  if(getenv("DENY_PROBE_MKDIR") && strstr(z, ".fossil-name-probe-")){
    errno = EACCES;
    return -1;
  }
  return real(fold(z,b), m);
}
int rmdir(const char *z){
  char b[PATH_MAX]; REAL(int, "rmdir", (const char*));
  return real(fold(z,b));
}
int unlink(const char *z){
  char b[PATH_MAX]; REAL(int, "unlink", (const char*));
  return real(fold(z,b));
}
DIR *opendir(const char *z){
  char b[PATH_MAX]; REAL(DIR*, "opendir", (const char*));
  return real(fold(z,b));
}
int open64(const char *z, int flags, ...){
  char b[PATH_MAX];
  mode_t m = 0;
  REAL(int, "open64", (const char*, int, ...));
  if( flags & O_CREAT ){
    va_list ap;
    va_start(ap, flags);
    m = (mode_t)va_arg(ap, int);
    va_end(ap);
  }
  return real(fold(z,b), flags, m);
}
int rename(const char *a, const char *z){
  char b1[PATH_MAX], b2[PATH_MAX];
  REAL(int, "rename", (const char*, const char*));
  return real(fold(a,b1), fold(z,b2));
}
int utimes(const char *z, const struct timeval t[2]){
  char b[PATH_MAX]; REAL(int, "utimes", (const char*, const struct timeval*));
  return real(fold(z,b), t);
}
