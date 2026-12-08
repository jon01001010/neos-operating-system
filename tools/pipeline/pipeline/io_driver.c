#include <stdio.h>
extern int check_b(void);
extern int check_a(void);
extern int check_other(void);

int main(void) {
    printf("check_b() = %d (expect 1)\n", check_b());
    printf("check_a() = %d (expect 1)\n", check_a());
    printf("check_other() = %d (expect 0)\n", check_other());
    return 0;
}
