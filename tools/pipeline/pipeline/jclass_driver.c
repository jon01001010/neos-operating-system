#include <stdio.h>
extern int dist_origin(int x, int y);
extern int chain_counts(void);
extern int move_and_sum(void);
extern int two_points(void);

int main(void) {
    printf("dist_origin(3,4) = %d (expect 25)\n", dist_origin(3, 4));
    printf("dist_origin(5,12) = %d (expect 169)\n", dist_origin(5, 12));
    printf("chain_counts() = %d (expect 12)\n", chain_counts());
    printf("move_and_sum() = %d (expect 8)\n", move_and_sum());
    printf("two_points() = %d (expect 194)\n", two_points());
    return 0;
}
