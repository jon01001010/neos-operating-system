#include <stdio.h>
#include <stdint.h>
extern int js_intern_literal(const char *bytes, int len);
extern int make_user_len(void);
extern int user_age(void);
extern int user_first_char(void);
extern int compare_names(void);

static const char *L[] = { "alice", "bob", "carol", "dave" };
static const int  LL[] = { 5, 3, 5, 4 };

int main(void) {
    for (int i = 0; i < 4; i++) js_intern_literal(L[i], LL[i]);
    printf("make_user_len() = %d (expect 5)\n", make_user_len());
    printf("user_age() = %d (expect 42)\n", user_age());
    printf("user_first_char() = %d (expect %d 'c')\n", user_first_char(), 'c');
    printf("compare_names() = %d (expect 1)\n", compare_names());
    return 0;
}
