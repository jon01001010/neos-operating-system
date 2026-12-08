#include <stdio.h>
extern int js_intern_literal(const char *bytes, int len);
extern int rep_3(void);
extern int rep_byte(void);
extern int up_len(void);
extern int up_byte(void);
extern int low_byte(void);
extern int trim_len(void);
extern int trim_byte(void);

int main(void) {
    js_intern_literal("ab", 2);
    js_intern_literal("Hello", 5);
    js_intern_literal("  hi  ", 6);
    printf("rep_3      = %d (expect 6)\n", rep_3());
    printf("rep_byte   = %d (expect 97)\n", rep_byte());
    printf("up_len     = %d (expect 5)\n", up_len());
    printf("up_byte    = %d (expect 69)\n", up_byte());
    printf("low_byte   = %d (expect 104)\n", low_byte());
    printf("trim_len   = %d (expect 2)\n", trim_len());
    printf("trim_byte  = %d (expect 104)\n", trim_byte());
    return 0;
}
