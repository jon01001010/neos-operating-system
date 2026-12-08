#include <stdio.h>
extern void arr_init(void);
extern int arr_new(int cap);
extern void arr_push(int id, int val);
extern int arr_len(int id);
extern int arr_get(int id, int idx);
extern int double_all(int arr);
extern int sum_pos(int arr);
extern int with_capture(int arr, int factor);

static int mk(int *vals, int n) {
    int id = arr_new(n);
    for (int i = 0; i < n; i++) arr_push(id, vals[i]);
    return id;
}

static void show(const char *label, int id) {
    printf("%s = [", label);
    int n = arr_len(id);
    for (int i = 0; i < n; i++) printf("%d%s", arr_get(id, i), i + 1 < n ? "," : "");
    printf("]\n");
}

int main(void) {
    arr_init();

    int a1[] = {1, 2, 3, 4, 5};
    int id1 = mk(a1, 5);
    int doubled = double_all(id1);
    show("double_all([1..5])", doubled);  // expect [2,4,6,8,10]

    int a2[] = {-3, 1, -2, 5, -1, 4};
    int id2 = mk(a2, 6);
    printf("sum_pos([-3,1,-2,5,-1,4]) = %d (expect 10)\n", sum_pos(id2));

    int a3[] = {1, 2, 3};
    int id3 = mk(a3, 3);
    int times3 = with_capture(id3, 3);
    show("with_capture([1,2,3], 3)", times3);  // expect [3,6,9]

    return 0;
}
