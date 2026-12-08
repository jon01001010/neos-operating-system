#include <stdio.h>
extern int go(void);

int main(void) {
    /* B(3,4): x=3, y=4
       b.sum() = 3+4 = 7
       b.get_x() = 3 (inherited from A via forwarder)
       b.describe() = super.describe() + this.y = (3*10) + 4 = 34
       go() = 7 + 3 + 34 = 44 */
    printf("go() = %d (expect 44)\n", go());
    return 0;
}
