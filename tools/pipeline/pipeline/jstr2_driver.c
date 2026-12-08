#include <stdio.h>
extern int js_intern_literal(const char *bytes, int len);
extern int test_charcodeat(void);
extern int test_charcodeat2(void);
extern int test_startswith_yes(void);
extern int test_startswith_no(void);
extern int test_endswith_yes(void);
extern int test_endswith_no(void);
extern int test_includes_yes(void);
extern int test_includes_no(void);
extern int test_indexof_yes(void);
extern int test_indexof_no(void);

/* The literal pool order MUST match the order in jstr2.nb.
 * From jstr2.nb's @js-string-literal annotations:
 *   0: "ABC"
 *   1: "hello world"
 *   2: "hello"
 *   3: "world"
 *   4: "lo wo"
 *   5: "xyz"
 */
int main(void) {
    js_intern_literal("ABC",         3);
    js_intern_literal("hello world", 11);
    js_intern_literal("hello",       5);
    js_intern_literal("world",       5);
    js_intern_literal("lo wo",       5);
    js_intern_literal("xyz",         3);

    printf("charCodeAt(0)='A' = %d (expect 65)\n", test_charcodeat());
    printf("charCodeAt(2)='C' = %d (expect 67)\n", test_charcodeat2());
    printf("startsWith hello= %d (expect 1)\n", test_startswith_yes());
    printf("startsWith world= %d (expect 0)\n", test_startswith_no());
    printf("endsWith world  = %d (expect 1)\n", test_endswith_yes());
    printf("endsWith hello  = %d (expect 0)\n", test_endswith_no());
    printf("includes 'lo wo'= %d (expect 1)\n", test_includes_yes());
    printf("includes xyz    = %d (expect 0)\n", test_includes_no());
    printf("indexOf  world  = %d (expect 6)\n", test_indexof_yes());
    printf("indexOf  xyz    = %d (expect -1)\n", test_indexof_no());
    return 0;
}
