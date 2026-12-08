#include <stdio.h>
extern int __closure_0(int, int, int);
extern int __closure_1(int, int, int);
extern int __closure_2(int, int, int);
extern int __closure_3(int, int, int);
extern int __closure_4(int, int, int);
extern void register_closure(const char *name, int (*fn)(int,int,int));
extern int test_2arg(void);
extern int test_no_capture(void);
extern int test_apply(void);
extern int test_linear(void);

int main(void){
    register_closure("__closure_0", __closure_0);
    register_closure("__closure_1", __closure_1);
    register_closure("__closure_2", __closure_2);
    register_closure("__closure_3", __closure_3);
    register_closure("__closure_4", __closure_4);
    printf("test_2arg       = %d (expect 19)\n", test_2arg());
    printf("test_no_capture = %d (expect 42)\n", test_no_capture());
    printf("test_apply      = %d (expect 42)\n", test_apply());
    printf("test_linear     = %d (expect 35)\n", test_linear());
    return 0;
}
