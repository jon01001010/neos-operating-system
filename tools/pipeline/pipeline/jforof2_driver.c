#include <stdio.h>
extern void arr_init(void);
extern int find_first_big(void);
extern int sum_evens(void);
extern int break_at_3(void);

int main(void) {
    arr_init();
    printf("find_first_big = %d (expect 9)\n", find_first_big());
    printf("sum_evens      = %d (expect 12)\n", sum_evens());
    printf("break_at_3     = %d (expect 2)\n", break_at_3());
    return 0;
}
