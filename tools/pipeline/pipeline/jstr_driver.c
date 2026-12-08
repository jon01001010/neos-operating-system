#include <stdio.h>
#include <stdint.h>
#include <string.h>

extern int js_intern_literal(const char *bytes, int len);
extern int greet_len(void);
extern int ascii_first(int s_len, int s_addr);
extern int is_hello(int s_len, int s_addr);
extern int not_hello(int s_len, int s_addr);
extern int greet_world_len(void);
extern int greet_world_first(void);
extern int greet_world_last(void);

/* Literals from the .nb header, in order — must match the @js-string-literal
 * table emitted by js2nb. The harness registers them by index so
 * host_js_str_intern(0) returns "hello", etc.
 *
 * In a real deployment the kernel would parse the @js-string-literal lines
 * itself; here the test driver does it.
 */
static const char *LITS[] = { "hello", "hello, ", "world" };
static const int   LITLEN[] = { 5, 7, 5 };
#define NLIT (sizeof(LITS)/sizeof(LITS[0]))

int main(void) {
    /* Register the pool */
    for (int i = 0; i < (int)NLIT; i++) {
        int id = js_intern_literal(LITS[i], LITLEN[i]);
        if (id != i) {
            printf("intern mismatch: expected %d, got %d\n", i, id);
            return 1;
        }
    }

    printf("greet_len() = %d (expect 5)\n", greet_len());

    {
        const char *h = "hello";
        int r = ascii_first(5, (int)(intptr_t)h);
        printf("ascii_first(\"hello\") = %d (expect %d 'h')\n", r, 'h');
    }

    {
        const char *h = "hello", *w = "world";
        printf("is_hello(\"hello\") = %d (expect 1)\n", is_hello(5, (int)(intptr_t)h));
        printf("is_hello(\"world\") = %d (expect 0)\n", is_hello(5, (int)(intptr_t)w));
        printf("not_hello(\"hello\") = %d (expect 0)\n", not_hello(5, (int)(intptr_t)h));
        printf("not_hello(\"world\") = %d (expect 1)\n", not_hello(5, (int)(intptr_t)w));
    }

    printf("greet_world_len() = %d (expect 12 \"hello, world\")\n", greet_world_len());
    printf("greet_world_first() = %d (expect %d 'h')\n", greet_world_first(), 'h');
    printf("greet_world_last() = %d (expect %d 'd')\n", greet_world_last(), 'd');

    return 0;
}
