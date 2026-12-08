#include <stdio.h>
extern int __closure_0(int a0, int a1, int env);
extern int __closure_1(int a0, int a1, int env);
extern int test_adder(void);
extern int test_counter(void);
extern void register_closure(const char *name, int (*fn)(int, int, int));

int main(void) {
    register_closure("__closure_0", __closure_0);
    register_closure("__closure_1", __closure_1);
    printf("test_adder   = %d (expect 25)\n", test_adder());
    printf("test_counter = %d (expect 107)\n", test_counter());
    return 0;
}
