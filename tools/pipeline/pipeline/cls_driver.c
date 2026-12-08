#include <stdio.h>
extern int go(void);

int main(void) {
    /* go() = new Point(3,4).dist_sq() = 9+16 = 25 */
    printf("go() = %d (expect 25)\n", go());
    return 0;
}
