/* test_crypto.c: crypto.nb's self test (published vectors) through the real parser and interpreter. */
#include <stdio.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
/* host_providers answers 0 (no device PBKDF2 here): crypto.nb's own is tested */
static int h_none(void*u,int32_t*st,int*sp){(void)u;*sp-=1;st[(*sp)++]=0;return 0;}
static int h_pbk(void*u,int32_t*st,int*sp){(void)u;*sp-=5;st[(*sp)++]=-1;return 0;}
int main(int c,char**v){FILE*f=fopen(v[1],"rb");static char src[1<<20];size_t n=fread(src,1,sizeof src-1,f);src[n]=0;
 nb_module*m=nb_parse(src,v[1]);nb_bytecode*bc=nb_emit_bytecode(m,1);if(!bc){puts("emit failed");return 1;}
 static nb_host_binding hb[2];hb[0].name="host_providers";hb[0].n_params=1;hb[0].returns=1;hb[0].fn=h_none;hb[1].name="host_pbkdf2";hb[1].n_params=5;hb[1].returns=1;hb[1].fn=h_pbk;
 nb_program*p=nb_program_link(bc,hb,2);
 nb_interp_opts o={0};o.instructions_max=2000000000;nb_interp_result r=nb_interp_call(p,"crypto_selftest",0,0,&o);
 printf("crypto: %s (failed bits %d)%s %s\n",(!r.trapped&&r.value==0)?"all test vectors pass":"FAILED",r.value,r.trapped?" trap:":"",o.trap_msg);return !(!r.trapped&&r.value==0);}
