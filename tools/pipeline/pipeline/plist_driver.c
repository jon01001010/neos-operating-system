#include <stdio.h>
extern void arr_init(void);
extern int make_squares(int n);
extern int first_n_sum(int n);
extern int list_len_check(void);
extern int append_growth(void);

int main(void) {
    arr_init();
    /* make_squares(5): sq=[0,1,4,9,16], total = 30 */
    printf("make_squares(5) = %d (expect 30)\n", make_squares(5));
    /* first_n_sum(4): lst[0..3] = 1+2+3+4 = 10 */
    printf("first_n_sum(4) = %d (expect 10)\n", first_n_sum(4));
    printf("list_len_check() = %d (expect 4)\n", list_len_check());
    printf("append_growth() = %d (expect 10)\n", append_growth());
    return 0;
}
