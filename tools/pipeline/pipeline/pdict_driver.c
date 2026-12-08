#include <stdio.h>
extern void hash_init(void);
extern int js_intern_literal(const char *bytes, int len);
extern int make_int_dict(void);
extern int dict_set_get(void);
extern int dict_count(void);
extern int dict_overwrite(void);
extern int dict_str_keys(void);
extern int dict_missing(void);

int main(void) {
    hash_init();
    js_intern_literal("a", 1);
    js_intern_literal("b", 1);
    js_intern_literal("c", 1);
    printf("make_int_dict   = %d (expect 200)\n", make_int_dict());
    printf("dict_set_get    = %d (expect 120)\n", dict_set_get());
    printf("dict_count      = %d (expect 4)\n", dict_count());
    printf("dict_overwrite  = %d (expect 999)\n", dict_overwrite());
    printf("dict_str_keys   = %d (expect 2)\n", dict_str_keys());
    printf("dict_missing    = %d (expect 0)\n", dict_missing());
    return 0;
}
