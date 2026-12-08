/* Verify mem_base correctly offsets memory ops. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"

const char src[] =
    "// name: testmod\n"
    "// memory: 1\n"
    "export func write_at_zero\n"
    "  param val\n"
    "  push 0\n  get val\n  store\n"
    "end\n"
    "\n"
    "export func read_at_zero -> i32\n"
    "  push 0\n  load\n"
    "end\n";

int main(void) {
    nb_module* m = nb_parse(src, "testmod");
    if (!m) { fprintf(stderr, "parse fail\n"); return 1; }
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    if (!bc) { fprintf(stderr, "emit fail\n"); return 1; }
    nb_program* prog = nb_program_link(bc, NULL, 0);
    if (!prog) { fprintf(stderr, "link fail\n"); return 1; }

    nb_interp_result r;
    int32_t in42 = 42, in99 = 99;

    nb_program_set_mem_base(prog, 0);
    r = nb_interp_call(prog, "write_at_zero", &in42, 1, NULL);
    if (r.trapped) { fprintf(stderr, "T1 write trapped\n"); return 1; }
    r = nb_interp_call(prog, "read_at_zero", NULL, 0, NULL);
    fprintf(stderr, "Test 1: base=0 write 42, read back %d (expect 42) %s\n",
            r.value, r.value == 42 ? "OK" : "FAIL");

    nb_program_set_mem_base(prog, 1024);
    r = nb_interp_call(prog, "write_at_zero", &in99, 1, NULL);
    r = nb_interp_call(prog, "read_at_zero", NULL, 0, NULL);
    fprintf(stderr, "Test 2: base=1024 read at offset 0 = %d (expect 99) %s\n",
            r.value, r.value == 99 ? "OK" : "FAIL");

    nb_program_set_mem_base(prog, 0);
    r = nb_interp_call(prog, "read_at_zero", NULL, 0, NULL);
    fprintf(stderr, "Test 3: base=0 read at offset 0 = %d (expect 42) %s\n",
            r.value, r.value == 42 ? "OK" : "FAIL");

    nb_program_free(prog);
    return 0;
}
