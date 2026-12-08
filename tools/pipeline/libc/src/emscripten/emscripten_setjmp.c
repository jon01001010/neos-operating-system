/*
 * Copyright 2021 The Emscripten Authors.  All rights reserved.
 * Emscripten is available under two separate licenses, the MIT license and the
 * University of Illinois/NCSA Open Source License.  Both these licenses can be
 * found in the LICENSE file.
 *
 * (MIT licence: Permission is hereby granted, free of charge, to any person
 * obtaining a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including without
 * limitation the rights to use, copy, modify, merge, publish, distribute,
 * sublicense, and/or sell copies of the Software, and to permit persons to
 * whom the Software is furnished to do so, subject to the following
 * conditions: The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software. THE
 * SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND.)
 *
 * NEos (tools/pipeline, part 8): Emscripten's setjmp/longjmp support for
 * clang's lowering `-mllvm -enable-emscripten-sjlj` (LLVM 18's protocol:
 * saveSetjmp/testSetjmp with a table the function mallocs), from
 * Emscripten's system/lib/compiler-rt/emscripten_setjmp.c and
 * emscripten_exception_builtins.c (__THREW__, __threwValue, setThrew),
 * and getTempRet0/setTempRet0 (Emscripten's stack_ops). One change, the
 * NEos part: Emscripten's emscripten_longjmp ends by throwing a JavaScript
 * exception (_emscripten_throw_longjmp); here it only sets __THREW__ and
 * returns, and the translator (tools/pipeline/wasm2nb_neos.js) makes every
 * function that can reach it return at once after such a call while
 * __THREW__ is set, back to the nearest invoke_* (which it also writes),
 * where LLVM's code asks testSetjmp which setjmp returns. */
#include <stdint.h>
#include <stdlib.h>

// 0 - Nothing thrown
// Other values - jmpbuf pointer in the case that longjmp was thrown
uintptr_t __THREW__ = 0;
int __threwValue = 0;

void setThrew(uintptr_t threw, int value) {
  if (__THREW__ == 0) {
    __THREW__ = threw;
    __threwValue = value;
  }
}

static uint32_t tempRet0;

uint32_t getTempRet0(void) {
  return tempRet0;
}

void setTempRet0(uint32_t value) {
  tempRet0 = value;
}

static uintptr_t setjmpId = 0;

typedef struct TableEntry {
  uintptr_t id;
  uint32_t label;
} TableEntry;

TableEntry* saveSetjmp(uintptr_t* env, uint32_t label, TableEntry* table, uint32_t size) {
  // Not particularly fast: slow table lookup of setjmpId to label. But setjmp
  // prevents relooping anyhow, so slowness is to be expected. And typical case
  // is 1 setjmp per invocation, or less.
  uint32_t i = 0;
  setjmpId++;
  *env = setjmpId;
  while (i < size) {
    if (table[i].id == 0) {
      table[i].id = setjmpId;
      table[i].label = label;
      // prepare next slot
      table[i + 1].id = 0;
      setTempRet0(size);
      return table;
    }
    i++;
  }
  // grow the table
  size *= 2;
  table = (TableEntry*)realloc(table, sizeof(TableEntry) * (size + 1));
  table = saveSetjmp(env, label, table, size);
  setTempRet0(size);
  return table;
}

uint32_t testSetjmp(uintptr_t id, TableEntry* table, uint32_t size) {
  uint32_t i = 0;
  while (i < size) {
    uintptr_t curr = table[i].id;
    if (curr == 0) break;
    if (curr == id) {
      return table[i].label;
    }
    i++;
  }
  return 0;
}

void emscripten_longjmp(uintptr_t env, int val) {
  // C standard:
  //   The longjmp function cannot cause the setjmp macro to return
  //   the value 0; if val is 0, the setjmp macro returns the value 1.
  if (val == 0) {
    val = 1;
  }
  setThrew(env, val);
  // (Emscripten: _emscripten_throw_longjmp(); NEos: return, the
  // translator unwinds while __THREW__ is set)
}
