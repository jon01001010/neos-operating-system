#include <stdio.h>
extern void arr_init(void);
extern int js_intern_literal(const char *bytes, int len);
extern int sum_arr(void);
extern int product_arr(void);
extern int count_arr(void);
extern int sum_chars(void);

int main(void) {
    arr_init();
    js_intern_literal("ABC", 3);
    printf("sum_arr     = %d (expect 15)\n", sum_arr());
    printf("product_arr = %d (expect 24)\n", product_arr());
    printf("count_arr   = %d (expect 4)\n", count_arr());
    printf("sum_chars   = %d (expect 198)\n", sum_chars());
    return 0;
}
