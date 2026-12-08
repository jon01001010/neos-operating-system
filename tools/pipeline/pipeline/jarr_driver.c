#include <stdio.h>
extern void arr_init(void);
extern int make_arr(void);
extern int sum_arr(int a);
extern int fill_squares(int n);
extern int double_idx(int a, int i);
extern int pop_one(int a);
extern int chained(void);
extern int squared_sum(int n);

int main(void) {
    arr_init();
    printf("make_arr() = %d (expect 3)\n", make_arr());
    printf("chained() = %d (expect 15)\n", chained());        /* 1+2+3+4+5 */
    printf("squared_sum(5) = %d (expect 30)\n", squared_sum(5)); /* 0+1+4+9+16 */
    return 0;
}
