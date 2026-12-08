/* p16: a 200-case switch kept as a br_table (one WebAssembly block a
 * case: NB allows 32 nested blocks), with some cases falling through */
static volatile int sink;
#define C(n) case n: sink = n * 7 + 1; return sink + n;
#define T(n) C(n##0) C(n##1) C(n##2) C(n##3) C(n##4) C(n##5) C(n##6) C(n##7) C(n##8) C(n##9)
int huge(int c) {
    switch (c) {
    C(0) C(1) C(2) C(3) C(4) C(5) C(6) C(7) C(8) C(9)
    T(1) T(2) T(3) T(4) T(5) T(6) T(7) T(8) T(9) T(10) T(11) T(12) T(13) T(14) T(15) T(16) T(17) T(18) T(19)
    default: return -1;
    }
}
/* cases that fall into each other, and a sparse switch */
int fall(int c) {
    int r = 0;
    switch (c) {
    case 0: r += 1; sink = r;
    case 1: r += 10; sink = r;
    case 2: r += 100; sink = r; break;
    case 3: r += 1000; sink = r;
    case 4: r += 10000; sink = r; break;
    case 5: case 6: r = -5; sink = r; break;
    default: r = 7;
    }
    return r;
}
int sparse(int c) {
    switch (c) {
    case -100: return 1;
    case 7: return 2;
    case 1000: return 3;
    case 65536: return 4;
    case 12345678: return 5;
    }
    return 0;
}
