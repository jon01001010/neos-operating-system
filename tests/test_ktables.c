/* test_ktables.c: the kernel's tables grow (kernel.c "Tunables").
 *
 * 5000 modules registered (installed modules, loaded at once here to
 * push the tables), 6 functions each; every one found by its module and
 * name, by name alone (kernel_provider), called; half unregistered and
 * registered again (entries reused, hashes rebuilt); then all gone. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "kernel.h"

#define N_MODS 5000
#define N_FNS  6

static int fails;
static void check(const char* what, int ok) {
    printf("  %-62s %s\n", what, ok ? "OK" : "FAILED");
    if (!ok) fails++;
}

static int f_id(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)a; (void)n;
    if (r) { r->t = WT_I32; r->v.i32 = (int32_t)(intptr_t)u; }
    return K_OK;
}

static int add(kernel_t* k, int i) {
    char m[32], f[48];
    snprintf(m, sizeof m, "mod%d", i);
    if (kernel_register_module(k, m, MODULE_DRIVER_INPROC, NULL) != K_OK) return 0;
    for (int j = 0; j < N_FNS; j++) {
        snprintf(f, sizeof f, "mod%d_f%d", i, j);
        if (kernel_register_function(k, m, f, NULL, 0, WT_I32, f_id, 0,
                                     (void*)(intptr_t)(i * 10 + j)) != K_OK) return 0;
    }
    /* one name every module has: found by module, many by name */
    if (kernel_register_function(k, m, "common", NULL, 0, WT_I32, f_id, 0,
                                 (void*)(intptr_t)(i * 10 + 9)) != K_OK) return 0;
    return kernel_mark_ready(k, m) == K_OK;
}

static int all_found(kernel_t* k, int from, int to, int step) {
    char m[32], f[48], who[32];
    for (int i = from; i < to; i += step) {
        snprintf(m, sizeof m, "mod%d", i);
        for (int j = 0; j < N_FNS; j++) {
            snprintf(f, sizeof f, "mod%d_f%d", i, j);
            wasm_val r = {0};
            if (kernel_call(k, m, f, NULL, 0, &r) != K_OK || r.v.i32 != i * 10 + j) return 0;
            if (kernel_provider(k, f, who, sizeof who) != 1 || strcmp(who, m)) return 0;
        }
        wasm_val r = {0};
        if (kernel_call(k, m, "common", NULL, 0, &r) != K_OK || r.v.i32 != i * 10 + 9) return 0;
    }
    return 1;
}

int main(void) {
    kernel_t* k = kernel_create();
    printf("kernel tables:\n");
    check("made", k != NULL);
    if (!k) return 1;
    int ok = 1;
    for (int i = 0; i < N_MODS && ok; i++) ok = add(k, i);
    check("5000 modules, 35000 functions registered", ok);
    check("every function found by module and name, and by name alone", all_found(k, 0, N_MODS, 1));
    char who[32];
    check("a name all have: 5000 providers, the first registered named",
          kernel_provider(k, "common", who, sizeof who) == N_MODS && !strcmp(who, "mod0"));
    check("a module twice is refused", kernel_register_module(k, "mod7", MODULE_DRIVER_INPROC, NULL) == K_ERR_DUPLICATE);
    ok = 1;
    char m[32];
    for (int i = 0; i < N_MODS && ok; i += 2) {
        snprintf(m, sizeof m, "mod%d", i);
        ok = kernel_unregister_module(k, m) == K_OK;
    }
    check("half unregistered", ok);
    wasm_val r = {0};
    check("a gone module's function is gone",
          kernel_call(k, "mod0", "mod0_f0", NULL, 0, &r) != K_OK &&
          kernel_provider(k, "mod0_f0", who, sizeof who) == 0);
    check("the other half still found", all_found(k, 1, N_MODS, 2));
    ok = 1;
    for (int i = 0; i < N_MODS && ok; i += 2) ok = add(k, i);
    check("registered again (entries reused)", ok);
    check("all found again", all_found(k, 0, N_MODS, 1));
    ok = 1;
    for (int i = 0; i < N_MODS && ok; i++) {
        snprintf(m, sizeof m, "mod%d", i);
        ok = kernel_unregister_module(k, m) == K_OK;
    }
    check("all unregistered", ok && kernel_provider(k, "common", who, sizeof who) == 0);
    kernel_destroy(k);
    printf(fails ? "kernel tables: %d FAILED\n" : "kernel tables: all checks pass\n", fails);
    return fails != 0;
}
