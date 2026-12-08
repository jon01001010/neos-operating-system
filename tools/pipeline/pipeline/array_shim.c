/* array_shim.c — pipeline-land stand-in for substrate array.nb
 *
 * Implements the same exported names as array.nb but backed by libc.
 * The JS-derived module calls these by name; on real NEos these resolve
 * against array.nb instead.
 *
 * Arrays are referenced by id (1-based; 0 = invalid). Each array is a
 * heap-allocated header { len, cap, data[] } where data is contiguous
 * i32 elements.
 */
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    int len;
    int cap;
    int *data;
} Arr;

#define MAX_ARRS 1024
static Arr g_arrs[MAX_ARRS];
static int g_count = 0;

void arr_init(void) { g_count = 0; }

int arr_new(int cap) {
    if (g_count >= MAX_ARRS) return 0;
    if (cap < 4) cap = 4;
    int id = g_count++;
    g_arrs[id].len = 0;
    g_arrs[id].cap = cap;
    g_arrs[id].data = (int*)malloc(sizeof(int) * (size_t)cap);
    return id;
}

static void grow(int id) {
    Arr *a = &g_arrs[id];
    a->cap *= 2;
    a->data = (int*)realloc(a->data, sizeof(int) * (size_t)a->cap);
}

void arr_set(int id, int idx, int val) {
    if (id < 0 || id >= g_count) return;
    Arr *a = &g_arrs[id];
    if (idx < 0 || idx >= a->len) return;
    a->data[idx] = val;
}

int arr_get(int id, int idx) {
    if (id < 0 || id >= g_count) return 0;
    Arr *a = &g_arrs[id];
    if (idx < 0 || idx >= a->len) return 0;
    return a->data[idx];
}

int arr_len(int id) {
    if (id < 0 || id >= g_count) return 0;
    return g_arrs[id].len;
}

void arr_push(int id, int val) {
    if (id < 0 || id >= g_count) return;
    Arr *a = &g_arrs[id];
    if (a->len >= a->cap) grow(id);
    a->data[a->len++] = val;
}

int arr_pop(int id) {
    if (id < 0 || id >= g_count) return 0;
    Arr *a = &g_arrs[id];
    if (a->len == 0) return 0;
    return a->data[--a->len];
}

void arr_fill(int id, int val) {
    if (id < 0 || id >= g_count) return;
    Arr *a = &g_arrs[id];
    for (int i = 0; i < a->len; i++) a->data[i] = val;
}
