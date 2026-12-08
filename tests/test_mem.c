#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
void* k_memcpy(void*, const void*, size_t); void* k_memmove(void*, const void*, size_t); void* k_memset(void*, int, size_t);
/* test_mem.c — the kernel's memcpy, memmove and memset (lib/mem.c,
 * built here under other names) against the C library: random sizes,
 * alignments and overlaps. */
int main(void){ static uint8_t a[600], b[600], ref[600]; int bad=0; srand(1);
 for(int t=0;t<200000;t++){ for(int i=0;i<600;i++){a[i]=rand();} memcpy(b,a,600); memcpy(ref,a,600);
  int n=rand()%260, so=rand()%300, dof=rand()%300, op=rand()%3;
  if(op==0){ k_memcpy(b+dof,a+so,n); memmove(ref+dof,a+so,n);} 
  else if(op==1){ k_memmove(b+dof,b+so,n); memmove(ref+dof,ref+so,n);} 
  else { int c=rand(); k_memset(b+dof,c,n); memset(ref+dof,c,n);} 
  if(memcmp(b,ref,600)){ bad++; if(bad<5) printf("mismatch op %d n %d so %d d %d\n",op,n,so,dof);} }
 printf("%s (%d)\n", bad?"FAIL":"all OK", bad); return bad!=0; }
