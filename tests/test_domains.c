/* test_domains.c: the kernel's domains (kernel.h "Domains").
 *
 * Fail-safe defaults: an NB module starts with nobody's rights (domain
 * 0) and sees nothing but itself; the system is a random number made at
 * each boot, never 0. A module from elsewhere is put in a domain of its
 * own: from inside its own call it must not find or call a system
 * function by name, however well it knows the name; it may call what was
 * shared with it and its own functions; it may not move itself into the
 * system or share anything. The system sees everything, and a name both
 * use still means the system's for the system. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "kernel.h"

static kernel_t* K;
static int g_power;
static int fails;
static uint32_t SYS, DPAGE, DOTHER;

static int n_power(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u; (void)a; (void)n;
    g_power++;
    if (r) { r->t = WT_I32; r->v.i32 = 7; }
    return K_OK;
}
static int n_api(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u; (void)a; (void)n;
    if (r) { r->t = WT_I32; r->v.i32 = 11; }
    return K_OK;
}

static void check(const char* what, int ok) {
    printf("  %-62s %s\n", what, ok ? "OK" : "FAILED");
    if (!ok) fails++;
}

/* The app modules' code: instance is the module's name, the index which
 * of its functions runs. */
static int invoker(void* ctx, void* instance, uint32_t idx,
                   const wasm_val* args, int n_args, wasm_val* res) {
    (void)ctx; (void)args; (void)n_args;
    const char* who = (const char*)instance;
    wasm_val r = {0};
    char mod[64] = "";
    int before = g_power;
    if (!strcmp(who, "orphan") && idx == 0) {        /* never placed: domain 0 */
        check("nobody (0): host_power is not found by name",
              kernel_provider(K, "host_power", mod, sizeof mod) == 0);
        check("nobody (0): a call to it does not exist",
              kernel_call(K, "sys", "host_power", NULL, 0, &r) == K_ERR_NO_SUCH_FN && g_power == before);
        check("nobody (0): not even a shared-with-all function",
              kernel_call(K, "sys", "page_api", NULL, 0, &r) == K_ERR_NO_SUCH_FN);
        check("nobody (0): nor another module's (clock's now)",
              kernel_call(K, "clock", "now", NULL, 0, &r) == K_ERR_NO_SUCH_FN);
        check("nobody (0): its own function, yes",
              kernel_call(K, "orphan", "orphan_self", NULL, 0, &r) == K_OK);
        check("nobody (0): may not change any other module",
              kernel_write_check(K, "clock", 1) == K_ERR_REFUSED &&
              kernel_write_check(K, "page", 1) == K_ERR_REFUSED);
        check("nobody (0): may change itself", kernel_write_check(K, "orphan", 1) == K_OK);
        check("nobody (0): it cannot place itself", kernel_set_domain(K, "orphan", DPAGE) == K_ERR_REFUSED);
        check("nobody (0): not the system (trust and the like refuse it)", kernel_caller_is_system(K) == 0);
        check("nobody (0): it cannot make a domain", kernel_new_domain(K) == 0);
        if (res) { res->t = WT_I32; res->v.i32 = 1; }
        return K_OK;
    }
    if (!strcmp(who, "page") && idx == 0) {          /* page_run */
        check("page: host_power is not found by name",
              kernel_provider(K, "host_power", mod, sizeof mod) == 0);
        check("page: a call to sys.host_power does not exist for it",
              kernel_call(K, "sys", "host_power", NULL, 0, &r) == K_ERR_NO_SUCH_FN &&
              g_power == before);
        check("page: kernel_post to it does not exist either",
              kernel_post(K, "sys", "host_power", NULL, 0, 0) == K_ERR_NO_SUCH_FN &&
              g_power == before);
        check("page: page_api, shared with its domain, is found",
              kernel_provider(K, "page_api", mod, sizeof mod) == 1 && !strcmp(mod, "sys"));
        r.v.i32 = 0;
        check("page: and works",
              kernel_call(K, "sys", "page_api", NULL, 0, &r) == K_OK && r.v.i32 == 11);
        check("page: its own `now` is the one it finds",
              kernel_provider(K, "now", mod, sizeof mod) == 1 && !strcmp(mod, "page"));
        check("page: it cannot move itself (not even to a number it guessed)",
              kernel_set_domain(K, "page", SYS) == K_ERR_REFUSED &&
              kernel_set_domain(K, "page", 0) == K_ERR_REFUSED && kernel_domain(K, "page") == DPAGE);
        check("page: it cannot share host_power with itself",
              kernel_share(K, "sys", "host_power", DPAGE) == K_ERR_REFUSED);
        check("page: it cannot make a domain", kernel_new_domain(K) == 0);
        check("page: may change its own module (footer, blocks)",
              kernel_write_check(K, "page", 1) == K_OK);
        check("page: may change a module of its own domain (page2)",
              kernel_write_check(K, "page2", 1) == K_OK);
        check("page: may not change a system module (clock)",
              kernel_write_check(K, "clock", 1) == K_ERR_REFUSED);
        check("page: may not change another domain's module (other)",
              kernel_write_check(K, "other", 1) == K_ERR_REFUSED);
        check("page: nor a module that does not exist",
              kernel_write_check(K, "nosuch", 1) == K_ERR_REFUSED);
        check("page: still nothing after trying",
              kernel_call(K, "sys", "host_power", NULL, 0, &r) == K_ERR_NO_SUCH_FN &&
              g_power == before);
        if (res) { res->t = WT_I32; res->v.i32 = 1; }
        return K_OK;
    }
    if (!strcmp(who, "other") && idx == 0) {         /* other_run */
        check("other page: page_api was shared with page's domain only",
              kernel_provider(K, "page_api", mod, sizeof mod) == 0);
        check("other page: page's functions (its domain) do not exist for it",
              kernel_call(K, "page", "now", NULL, 0, &r) == K_ERR_NO_SUCH_FN);
        if (res) { res->t = WT_I32; res->v.i32 = 1; }
        return K_OK;
    }
    if (res) { res->t = WT_I32; res->v.i32 = 0; }    /* any `now`, orphan_self */
    return K_OK;
}

