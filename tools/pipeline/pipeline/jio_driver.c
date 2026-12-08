#include <stdio.h>
extern int shape_area_circle(void);
extern int is_circle_circle(void);
extern int is_shape_circle(void);
extern int not_square(void);
extern int deep_chain(void);
extern int guard_pattern(void);

int main(void) {
    printf("shape_area_circle() = %d (expect 75)\n", shape_area_circle());
    printf("is_circle_circle() = %d (expect 1)\n", is_circle_circle());
    printf("is_shape_circle() = %d (expect 100)\n", is_shape_circle());
    printf("not_square() = %d (expect 0)\n", not_square());
    printf("deep_chain() = %d (expect 3)\n", deep_chain());
    printf("guard_pattern() = %d (expect 49)\n", guard_pattern());
    return 0;
}
