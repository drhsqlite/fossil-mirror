/*
** LD_PRELOAD shim: readdir64() returns every precomposed "ä" (U+00E4) in
** a directory entry name in decomposed form ("a" + U+0308), as HFS+
** does.  Used to test that Fossil notices a name the file system did
** not keep as written.
*/
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <string.h>

struct dirent64 *readdir64(DIR *d){
  static struct dirent64 *(*real)(DIR*) = 0;
  struct dirent64 *e;
  char buf[sizeof(e->d_name)];
  size_t i, j;
  if( !real ) real = (struct dirent64 *(*)(DIR*))dlsym(RTLD_NEXT, "readdir64");
  e = real(d);
  if( !e ) return e;
  for(i=j=0; e->d_name[i] && j+3<sizeof(buf); i++){
    if( (unsigned char)e->d_name[i]==0xc3
     && (unsigned char)e->d_name[i+1]==0xa4 ){
      buf[j++] = 'a';
      buf[j++] = (char)0xcc;
      buf[j++] = (char)0x88;
      i++;
    }else{
      buf[j++] = e->d_name[i];
    }
  }
  buf[j] = 0;
  memcpy(e->d_name, buf, j+1);
  return e;
}
