/* test_wasm_semantics.c — the NB runtime must give the same results as
 * WASM for every instruction, since each NB mnemonic is one WASM opcode.
 * Covers the cases where signed/unsigned, width or scope matter. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"

static const char src[] =
"// name: wasmsem\n// memory: 1\n"
"global counter 5\n"
"export func g_set\n  param v\n  get v\n  global_set counter\nend\n"
"export func g_get -> i32\n  param unused\n  global_get counter\nend\n"
"export func shru -> i32\n  param a\n  get a\n  push 28\n  shr_u\nend\n"
"export func ltu -> i32\n  param a\n  get a\n  push 5\n  lt_u\nend\n"
"export func geu -> i32\n  param a\n  get a\n  push 5\n  ge_u\nend\n"
"export func divu -> i32\n  param a\n  get a\n  push 2\n  div_u\nend\n"
"export func modu -> i32\n  param a\n  get a\n  push 10\n  mod_u\nend\n"
"export func ld16 -> i32\n  param a\n  push 0\n  get a\n  store\n  push 0\n  load16\nend\n"
"export func st16 -> i32\n  param a\n  push 0\n  push -1\n  store\n  push 0\n  get a\n  store16\n  push 0\n  load\nend\n"
"export func offs -> i32\n  param a\n  push 4\n  get a\n  store 4\n  push 8\n  load\nend\n"
"export func sel -> i32\n  param c\n  push 11\n  push 22\n  get c\n  select\nend\n"
"export func fab -> f32\n  param x f32\n  get x\n  fabs\nend\n"
"export func fsq -> f32\n  param x f32\n  get x\n  fsqrt\nend\n"
"export func fmn -> f32\n  param x f32\n  get x\n  pushf 1.5\n  fmin\nend\n"
"export func fmx -> f32\n  param x f32\n  get x\n  pushf 1.5\n  fmax\nend\n"
"export func f2 -> i32\n  param x f32\n  get x\n  f2i\nend\n"
"export func modneg -> i32\n  param a\n  get a\n  push -1\n  mod\nend\n"
"export func divneg -> i32\n  param a\n  get a\n  push -1\n  div\nend\n";

static nb_program* prog;
static int fails;

static int32_t call(const char* fn, int32_t a, int* trapped) {
    nb_interp_result r = nb_interp_call(prog, fn, &a, 1, NULL);
    if (trapped) *trapped = r.trapped;
    return r.value;
}
static int32_t fbits(float f) { int32_t b; memcpy(&b, &f, 4); return b; }

static void expect(const char* what, int32_t got, int32_t want) {
    int ok = got == want;
    if (!ok) fails++;
    printf("  %-34s %s (got %d, want %d)\n", what, ok ? "OK" : "FAIL", got, want);
}

int main(void) {
    nb_module* m = nb_parse(src, "wasmsem");
    if (!m || nb_module_error_count(m)) { printf("parse fail\n"); return 1; }
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    if (!bc) { printf("emit fail\n"); return 1; }
    prog = nb_program_link(bc, NULL, 0);
    if (!prog) { printf("link fail\n"); return 1; }

    int t = 0;
    expect("global initial value",        call("g_get", 7, NULL), 5);
    call("g_set", 1234, NULL);
    expect("global survives across calls", call("g_get", 7, NULL), 1234);
    expect("shr_u 0x80000000 >> 28",      call("shru", INT32_MIN, NULL), 8);
    expect("lt_u  0xFFFFFFFF < 5",        call("ltu", -1, NULL), 0);
    expect("ge_u  0xFFFFFFFF >= 5",       call("geu", -1, NULL), 1);
    expect("div_u 0xFFFFFFFE / 2",        call("divu", -2, NULL), 2147483647);
    expect("mod_u 0xFFFFFFFF % 10",       call("modu", -1, NULL), 5);
    expect("load16 of 0x12345678",        call("ld16", 0x12345678, NULL), 0x5678);
    expect("store16 keeps upper bytes",   call("st16", 0x1234, NULL), (int32_t)0xFFFF1234);
    expect("store/load offset operand",   call("offs", 77, NULL), 77);
    expect("select true",                 call("sel", 1, NULL), 11);
    expect("select false",                call("sel", 0, NULL), 22);
    expect("fabs(-2.5)",                  call("fab", fbits(-2.5f), NULL), fbits(2.5f));
    expect("fsqrt(9)",                    call("fsq", fbits(9.0f), NULL), fbits(3.0f));
    expect("fmin(4, 1.5)",                call("fmn", fbits(4.0f), NULL), fbits(1.5f));
    expect("fmax(4, 1.5)",                call("fmx", fbits(4.0f), NULL), fbits(4.0f));
    expect("f2i saturates high",          call("f2", fbits(3e10f), NULL), INT32_MAX);
    expect("f2i saturates low",           call("f2", fbits(-3e10f), NULL), INT32_MIN);
    expect("INT_MIN mod -1 is 0",         call("modneg", INT32_MIN, NULL), 0);
    call("divneg", INT32_MIN, &t);
    expect("INT_MIN div -1 traps",        t, 1);

    nb_program_free(prog);
    printf("wasm semantics: %s\n", fails ? "FAILED" : "all OK");
    return fails ? 1 : 0;
}
