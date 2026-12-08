#include <stdio.h>
extern int go(void);

int main(void) {
    /* limit = 100 (Counter.MAX)
       zero = 0  (Counter.origin())
       sum = 12  (Counter.add(7,5))
       c.inc() x3 → 1, 2, 3
       100 + 0 + 12 + 3 = 115 */
    printf("go() = %d (expect 115)\n", go());
    return 0;
}
