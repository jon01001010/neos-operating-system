#include <stdio.h>
extern int sq(int);
extern int fact(int);
extern int sum_range(int, int);
extern float hypot2(float, float);
extern int classify(int);
extern int gcd(int, int);

int main(void) {
    printf("sq(7) = %d (expect 49)\n", sq(7));
    printf("fact(5) = %d (expect 120)\n", fact(5));
    printf("sum_range(1,10) = %d (expect 55)\n", sum_range(1, 10));
    printf("hypot2(3,4) = %g (expect 25)\n", hypot2(3.0f, 4.0f));
    printf("classify(-3) = %d (expect -1)\n", classify(-3));
    printf("classify(0) = %d (expect 0)\n", classify(0));
    printf("classify(5) = %d (expect 1)\n", classify(5));
    printf("gcd(12,18) = %d (expect 6)\n", gcd(12, 18));
    return 0;
}
