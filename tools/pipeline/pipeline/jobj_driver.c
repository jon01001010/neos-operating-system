#include <stdio.h>
#include <stdint.h>

extern int make_point(void);
extern int origin_dist_sq(int x, int y);
extern int modify_field(void);
extern int compound_field(void);

int main(void) {
    printf("make_point() = %d (expect 7)\n", make_point());
    printf("origin_dist_sq(3,4) = %d (expect 25)\n", origin_dist_sq(3, 4));
    printf("origin_dist_sq(5,12) = %d (expect 169)\n", origin_dist_sq(5, 12));
    printf("modify_field() = %d (expect 119)\n", modify_field());
    printf("compound_field() = %d (expect 16)\n", compound_field());
    return 0;
}
