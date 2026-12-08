/* NEos (tools/pipeline/libc): the machine part of musl's jmp_buf, as each
 * of musl's arch/ folders has one. setjmp/longjmp are clang's Emscripten
 * lowering (-mllvm -enable-emscripten-sjlj, libc/src/neos/setjmp.c): a
 * jmp_buf holds only the number saveSetjmp gave its setjmp (env[0]); no
 * registers are saved, LLVM keeps the function's values itself. */
typedef unsigned long __jmp_buf[1];
