#include <stdio.h>
extern void arr_init(void);
extern int arr_new(int cap);
extern void arr_push(int id, int val);
extern int arr_len(int id);
extern int arr_get(int id, int idx);
extern int squares(int arr);
extern int product(int arr);
extern int count_evens(int arr);
extern int within(int arr, int lo, int hi);
extern int offset_all(int arr, int base);
extern int chain_demo(int arr);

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

    int a1[] = {1, 2, 3, 4};
    int id1 = mk(a1, 4);
    show("squares([1,2,3,4])", squares(id1));     /* [1,4,9,16] */

    int a2[] = {1, 2, 3, 4};
    int id2 = mk(a2, 4);
    printf("product([1,2,3,4]) = %d (expect 24)\n", product(id2));

    int a3[] = {1, 2, 3, 4, 5, 6, 7, 8};
    int id3 = mk(a3, 8);
    printf("count_evens(1..8) = %d (expect 4)\n", count_evens(id3));

    int a4[] = {1, 5, 10, 15, 20};
    int id4 = mk(a4, 5);
    show("within(.., 5, 15)", within(id4, 5, 15));   /* [5,10,15] */

    int a5[] = {1, 2, 3};
    int id5 = mk(a5, 3);
    show("offset_all([1,2,3], 5)", offset_all(id5, 5));  /* base=5, bias=10, +15 each → [16,17,18] */

    int a6[] = {1, 2, 3, 4, 5};
    int id6 = mk(a6, 5);
    /* map +10 → [11,12,13,14,15]; filter >15 → []; sum → 0 */
    /* Wait: filter >15 means strictly greater. 11..15: none > 15. sum = 0. */
    /* Let me re-check: chain_demo uses map +10, filter >15 (strict), so >15 = none. Sum = 0. */
    printf("chain_demo([1..5]) = %d (expect 0)\n", chain_demo(id6));

    int a7[] = {1, 2, 3, 4, 5, 6};
    int id7 = mk(a7, 6);
    /* +10 → [11..16]; filter >15 → [16]; sum = 16 */
    printf("chain_demo([1..6]) = %d (expect 16)\n", chain_demo(id7));

    return 0;
}