int main(void) {
    K = kernel_create();
    kernel_domain_seed(K, 0x5eed1234u);   /* as the shell does, before any module */
    kernel_set_wasm_invoker(K, invoker, NULL);
    SYS = kernel_system_domain(K);
    check("C code (the shell, the kernel's own) is the system", kernel_caller_is_system(K) == 1);
    printf("domains:\n");
    check("the system's domain is a number, not 0 (nor NONE / ALL)",
          SYS != 0 && SYS != K_DOMAIN_NONE && SYS != K_DOMAIN_ALL);
    /* the kernel's services: registered by C, in the system domain */
    kernel_register_module(K, "sys", MODULE_DRIVER_INPROC, NULL);
    kernel_register_function(K, "sys", "host_power", NULL, 0, WT_I32, n_power, 0, NULL);
    kernel_register_function(K, "sys", "page_api", NULL, 0, WT_I32, n_api, 0, NULL);
    check("a service registered by C is in the system domain", kernel_domain(K, "sys") == SYS);
    /* NB modules: nobody's rights until placed */
    kernel_register_module(K, "clock", MODULE_APP, (void*)"clock");
    kernel_register_function(K, "clock", "now", NULL, 0, WT_I32, NULL, 1, NULL);
    kernel_register_module(K, "orphan", MODULE_APP, (void*)"orphan");
    kernel_register_function(K, "orphan", "orphan_run", NULL, 0, WT_I32, NULL, 0, NULL);
    kernel_register_function(K, "orphan", "orphan_self", NULL, 0, WT_I32, NULL, 1, NULL);
    kernel_register_module(K, "page", MODULE_APP, (void*)"page");
    kernel_register_function(K, "page", "page_run", NULL, 0, WT_I32, NULL, 0, NULL);
    kernel_register_function(K, "page", "now", NULL, 0, WT_I32, NULL, 1, NULL);
    kernel_register_module(K, "page2", MODULE_APP, (void*)"page2");
    kernel_register_module(K, "other", MODULE_APP, (void*)"other");
    kernel_register_function(K, "other", "other_run", NULL, 0, WT_I32, NULL, 0, NULL);
    kernel_mark_ready(K, "sys"); kernel_mark_ready(K, "clock"); kernel_mark_ready(K, "orphan");
    kernel_mark_ready(K, "page"); kernel_mark_ready(K, "other");
    check("an NB module starts with nobody's rights (0)",
          kernel_domain(K, "clock") == 0 && kernel_domain(K, "page") == 0);
    /* the shell places a card module in the system */
    check("system code places a card module in the system domain",
          kernel_set_domain(K, "clock", SYS) == K_OK && kernel_domain(K, "clock") == SYS);

    DPAGE = kernel_new_domain(K);
    DOTHER = kernel_new_domain(K);
    check("new domains: never 0, NONE, ALL or the system's; different",
          DPAGE && DOTHER && DPAGE != SYS && DOTHER != SYS && DPAGE != DOTHER &&
          DPAGE != K_DOMAIN_NONE && DPAGE != K_DOMAIN_ALL);
    {
        static uint32_t seen[1000];
        int ok = 1;
        for (int i = 0; i < 1000 && ok; i++) {
            seen[i] = kernel_new_domain(K);
            if (!seen[i] || seen[i] == SYS || seen[i] == K_DOMAIN_NONE || seen[i] == K_DOMAIN_ALL) ok = 0;
            for (int j = 0; j < i && ok; j++) if (seen[j] == seen[i]) ok = 0;
        }
        check("1000 more new domains: all different, none 0 or the system's", ok);
    }
    check("system code may set domains",
          kernel_set_domain(K, "page", DPAGE) == K_OK && kernel_set_domain(K, "other", DOTHER) == K_OK &&
          kernel_set_domain(K, "page2", DPAGE) == K_OK);
    check("the system may change any module",
          kernel_write_check(K, "page", 1) == K_OK && kernel_write_check(K, "clock", 1) == K_OK);
    check("and share a function with one domain",
          kernel_share(K, "sys", "page_api", DPAGE) == K_OK);
    check("sharing with nobody (0) is refused", kernel_share(K, "sys", "page_api", 0) == K_ERR_BAD_ARGS);
    check("only a system function can be shared",
          kernel_share(K, "page", "now", K_DOMAIN_ALL) == K_ERR_BAD_ARGS);
    check("NONE and ALL are not domains",
          kernel_set_domain(K, "page", K_DOMAIN_NONE) == K_ERR_BAD_ARGS &&
          kernel_set_domain(K, "page", K_DOMAIN_ALL) == K_ERR_BAD_ARGS);

    char mod[64] = "";
    wasm_val r = {0};
    check("system: `now` means the system's, though a page has one too",
          kernel_provider(K, "now", mod, sizeof mod) == 1 && !strcmp(mod, "clock"));
    check("system: a page's own function is still found by name",
          kernel_provider(K, "page_run", mod, sizeof mod) == 1 && !strcmp(mod, "page"));
    check("system: host_power works for the system",
          kernel_call(K, "sys", "host_power", NULL, 0, &r) == K_OK && g_power == 1);
    r.v.i32 = 0;
    check("system: runs orphan_run (nobody's domain)",
          kernel_call(K, "orphan", "orphan_run", NULL, 0, &r) == K_OK && r.v.i32 == 1);
    r.v.i32 = 0;
    check("system: runs page_run (in its own domain)",
          kernel_call(K, "page", "page_run", NULL, 0, &r) == K_OK && r.v.i32 == 1);
    r.v.i32 = 0;
    check("system: runs other_run (in its own domain)",
          kernel_call(K, "other", "other_run", NULL, 0, &r) == K_OK && r.v.i32 == 1);
    check("host_power ran once in all: only for the system", g_power == 1);
    {
        int ok = 1;
        for (uint32_t d = 1; d <= 7; d++) ok &= kernel_share(K, "sys", "host_power", 1000 + d) == K_OK;
        check("a function shared with 8 domains at most",
              ok && kernel_share(K, "sys", "host_power", DPAGE) == K_OK &&
              kernel_share(K, "sys", "host_power", 2000) == K_ERR_OOM);
        check("unsharing it clears the list",
              kernel_share(K, "sys", "host_power", K_DOMAIN_NONE) == K_OK);
    }
    check("sharing with every domain (ALL)", kernel_share(K, "sys", "page_api", K_DOMAIN_ALL) == K_OK);
    r.v.i32 = 0;
    check("and nobody (0) still cannot reach it",
          kernel_call(K, "orphan", "orphan_run", NULL, 0, &r) == K_OK && r.v.i32 == 1);
    kernel_destroy(K);
    printf("domains: %s\n", fails ? "FAILED" : "all checks pass");
    return fails != 0;
}
