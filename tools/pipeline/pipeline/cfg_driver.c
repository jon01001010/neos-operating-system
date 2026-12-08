#include <stdio.h>
extern void arr_init(void);
extern int get_data(void);
extern int arr_get(int id, int idx);
extern int arr_len(int id);

/* shape 0: port:i32@0, name:str@4 (len/addr), limits:arr@12, debug:i32@16
 * total size: 20 */

int main(void) {
    arr_init();
    int addr = get_data();
    int *p = (int *)(long)addr;
    printf("port = %d (expect 8080)\n", p[0]);
    int name_len = p[1];
    printf("name.length = %d (expect 4)\n", name_len);
    int arr_id = p[3];
    int n = arr_len(arr_id);
    printf("limits.length = %d (expect 3)\n", n);
    int sum = 0;
    for (int i = 0; i < n; i++) sum += arr_get(arr_id, i);
    printf("sum(limits) = %d (expect 60)\n", sum);
    printf("debug = %d (expect 1)\n", p[4]);
    return 0;
}
