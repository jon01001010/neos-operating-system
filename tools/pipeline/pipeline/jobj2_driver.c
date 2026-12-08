#include <stdio.h>
extern int dist_sq(int p);
extern int sum_xy(int p);
extern int pipeline(int a, int b);

int main(void) {
    int p = pipeline(3, 4);
    /* pipeline returns dist_sq(make_pt(3,4)) + sum_xy(make_pt(3,4))
       = (9+16) + (3+4) = 25 + 7 = 32 */
    printf("pipeline(3,4) = %d (expect 32)\n", p);
    printf("pipeline(5,12) = %d (expect %d)\n", pipeline(5,12), 25+144 + 5+12);
    return 0;
}
