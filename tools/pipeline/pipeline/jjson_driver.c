#include <stdio.h>
extern int js_intern_literal(const char *bytes, int len);
extern void json_init(void);
extern int test_simple(void);
extern int test_nested(void);
extern int test_arr_len(void);
extern int test_arr_get(void);
extern int test_arithmetic(void);
extern int test_arr_iter(void);
extern int test_bool(void);
extern int test_typeof_int(void);
extern int test_typeof_obj(void);

int main(void) {
    json_init();
    /* literals must match @js-string-literal entries in jjson.nb */
    js_intern_literal("{\"port\": 8080}",                              14);
    js_intern_literal("{\"server\": {\"port\": 9000, \"name\": \"neos\"}}", 41);
    js_intern_literal("{\"items\": [10, 20, 30, 40, 50]}",              31);
    js_intern_literal("[100, 200, 300]",                                15);
    js_intern_literal("{\"a\": 10, \"b\": 32}",                          18);
    js_intern_literal("{\"nums\": [1, 2, 3, 4]}",                       22);
    js_intern_literal("{\"active\": true, \"stale\": false}",            32);
    js_intern_literal("{\"n\": 42}",                                     9);
    js_intern_literal("{\"x\": {\"y\": 1}}",                            15);
    /* property name literals */
    js_intern_literal("port",   4);
    js_intern_literal("server", 6);
    js_intern_literal("items",  5);
    js_intern_literal("a",      1);
    js_intern_literal("b",      1);
    js_intern_literal("nums",   4);
    js_intern_literal("active", 6);
    js_intern_literal("stale",  5);
    js_intern_literal("n",      1);
    js_intern_literal("x",      1);
    printf("test_simple     = %d (expect 8080)\n", test_simple());
    printf("test_nested     = %d (expect 9000)\n", test_nested());
    printf("test_arr_len    = %d (expect 5)\n",    test_arr_len());
    printf("test_arr_get    = %d (expect 200)\n",  test_arr_get());
    printf("test_arithmetic = %d (expect 42)\n",   test_arithmetic());
    printf("test_arr_iter   = %d (expect 10)\n",   test_arr_iter());
    printf("test_bool       = %d (expect 1)\n",    test_bool());
    printf("test_typeof_int = %d (expect 3)\n",    test_typeof_int());
    printf("test_typeof_obj = %d (expect 7)\n",    test_typeof_obj());
    return 0;
}
