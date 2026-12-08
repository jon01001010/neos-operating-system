/* test_memgrow.c — mem_size and mem_grow through the real parser and interpreter. */
#include <stdio.h>
#include <stdlib.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
int main(int c,char**v){FILE*f=fopen(v[1],"rb");static char src[1<<20];size_t n=fread(src,1,sizeof src-1,f);src[n]=0;
 nb_module*m=nb_parse(src,v[1]);nb_bytecode*bc=nb_emit_bytecode(m,1);if(!bc){puts("emit failed");return 1;}
 nb_program*p=nb_program_link(bc,0,0);nb_program_set_initial_pages(p,2);
 nb_interp_opts o={0};nb_interp_result r=nb_interp_call(p,"probe",0,0,&o);
 printf("memgrow: %s (%d)%s\n",(!r.trapped&&r.value==42)?"ok":"FAILED",r.value,o.trap_msg);return !(!r.trapped&&r.value==42);}
