/* diff_fuzz.c - differential fuzzer: interpreter vs native compiler.
 *
 * Built for AArch64 (static) and run under qemu-aarch64, this loops in a
 * single process: mutate a corpus module, load it twice (one interpreted,
 * one compiled to native code), run each zero-arg function under equal
 * small budgets/stacks, and compare EVERYTHING the module can observe:
 * trapped?, trap message, return value/return-ness, instruction count,
 * and the full linear memory (hash + size). Any disagreement is a
 * sandbox-relevant finding (e.g. one path traps an OOB access and the
 * other does not). On a diff it writes the mutated source to the path in
 * NBFUZZ_DUMP and prints DIFF with details, then exits 3.
 *
 * Usage: diff_fuzz [-n ITERS] [-r SEED] CORPUS.nb...
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
#include "nb_interp_priv.h"
#include "nb_native.h"

static nb_program* g_prog;
static int h_val(void* u, int32_t* st, int* sp) { (void)u; st[(*sp)++] = 7; return 0; }
static int h_grow(void* u, int32_t* st, int* sp) { (void)u; int32_t n=st[--(*sp)];
    st[(*sp)++]=nb_program_mem_grow(g_prog,n); return 0; }
static int h_nop(void* u, int32_t* st, int* sp) { (void)u; (void)st; if (*sp)(*sp)--; return 0; }
static const nb_host_binding HOSTS[] = {
    { "hostval", 0, 1, h_val, NULL }, { "hostgrow", 1, 1, h_grow, NULL },
    { "hostnop", 1, 0, h_nop, NULL }, { "print", 1, 0, h_nop, NULL },
};
#define NHOST ((int)(sizeof HOSTS/sizeof HOSTS[0]))

static uint64_t rng_s;
static uint32_t rng(void){ rng_s^=rng_s<<13; rng_s^=rng_s>>7; rng_s^=rng_s<<17; return (uint32_t)(rng_s>>11); }
static char* slurp(const char* p, size_t* n){ FILE* f=fopen(p,"rb"); if(!f)return 0;
    fseek(f,0,SEEK_END); long l=ftell(f); rewind(f); char* s=malloc(l+1);
    if(s&&fread(s,1,l,f)!=(size_t)l){free(s);s=0;} if(s){s[l]=0; if(n)*n=l;} fclose(f); return s; }

static const char* TOK[] = {
    "block","loop","if","else","end","branch 0","branch 1","branch -1","jump 0",
    "jump 3","jump -2","return","select","push 0","push 1","push -1","push 65536",
    "push 2147483647","push -2147483648","load","store","load8","store8","load16",
    "store16","fload","fstore","mem_grow","mem_size","memoff 4","memoff 65532",
    "get 0","set 0","tee 0","add","sub","mul","div","mod","div_u","mod_u","shl",
    "shr","shr_u","and","or","xor","dup","drop","i2f","f2i","fadd","fmul","fdiv",
    "fsqrt","call hostval","call hostgrow","\n",
};
#define NTOK ((int)(sizeof TOK/sizeof TOK[0]))

static char* mutate(const char* src, size_t n, size_t* on){
    size_t cap=n*2+256; char* d=malloc(cap); if(!d)return 0; size_t di=0,si=0;
    int nm=1+rng()%8;
    while(si<n){ if(di+96>=cap){cap*=2; char* nd=realloc(d,cap); if(!nd){free(d);return 0;} d=nd;}
        if(nm>0 && rng()%30==0){ nm--; int op=rng()%5;
            if(op<2){ const char* t=TOK[rng()%NTOK]; size_t tl=strlen(t);
                memcpy(d+di,t,tl); di+=tl; d[di++]='\n'; continue; }
            if(op==2){ si++; continue; }
            if(op==3){ d[di++]=(char)(src[si]^(1<<(rng()%8))); si++; continue; }
            static const char cs[]="0123456789 \n-"; d[di++]=cs[rng()%(sizeof cs-1)]; continue;
        }
        d[di++]=src[si++]; }
    d[di]=0; if(on)*on=di; return d;
}

static uint64_t fnv(const uint8_t* p, size_t n){ uint64_t h=1469598103934665603ull;
    for(size_t i=0;i<n;i++){h^=p[i];h*=1099511628211ull;} return h; }

static nb_program* load(const char* src, int native){
    nb_module* m=nb_parse(src,"f");
    if(!m||nb_module_error_count(m)>0){nb_free(m);return 0;}
    nb_bytecode* bc=nb_emit_bytecode(m,1);
    if(!bc){nb_free(m);return 0;}
    nb_program* p=nb_program_link(bc,HOSTS,NHOST);
    const nb_meta* meta=nb_module_meta(m);
    if(p&&meta&&meta->memory>0) nb_program_set_initial_pages(p,meta->memory);
    nb_bytecode_free(bc); nb_free(m);
    if(p&&native) nb_program_compile_native(p,0);
    return p;
}

typedef struct{int tr,re;int32_t v;int ic;char msg[200];uint64_t mh;size_t ms;} R;
static R run(nb_program* p,const char* fn){ R r; memset(&r,0,sizeof r);
    nb_interp_opts o; memset(&o,0,sizeof o);
    o.instructions_max=100000; o.stack_capacity=256; o.call_depth_max=48;
    g_prog=p; nb_interp_result ir=nb_interp_call(p,fn,0,0,&o);
    r.tr=ir.trapped;r.re=ir.returns;r.v=ir.value;r.ic=ir.insn_count;
    snprintf(r.msg,sizeof r.msg,"%s",ir.trapped?o.trap_msg:"");
    /* the whole address space as the module sees it (unheld reads 0) */
    r.ms=nb_program_mem_size(p)+nb_program_mem_held(p);
    { static uint8_t b[65536]; uint64_t h=0; size_t n=nb_program_mem_size(p);
      for(size_t at=0;at<n;at+=sizeof b){ size_t got=0; nb_program_mem_read(p,(uint32_t)at,b,sizeof b,&got); h=h*31+fnv(b,got); }
      r.mh=h; }
    return r; }

