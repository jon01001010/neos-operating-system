#include <stdio.h>
extern void arr_init(void);
extern int arr_indexof_yes(void);
extern int arr_indexof_no(void);
extern int arr_includes_yes(void);
extern int arr_includes_no(void);
extern int arr_slice_len(void);
extern int arr_slice_first(void);
extern int arr_slice_last(void);
extern int arr_concat_len(void);
extern int arr_concat_mid(void);
extern int arr_reverse_first(void);
extern int arr_reverse_last(void);
extern int arr_sort_first(void);
extern int arr_sort_last(void);

int main(void) {
    arr_init();
    printf("indexOf(20)  = %d (expect 1)\n", arr_indexof_yes());
    printf("indexOf(99)  = %d (expect -1)\n", arr_indexof_no());
    printf("includes(30) = %d (expect 1)\n", arr_includes_yes());
    printf("includes(99) = %d (expect 0)\n", arr_includes_no());
    printf("slice.len    = %d (expect 3)\n", arr_slice_len());
    printf("slice[0]     = %d (expect 2)\n", arr_slice_first());
    printf("slice[2]     = %d (expect 4)\n", arr_slice_last());
    printf("concat.len   = %d (expect 5)\n", arr_concat_len());
    printf("concat[2]    = %d (expect 3)\n", arr_concat_mid());
    printf("reverse[0]   = %d (expect 4)\n", arr_reverse_first());
    printf("reverse[3]   = %d (expect 1)\n", arr_reverse_last());
    printf("sort[0]      = %d (expect 1)\n", arr_sort_first());
    printf("sort[4]      = %d (expect 5)\n", arr_sort_last());
    return 0;
}
