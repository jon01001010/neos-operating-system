/* mcount.h: counted allocations for memstatic (forced into every file of
 * the NB core with -include): every malloc, calloc, realloc, strdup and
 * free goes through mcount.c, which keeps the bytes live and the peak. */
#ifndef MCOUNT_H
#define MCOUNT_H
#include <stdlib.h>
#include <string.h>
void* mc_malloc(size_t n);
void* mc_calloc(size_t n, size_t m);
void* mc_realloc(void* p, size_t n);
char* mc_strdup(const char* s);
char* mc_strndup(const char* s, size_t n);
void  mc_free(void* p);
#define malloc  mc_malloc
#define calloc  mc_calloc
#define realloc mc_realloc
#define strdup  mc_strdup
#define strndup mc_strndup
#define free    mc_free
#endif
