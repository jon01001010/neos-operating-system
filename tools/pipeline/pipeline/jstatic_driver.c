#include <stdio.h>
extern int read_dim(void);
extern int from_origin(void);
extern int unit_check(void);
extern int call_inside_method(void);
extern int inherit_static(void);
extern int inherit_static_method(void);

int main(void) {
    printf("read_dim() = %d (expect 2)\n", read_dim());
    printf("from_origin() = %d (expect 0)\n", from_origin());
    printf("unit_check() = %d (expect 1)\n", unit_check());
    printf("call_inside_method() = %d (expect 12)\n", call_inside_method());
    printf("inherit_static() = %d (expect 3)\n", inherit_static());
    printf("inherit_static_method() = %d (expect 30)\n", inherit_static_method());
    return 0;
}
