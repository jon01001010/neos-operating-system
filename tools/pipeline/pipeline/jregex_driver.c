#include <stdio.h>
extern int js_intern_literal(const char *bytes, int len);
extern void rx_init(void);
extern int test_literal_match(void);
extern int test_literal_no_match(void);
extern int test_digit_class(void);
extern int test_word_class(void);
extern int test_anchored_start(void);
extern int test_anchored_end(void);
extern int test_anchored_end_fail(void);
extern int test_dot_star(void);
extern int test_search(void);
extern int test_match_length(void);
extern int test_char_class(void);
extern int test_optional(void);

int main(void) {
    rx_init();
    /* literals from @js-string-literal section */
    js_intern_literal("hello world",        11);
    js_intern_literal("world",                5);
    js_intern_literal("hello",                5);
    js_intern_literal("xyz",                  3);
    js_intern_literal("user42 logged in",    16);
    js_intern_literal("\\d+",                 3);
    js_intern_literal("   ",                  3);
    js_intern_literal("\\w+",                 3);
    js_intern_literal("^hello",               6);
    js_intern_literal("world$",               6);
    js_intern_literal("hello$",               6);
    js_intern_literal("abc-def",              7);
    js_intern_literal("a.*f",                 4);
    js_intern_literal("skip 99 then 42",     15);
    js_intern_literal("alpha 12345 omega",   17);
    js_intern_literal("abc",                  3);
    js_intern_literal("[a-z]+",               6);
    js_intern_literal("color",                5);
    js_intern_literal("colou?r",              7);

    printf("literal_match     = %d (expect 1)\n", test_literal_match());
    printf("literal_no_match  = %d (expect 0)\n", test_literal_no_match());
    printf("digit_class       = %d (expect 1)\n", test_digit_class());
    printf("word_class        = %d (expect 0)\n", test_word_class());
    printf("anchored_start    = %d (expect 1)\n", test_anchored_start());
    printf("anchored_end      = %d (expect 1)\n", test_anchored_end());
    printf("anchored_end_fail = %d (expect 0)\n", test_anchored_end_fail());
    printf("dot_star          = %d (expect 1)\n", test_dot_star());
    printf("search            = %d (expect 5)\n", test_search());
    printf("match_length      = %d (expect 5)\n", test_match_length());
    printf("char_class        = %d (expect 3)\n", test_char_class());
    printf("optional          = %d (expect 1)\n", test_optional());
    return 0;
}
