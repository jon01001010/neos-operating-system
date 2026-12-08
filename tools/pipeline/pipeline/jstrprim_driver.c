#include <stdio.h>
extern int js_intern_literal(const char *bytes, int len);
extern int fromchar_a(void);
extern int fromchar_a_byte(void);
extern int parse_42(void);
extern int parse_negative(void);
extern int tostring_len(void);
extern int tostring_byte(void);
extern int slice_len(void);
extern int slice_byte(void);
extern int roundtrip(void);

static const char *L[] = { "42", "-7", "hello world", "256" };
static const int LL[] = { 2, 2, 11, 3 };

int main(void) {
    for (int i = 0; i < 4; i++) js_intern_literal(L[i], LL[i]);
    printf("fromchar_a() = %d (expect 1)\n", fromchar_a());
    printf("fromchar_a_byte() = %d (expect 65)\n", fromchar_a_byte());
    printf("parse_42() = %d (expect 42)\n", parse_42());
    printf("parse_negative() = %d (expect -7)\n", parse_negative());
    printf("tostring_len() = %d (expect 3)\n", tostring_len());
    printf("tostring_byte() = %d (expect 49)\n", tostring_byte());
    printf("slice_len() = %d (expect 5)\n", slice_len());
    printf("slice_byte() = %d (expect 119)\n", slice_byte());
    printf("roundtrip() = %d (expect 3)\n", roundtrip());
    return 0;
}