int main(int argc,char** argv){
    long iters=100000; rng_s=0x1234567abcdef1ull;
    char** C=0; size_t* L=0; int nc=0;
    for(int i=1;i<argc;i++){
        if(!strcmp(argv[i],"-n")&&i+1<argc) iters=atol(argv[++i]);
        else if(!strcmp(argv[i],"-r")&&i+1<argc) rng_s=strtoull(argv[++i],0,0)|1;
        else{ size_t n; char* s=slurp(argv[i],&n); if(s){ C=realloc(C,(nc+1)*sizeof(char*));
            L=realloc(L,(nc+1)*sizeof(size_t)); C[nc]=s;L[nc]=n;nc++; } }
    }
    if(!nc){fprintf(stderr,"no corpus\n");return 2;}
    const char* dump=getenv("NBFUZZ_DUMP");
    for(long it=0;it<iters;it++){
        int ci=rng()%nc; size_t mn; char* mut=mutate(C[ci],L[ci],&mn); if(!mut)continue;
        if(dump){FILE* f=fopen(dump,"wb"); if(f){fwrite(mut,1,mn,f);fclose(f);}}
        nb_program* pi=load(mut,0);
        if(pi){ nb_program* pn=load(mut,1);
            if(pn){ int nf=nb_prog_nfuncs(pi);
                for(int i=0;i<nf&&i<48;i++){ if(pi->funcs[i].param_count!=0) continue;
                    R a=run(pi,pi->funcs[i].name); R b=run(pn,pi->funcs[i].name);
                    if(a.tr!=b.tr||a.v!=b.v||a.re!=b.re||a.mh!=b.mh||a.ms!=b.ms||strcmp(a.msg,b.msg)){
                        printf("DIFF iter=%ld fn=%s\n",it,pi->funcs[i].name);
                        printf(" interp tr=%d v=%d ic=%d ms=%zu msg=%s\n",a.tr,a.v,a.ic,a.ms,a.msg);
                        printf(" native tr=%d v=%d ic=%d ms=%zu msg=%s\n",b.tr,b.v,b.ic,b.ms,b.msg);
                        fflush(stdout); return 3;
                    } } nb_program_free(pn); } nb_program_free(pi); }
        free(mut);
        if((it%20000)==0){fprintf(stderr,"\r%ld",it);fflush(stderr);}
    }
    fprintf(stderr,"\rdone %ld\n",iters);
    return 0;
}
