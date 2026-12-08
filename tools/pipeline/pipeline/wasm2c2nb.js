#!/usr/bin/env node
/* wasm2c2nb.js — WebAssembly → C → NB text translator (v0.2)
 *
 * Strategy: composition over reimplementation.
 *   1. Scavenge metadata from the .wasm using `wasm-objdump`
 *      - export table → real function names
 *      - import table → host shim requirements
 *      - type section → param/return types
 *      - name section (when present) → debug-quality local/func names
 *   2. Translate body code via `wasm2c` (wabt) → ugly-but-correct C
 *   3. Post-process the C: strip wasm2c boilerplate, rename wasm2c-style
 *      symbols (var_p0 → original param name, w2c_<mod>_<n>_0 → name)
 *      into clean C that c2nb can ingest
 *   4. Pipe through c2nb-v9.js → NB text with Cas9 comments
 *   5. Prepend a wasm-specific Cas9 header recording origin and scavenge results
 *
 * Requirements: node, wabt's `wasm2c` and `wasm-objdump` on PATH,
 *               c2nb-v9.js in the same directory.
 *
 * Usage: node wasm2c2nb.js input.wasm > output.nb
 *
 * Status: v0.1 covers the c2nb-friendly subset — pure i32/f32 functions
 *   with no memory accesses, no calls between functions, no globals,
 *   no imports beyond what host trampolines cover. v1 will grow scope.
 */
'use strict';

const fs   = require('fs');
const path = require('path');
const { execSync, spawnSync } = require('child_process');

if (process.argv.length < 3) {
  console.error('usage: node wasm2c2nb.js input.wasm > output.nb');
  process.exit(1);
}
const wasmPath = process.argv[2];
if (!fs.existsSync(wasmPath)) {
  console.error('wasm2c2nb: file not found: ' + wasmPath);
  process.exit(1);
}

// ─── tool discovery ───────────────────────────────────────────────────────
function need(tool) {
  const r = spawnSync('which', [tool], { encoding: 'utf8' });
  if (r.status !== 0 || !r.stdout.trim()) {
    console.error('wasm2c2nb: required tool not on PATH: ' + tool);
    console.error('  install wabt: apt install wabt   (or build from github.com/WebAssembly/wabt)');
    process.exit(1);
  }
  return r.stdout.trim();
}
const WASM2C       = need('wasm2c');
const WASM_OBJDUMP = need('wasm-objdump');
const C2NB         = path.join(__dirname, 'c2nb-v9.js');
if (!fs.existsSync(C2NB)) {
  console.error('wasm2c2nb: c2nb-v9.js not found next to wasm2c2nb.js');
  console.error('  expected: ' + C2NB);
  process.exit(1);
}

// Slice from a section header to the next top-level header line.  Used so
// per-section regexes don't match across section boundaries (e.g. `- func[N]`
// appears in both Function[] and Export[]).
function sliceSection(dump, headerRe) {
  const m = headerRe.exec(dump);
  if (!m) return '';
  const tail = dump.slice(m.index + m[0].length);
  // Next top-level header: a non-indented line.  We allow the very first
  // newline through, then look for any line starting with a non-space char.
  const nextRe = /\n(\S[^\n]*)/;
  const n = nextRe.exec(tail);
  return n ? tail.slice(0, n.index) : tail;
}

// Decode the producers custom section from `wasm-objdump -s -j producers`.
// We parse the actual hex bytes (not the ASCII column) since LEB length
// prefixes can themselves be printable characters and would corrupt a
// pure-ASCII scrape.  The producers format is:
//   field-count : LEB                   ← number of (key, vec<entry>) pairs
//   for each field:
//     name : LEB-prefixed UTF-8         ← e.g. "language", "processed-by", "sdk"
//     entry-count : LEB
//     for each entry:
//       name    : LEB-prefixed UTF-8    ← e.g. "C", "clang"
//       version : LEB-prefixed UTF-8    ← e.g. "C99", "18.1.3"
// The custom-section header itself ("\x09producers") is included by objdump,
// so we first skip past it before parsing the payload.
function parseProducers(prodHex) {
  if (!prodHex) return null;
  // Pull all hex bytes out of the dump, ignoring offsets and the ASCII column.
  const bytes = [];
  for (const line of prodHex.split('\n')) {
    const m = /^[0-9a-f]+:\s+((?:[0-9a-f]{2,4}\s+)+)/i.exec(line);
    if (!m) continue;
    const hexCol = m[1].replace(/\s+/g, '');
    for (let i = 0; i + 1 < hexCol.length; i += 2) {
      bytes.push(parseInt(hexCol.substr(i, 2), 16));
    }
  }
  if (bytes.length === 0) return null;

  let p = 0;
  function readLEB() {
    let r = 0, s = 0;
    while (p < bytes.length) {
      const b = bytes[p++];
      r |= (b & 0x7f) << s;
      if ((b & 0x80) === 0) return r;
      s += 7;
    }
    return r;
  }
  function readStr() {
    const n = readLEB();
    if (p + n > bytes.length) return null;
    const s = Buffer.from(bytes.slice(p, p + n)).toString('utf8');
    p += n;
    return s;
  }

  // Skip the section name header: `\x09producers`
  // (every custom section starts with a LEB-prefixed name string identifying it).
  const sectName = readStr();
  if (sectName !== 'producers') return null;

  const fieldCount = readLEB();
  const fields = [];
  for (let f = 0; f < fieldCount && p < bytes.length; f++) {
    const key = readStr();
    if (key === null) break;
    const entryCount = readLEB();
    const vals = [];
    for (let e = 0; e < entryCount && p < bytes.length; e++) {
      const name = readStr();
      const version = readStr();
      if (name === null || version === null) break;
      vals.push(version ? name + ' ' + version : name);
    }
    fields.push({ key, vals });
  }
  if (fields.length === 0) return null;
  const raw = fields.map(f => f.key + '=' + f.vals.join(', ')).join('; ');
  return { fields, raw };
}

// ─── 1. SCAVENGE — extract every scrap of context from the wasm ──────────
// We use `wasm-objdump -x` to enumerate sections and `-j name -d` to
// pull the name section if present. Both are stable, parseable text.
function scavenge(wasmPath) {
  const meta = {
    moduleName: path.basename(wasmPath, '.wasm'),
    exports:    [],          // { name, fnIndex }
    imports:    [],          // { module, name, sigIndex }
    types:      [],          // sigIndex → { params: ['i32',...], results: ['i32'] }
    functions:  [],          // fnIndex → { sigIndex, name?, codeSize?, locals?, calls? }
    customSections: [],      // [ 'name', 'producers', 'target_features', ... ]
    memory:     null,        // { initialPages, maxPages? } | null
    globals:    [],          // [ { idx, type, mutable, name?, init? } ]
    nameSection: false,
    producers:   null,       // null | { fields: [{key, vals}], raw: '...' }
  };

  const dump = execSync(WASM_OBJDUMP + ' -x ' + JSON.stringify(wasmPath), { encoding: 'utf8' });
  // Type[N]:
  //   - type[0] (i32, i32) -> i32
  let m;
  const typeRe = /^\s*-\s*type\[(\d+)\]\s*\(([^)]*)\)\s*->\s*(.+)$/gm;
  while ((m = typeRe.exec(dump)) !== null) {
    const idx = parseInt(m[1], 10);
    const params  = m[2].trim() ? m[2].split(',').map(s => s.trim()).filter(Boolean) : [];
    const results = m[3].trim() === 'nil' ? [] : m[3].split(',').map(s => s.trim()).filter(Boolean);
    meta.types[idx] = { params, results };
  }
  // Function[N]:
  //   - func[0] sig=0 <maybe_name>
  // Restrict to the Function[] block — Export[] and Code[] use the same
  // `- func[N]` prefix and would otherwise collide.
  const fnSection = sliceSection(dump, /^Function\[\d+\]:/m);
  const fnRe = /^\s*-\s*func\[(\d+)\]\s+sig=(\d+)(?:\s+<([^>]+)>)?/gm;
  while ((m = fnRe.exec(fnSection)) !== null) {
    const idx = parseInt(m[1], 10);
    meta.functions[idx] = {
      sigIndex: parseInt(m[2], 10),
      name:     m[3] || null,
      codeSize: null,
      locals:   [],   // [ { type, count, range:[lo,hi] } ] — populated from Code -d
      calls:    [],   // [ targetFnIndex, ... ]            — populated from Code -d
    };
  }
  // Export[N]:
  //   - func[0] <name> -> "exportname"
  const exSection = sliceSection(dump, /^Export\[\d+\]:/m);
  const exRe = /^\s*-\s*func\[(\d+)\]\s+(?:<([^>]+)>\s+)?->\s+"([^"]+)"/gm;
  while ((m = exRe.exec(exSection)) !== null) {
    const fnIndex = parseInt(m[1], 10);
    meta.exports.push({ name: m[3], fnIndex, internalName: m[2] || null });
    // export name takes precedence as the canonical name
    if (meta.functions[fnIndex]) meta.functions[fnIndex].name = m[3];
  }
  // Import[N]:
  //   - func[0] sig=0 <mod.name> <- mod.name
  const imSection = sliceSection(dump, /^Import\[\d+\]:/m);
  const imRe = /^\s*-\s*func\[(\d+)\]\s+sig=(\d+).*?<-\s+(\S+?)\.(\S+)/gm;
  while ((m = imRe.exec(imSection)) !== null) {
    meta.imports.push({
      fnIndex: parseInt(m[1], 10),
      sigIndex: parseInt(m[2], 10),
      module: m[3],
      name:   m[4],
    });
  }
  // Code[N]:    - func[0] size=43 <n>
  const codeSection = sliceSection(dump, /^Code\[\d+\]:/m);
  const codeRe = /^\s*-\s*func\[(\d+)\]\s+size=(\d+)/gm;
  while ((m = codeRe.exec(codeSection)) !== null) {
    const idx = parseInt(m[1], 10);
    if (meta.functions[idx]) meta.functions[idx].codeSize = parseInt(m[2], 10);
  }
  // Memory[N]:   - memory[0] pages: initial=2 [max=N]
  const memRe = /^\s*-\s*memory\[\d+\]\s+pages:\s+initial=(\d+)(?:\s+max=(\d+))?/m;
  if ((m = memRe.exec(dump)) !== null) {
    meta.memory = { initialPages: parseInt(m[1], 10) };
    if (m[2]) meta.memory.maxPages = parseInt(m[2], 10);
  }
  // Global[N]:   - global[0] i32 mutable=1 <name> - init i32=66560
  const glSection = sliceSection(dump, /^Global\[\d+\]:/m);
  const glRe = /^\s*-\s*global\[(\d+)\]\s+(\S+)\s+mutable=(\d)(?:\s+<([^>]+)>)?(?:\s+-\s+init\s+\S+=(\S+))?/gm;
  while ((m = glRe.exec(glSection)) !== null) {
    meta.globals.push({
      idx:     parseInt(m[1], 10),
      type:    m[2],
      mutable: m[3] === '1',
      name:    m[4] || null,
      init:    m[5] || null,
    });
  }
  // Custom sections.  Real wabt 1.0.34 format:
  //   Custom:
  //    - name: "name"
  // (The previous regex looked for `name="name"` and never matched — silent v0.1 bug.)
  const customRe = /^Custom:\s*\n\s*-\s*name:\s*"([^"]+)"/gm;
  while ((m = customRe.exec(dump)) !== null) {
    meta.customSections.push(m[1]);
  }
  meta.nameSection = meta.customSections.includes('name');
  // Synthesize names for unnamed functions
  for (let i = 0; i < meta.functions.length; i++) {
    if (meta.functions[i] && !meta.functions[i].name) {
      meta.functions[i].name = 'fn_' + i;
    }
  }

  // ── Per-function disassembly: local declarations and call targets ──
  // `wasm-objdump -j Code -d` emits one block per function.  Split on the
  // `NNNNNN func[N] <n>:` headers, then scan each block for:
  //   `local[A..B] type=TY`   → adds (B-A+1) locals of type TY
  //   `| call N`              → adds target fnIndex N
  // The `|` column-separator distinguishes plain `call` from `call_indirect`,
  // which we deliberately skip for now (unsupported in v0.1).
  let codeDump = '';
  try {
    codeDump = execSync(WASM_OBJDUMP + ' -j Code -d ' + JSON.stringify(wasmPath), { encoding: 'utf8' });
  } catch (e) { /* no Code section, leave per-fn metadata empty */ }
  if (codeDump) {
    const fnHeaderRe = /^[0-9a-f]+\s+func\[(\d+)\](?:\s+<[^>]+>)?:\s*$/gm;
    const headers = [];
    while ((m = fnHeaderRe.exec(codeDump)) !== null) {
      headers.push({ idx: parseInt(m[1], 10), start: m.index });
    }
    for (let h = 0; h < headers.length; h++) {
      const start = headers[h].start;
      const end = (h + 1 < headers.length) ? headers[h+1].start : codeDump.length;
      const block = codeDump.slice(start, end);
      const fn = meta.functions[headers[h].idx];
      if (!fn) continue;
      const locRe = /\blocal\[(\d+)\.\.(\d+)\]\s+type=(\S+)/g;
      let lm;
      while ((lm = locRe.exec(block)) !== null) {
        const lo = parseInt(lm[1], 10);
        const hi = parseInt(lm[2], 10);
        fn.locals.push({ type: lm[3], count: hi - lo + 1, range: [lo, hi] });
      }
      const callRe = /\|\s*call\s+(\d+)\b/g;
      while ((lm = callRe.exec(block)) !== null) {
        const target = parseInt(lm[1], 10);
        if (!fn.calls.includes(target)) fn.calls.push(target);
      }
    }
  }

  // ── Producers section: hex+ascii dump → key/value strings ──
  if (meta.customSections.includes('producers')) {
    let prodHex = '';
    try {
      prodHex = execSync(WASM_OBJDUMP + ' -s -j producers ' + JSON.stringify(wasmPath), { encoding: 'utf8' });
    } catch (e) { /* skip */ }
    meta.producers = parseProducers(prodHex);
  }

  return meta;
}

// ─── 2. wasm2c — get the boring part done by someone else ────────────────
function runWasm2c(wasmPath) {
  const tmp  = '/tmp/wasm2c2nb_' + process.pid;
  const cOut = tmp + '.c';
  const r = spawnSync(WASM2C, [wasmPath, '-o', cOut], { encoding: 'utf8' });
  if (r.status !== 0) {
    console.error('wasm2c2nb: wasm2c failed:\n' + (r.stderr || r.stdout || ''));
    process.exit(1);
  }
  const cText = fs.readFileSync(cOut, 'utf8');
  try { fs.unlinkSync(cOut); } catch (e) {}
  try { fs.unlinkSync(tmp + '.h'); } catch (e) {}
  return cText;
}

// ─── 3. POST-PROCESS — strip wasm2c boilerplate, map names back ──────────
// wasm2c emits each function as:
//
//   u32 w2c_<module>_<funcname>_0(w2c_<module>* instance, u32 var_p0, ...) {
//     [maybe: u32 var_l1 = 0, var_l2 = 0;]
//     FUNC_PROLOGUE;
//     u32 var_i0, var_i1;       <-- scratch "stack" slots
//     ...goto-based body...
//     FUNC_EPILOGUE;
//     return var_i0;
//   }
//
// We want plain C suitable for c2nb. The constraints c2nb cares about:
//   - functions look like `int name(int a, int b) { ... }`
//   - control flow uses if/while/for, NOT goto-spaghetti
//
// goto-to-structured-control-flow is a real research problem
// (see "No More Gotos" by Yakdan et al., 2015). We don't solve it here.
// For v0.1 we handle two cases:
//
//   (a) "straight-line" functions — no goto/label at all (e.g. `sq` above).
//       These convert cleanly: the wasm2c body is just a sequence of
//       assignments and arithmetic, perfectly digestible by c2nb.
//
//   (b) "single back-edge loop" functions — one forward label and one
//       backward goto. We rewrite as `while (1) { ... if (cond) break; ... }`.
//       Covers the simple counted-loop case (e.g. `sumto` above).
//
// Anything more complex is rejected with an error; user can report the
// case so we can extend coverage.

function postProcess(cText, meta) {
  // Find each generated function. Pattern:
  //   <retType> w2c_<module>_<fnName>_<n>(w2c_<module>* instance[, args...]) { ... }
  const fns = [];
  // Simple matcher — scan for top-level function definitions whose name
  // starts with "w2c_". We rely on the fact that wasm2c indents bodies
  // and only top-level funcs start in column 0.
  const lines = cText.split('\n');
  let i = 0;
  while (i < lines.length) {
    const line = lines[i];
    const m = line.match(/^([ufsi][136248]+|void)\s+(w2c_\w+)\s*\(([^)]*)\)\s*\{?$/);
    if (!m) { i++; continue; }
    const retType = m[1];
    const symName = m[2];
    const argText = m[3];
    // wasm2c emits two functions per export: a public wrapper (e.g. w2c_sq_sq)
    // that just forwards to the worker (e.g. w2c_sq_sq_0). We only want the
    // worker — it has the actual body. The wrapper is identified by NOT
    // ending in _<digits>.
    const isWorker = /_\d+$/.test(symName);
    if (!isWorker) { i++; continue; }
    // Collect body until matching closing brace
    let depth = (line.endsWith('{')) ? 1 : 0;
    if (depth === 0) {
      // brace on next line maybe
      i++;
      if (i < lines.length && lines[i].trim() === '{') { depth = 1; i++; }
    } else {
      i++;
    }
    const bodyLines = [];
    while (i < lines.length && depth > 0) {
      const L = lines[i];
      for (let k = 0; k < L.length; k++) {
        if (L[k] === '{') depth++;
        else if (L[k] === '}') depth--;
        if (depth === 0) break;
      }
      if (depth > 0) bodyLines.push(L);
      i++;
    }
    fns.push({ retType, symName, argText, body: bodyLines.join('\n') });
  }

  // Map symName → actual export name via meta.
  // wasm2c symbol shape: w2c_<module>_<sanitized_export>_<discriminator>
  // The export names from objdump are authoritative. We build an index by
  // scanning each generated symName for a match against any export name.
  function resolveName(symName) {
    // Strip leading w2c_<module>_ and trailing _<n>
    // Module slug from wasm2c is the module file basename, sanitized.
    let s = symName.replace(/^w2c_/, '');
    // Walk export list; longest match wins
    let best = null;
    for (const e of meta.exports) {
      if (s.endsWith('_' + e.name + '_0') ||
          s.endsWith('_' + e.name) ||
          s === e.name + '_0') {
        if (!best || e.name.length > best.length) best = e.name;
      }
    }
    if (best) return best;
    // fallback: strip module prefix and trailing _0
    s = s.replace(/_0$/, '');
    // strip module slug (first underscore-separated chunk)
    const u = s.indexOf('_');
    return u >= 0 ? s.slice(u + 1) : s;
  }

  // Convert wasm2c args to plain C args:
  //   "w2c_sq* instance, u32 var_p0, u32 var_p1"  →  "int x, int y"
  function rewriteArgs(argText, exportName) {
    const parts = argText.split(',').map(s => s.trim());
    // Drop leading instance pointer
    const argsOnly = parts.filter(p => !/^w2c_\w+\*/.test(p));
    // Look up the export's signature for type info
    let sigParams = [];
    const ex = meta.exports.find(e => e.name === exportName);
    if (ex) {
      const fn = meta.functions[ex.fnIndex];
      if (fn) sigParams = (meta.types[fn.sigIndex] || {}).params || [];
    }
    const cArgs = [];
    const paramNames = [];
    for (let k = 0; k < argsOnly.length; k++) {
      const wasmType = sigParams[k] || 'i32';
      const cType = (wasmType === 'f32') ? 'float' : 'int';
      const name = 'p' + k;
      cArgs.push(cType + ' ' + name);
      paramNames.push(name);
    }
    return { cArgs: cArgs.join(', '), paramNames };
  }

  // Decide return type
  function rewriteReturn(retType, exportName) {
    if (retType === 'void') return 'void';
    const ex = meta.exports.find(e => e.name === exportName);
    if (ex) {
      const fn = meta.functions[ex.fnIndex];
      if (fn) {
        const results = (meta.types[fn.sigIndex] || {}).results || [];
        if (results[0] === 'f32') return 'float';
      }
    }
    return 'int';
  }

  // Body rewriter — strips wasm2c-isms, renames vars, classifies shape.
  function rewriteBody(body, paramNames) {
    let b = body;
    // Drop FUNC_PROLOGUE / FUNC_EPILOGUE
    b = b.replace(/^\s*FUNC_PROLOGUE;?\s*$/mg, '');
    b = b.replace(/^\s*FUNC_EPILOGUE;?\s*$/mg, '');
    // Rename var_pN → original param name
    for (let k = 0; k < paramNames.length; k++) {
      b = b.replace(new RegExp('\\bvar_p' + k + '\\b', 'g'), paramNames[k]);
    }
    // Rename var_lN → local lN  (we'll declare them as `int`)
    b = b.replace(/\bvar_l(\d+)\b/g, 'l$1');
    // Rename var_iN → tN (scratch temporaries)
    b = b.replace(/\bvar_i(\d+)\b/g, 't$1');
    // Replace u32 with int (NB only does i32; u32 vs s32 distinction
    // becomes a c2nb concern — for now treat as int)
    b = b.replace(/\bu32\b/g, 'int');
    b = b.replace(/\bs32\b/g, 'int');
    b = b.replace(/\bf32\b/g, 'float');
    // Strip the (s32) and (u32) casts wasm2c uses for signed compares
    b = b.replace(/\(s32\)/g, '(int)');
    b = b.replace(/\(u32\)/g, '(int)');
    // Strip explicit casts that c2nb doesn't need
    b = b.replace(/\(int\)\(int\)/g, '(int)');
    // Clean up `0u` / `1u` → `0` / `1`
    b = b.replace(/\b(\d+)u\b/g, '$1');
    return b;
  }

  // Detect body shape:
  //  'simple'  — no goto/label
  //  'oneloop' — exactly one forward label, exactly one goto pointing back to it,
  //              and exactly one other label that's the loop exit
  //  'complex' — anything else; we bail
  function classifyShape(body) {
    const labels = [...body.matchAll(/^\s*(\w+):\s*;?\s*$/gm)].map(m => m[1]);
    const gotos  = [...body.matchAll(/\bgoto\s+(\w+);/g)].map(m => m[1]);
    if (labels.length === 0 && gotos.length === 0) return 'simple';
    // single back-edge loop pattern from wasm2c:
    //   var_L1: ... if (cond) goto var_B0; ... goto var_L1; var_B0:;
    if (labels.length === 2 && gotos.length === 2) {
      const [l1, l2] = labels;
      const back = gotos.filter(g => g === l1).length;
      const exit = gotos.filter(g => g === l2).length;
      if (back === 1 && exit === 1) return 'oneloop';
    }
    return 'complex';
  }

  // Convert oneloop-shape body into a while(1)/break form.
  function structureLoop(body) {
    // wasm2c shape: `var_L1: ... if (X) {goto var_B0;} ... goto var_L1; var_B0:;`
    const labels = [...body.matchAll(/^\s*(\w+):\s*;?\s*$/gm)].map(m => m[1]);
    const [Lhead, Lexit] = labels;
    let b = body;
    // Replace head label with `while (1) {`
    b = b.replace(new RegExp('^\\s*' + Lhead + ':\\s*$', 'm'), 'while (1) {');
    // Replace `if (X) {goto Lexit;}` with `if (X) break;`
    b = b.replace(new RegExp('if\\s*\\(([^)]+)\\)\\s*\\{\\s*goto\\s+' + Lexit + ';\\s*\\}', 'g'),
                  'if ($1) break;');
    // Replace `goto Lhead;` with `}`  (closes the while)
    b = b.replace(new RegExp('\\s*goto\\s+' + Lhead + ';\\s*', 'g'), '\n}\n');
    // Remove the exit label entirely
    b = b.replace(new RegExp('^\\s*' + Lexit + ':\\s*;?\\s*$', 'm'), '');
    return b;
  }

  // Assemble the rewritten C
  const out = [];
  out.push('// post-processed by wasm2c2nb from wasm2c output');
  out.push('// note: types collapsed to int/float; comparisons preserve signedness inline\n');

  for (const fn of fns) {
    const exportName = resolveName(fn.symName);
    // skip non-exported functions in v0.1 (instantiate/free/get_func_type/etc)
    const ex = meta.exports.find(e => e.name === exportName);
    if (!ex) continue;

    const { cArgs, paramNames } = rewriteArgs(fn.argText, exportName);
    const retC = rewriteReturn(fn.retType, exportName);
    let body = rewriteBody(fn.body, paramNames);
    const shape = classifyShape(body);

    let cas9 = '';
    if (shape === 'simple')  cas9 = '// @wasm-shape simple\n';
    if (shape === 'oneloop') { cas9 = '// @wasm-shape oneloop\n'; body = structureLoop(body); }
    if (shape === 'complex') {
      console.error('wasm2c2nb: function "' + exportName + '" has complex control flow ' +
                    '(multiple labels/gotos) — not yet supported in v0.1.');
      console.error('  shape: ' + classifyShape(fn.body));
      console.error('  bailing on this function; emitting stub.');
      out.push('// @wasm-shape complex — stub generated');
      out.push(retC + ' ' + exportName + '(' + cArgs + ') { return 0; }');
      out.push('');
      // Still record per-function Cas9 so the stub is annotated in the NB.
      if (!meta.functionCas9) meta.functionCas9 = {};
      meta.functionCas9[exportName] = [
        '// @wasm-func-index ' + ex.fnIndex,
        '// @wasm-shape complex — stub generated, body lost',
      ];
      continue;
    }

    // ── Build the per-function Cas9 line set for this function. ──
    // These can't go into the C we feed to c2nb (c2nb strips comments
    // it doesn't recognize), so we stash them on `meta` keyed by export
    // name, and splice them into the NB output after c2nb runs.
    const wasmCas9 = [];
    wasmCas9.push('// @wasm-func-index ' + ex.fnIndex);
    const sig = meta.types[ex.fnIndex < meta.functions.length ? meta.functions[ex.fnIndex].sigIndex : -1];
    if (sig) {
      const ps = sig.params.length ? '(' + sig.params.join(', ') + ')' : '()';
      const rs = sig.results.length ? sig.results.join(', ') : 'void';
      wasmCas9.push('// @wasm-sig ' + ps + ' -> ' + rs);
    }
    const fnMeta = meta.functions[ex.fnIndex];
    if (fnMeta && fnMeta.codeSize != null) {
      wasmCas9.push('// @wasm-code-size ' + fnMeta.codeSize + ' bytes');
    }
    if (fnMeta && fnMeta.locals.length) {
      // Expand groups: `{type:'i32', count:2}` → 'i32 i32'
      const flat = [];
      for (const g of fnMeta.locals) {
        for (let k = 0; k < g.count; k++) flat.push(g.type);
      }
      wasmCas9.push('// @wasm-locals ' + flat.join(' '));
    }
    if (fnMeta && fnMeta.calls.length) {
      const calls = fnMeta.calls.map(t => {
        const target = meta.functions[t];
        const tname = target ? target.name : ('func[' + t + ']');
        return tname + '(func[' + t + '])';
      });
      wasmCas9.push('// @wasm-calls ' + calls.join(', '));
    }
    if (shape === 'simple')  wasmCas9.push('// @wasm-shape simple');
    if (shape === 'oneloop') wasmCas9.push('// @wasm-shape oneloop');
    if (!meta.functionCas9) meta.functionCas9 = {};
    meta.functionCas9[exportName] = wasmCas9;

    // Identify locals declared inside body (lN), declare them up front
    const localSet = new Set();
    const locRe = /\bl(\d+)\b/g;
    let lm;
    while ((lm = locRe.exec(body)) !== null) localSet.add('l' + lm[1]);
    const tempSet = new Set();
    const tRe = /\bt(\d+)\b/g;
    while ((lm = tRe.exec(body)) !== null) tempSet.add('t' + lm[1]);

    // Strip the existing wasm2c-style declarations from the body
    body = body.replace(/^\s*int\s+l\d+(?:\s*=\s*\d+)?(?:\s*,\s*l\d+(?:\s*=\s*\d+)?)*\s*;?\s*$/mg, '');
    body = body.replace(/^\s*int\s+t\d+(?:\s*,\s*t\d+)*\s*;?\s*$/mg, '');

    // Emit the function
    out.push('// @wasm-export ' + exportName + '   (sig ' + (ex.fnIndex < meta.functions.length ? meta.functions[ex.fnIndex].sigIndex : '?') + ')');
    out.push(cas9.trim());
    out.push(retC + ' ' + exportName + '(' + cArgs + ') {');
    if (localSet.size) out.push('  int ' + [...localSet].join(', ') + ';');
    if (tempSet.size)  out.push('  int ' + [...tempSet].join(', ') + ';');
    out.push(body);
    out.push('}');
    out.push('');
  }
  return out.join('\n');
}

// ─── 4. PIPE through c2nb ────────────────────────────────────────────────
function runC2nb(cText) {
  const tmpC = '/tmp/wasm2c2nb_' + process.pid + '_post.c';
  fs.writeFileSync(tmpC, cText);
  const r = spawnSync('node', [C2NB, tmpC], { encoding: 'utf8' });
  try { fs.unlinkSync(tmpC); } catch (e) {}
  if (r.status !== 0) {
    console.error('wasm2c2nb: c2nb failed on post-processed C:\n' + (r.stderr || ''));
    console.error('--- post-processed C was: ---');
    console.error(cText);
    process.exit(1);
  }
  return r.stdout;
}

// ─── 5. HEADER — Cas9 metadata for this brick ────────────────────────────
// Cas9 comments are in-band documentation: NB execution ignores them, but
// they ride along so a reader (or `nb2c` going the other way) can recover
// what the original wasm carried.  None of these affect runtime semantics.
function buildHeader(meta, wasmPath) {
  const lines = [];
  lines.push('// translated from WebAssembly by wasm2c2nb v0.2');
  lines.push('// @lang wasm');
  lines.push('// @source ' + path.basename(wasmPath));
  lines.push('// @module ' + meta.moduleName);
  lines.push('// @exports ' + meta.exports.map(e => e.name).join(' '));
  if (meta.imports.length) {
    lines.push('// @imports ' + meta.imports.map(i => i.module + '.' + i.name).join(' '));
  }
  // Functions present in the wasm but not exported.  v0.1 silently dropped
  // these even when they were called from exported functions (see calls.wasm).
  // Surfacing them here makes that visible — and lets nb2c know there's a
  // referenced function whose body it won't find in the NB output.
  const exportedIdx = new Set(meta.exports.map(e => e.fnIndex));
  const importedIdx = new Set(meta.imports.map(i => i.fnIndex));
  const privateFns = [];
  for (let i = 0; i < meta.functions.length; i++) {
    const fn = meta.functions[i];
    if (!fn) continue;
    if (exportedIdx.has(i) || importedIdx.has(i)) continue;
    privateFns.push(fn.name + '(func[' + i + '])');
  }
  if (privateFns.length) {
    lines.push('// @wasm-private ' + privateFns.join(' '));
  }
  if (meta.memory) {
    let mem = 'pages=' + meta.memory.initialPages;
    if (meta.memory.maxPages != null) mem += ' max=' + meta.memory.maxPages;
    lines.push('// @wasm-memory ' + mem);
  }
  if (meta.globals.length) {
    const gl = meta.globals.map(g => {
      const tag = g.name || ('global[' + g.idx + ']');
      const muta = g.mutable ? 'mut ' : '';
      const init = g.init != null ? '=' + g.init : '';
      return muta + g.type + ' ' + tag + init;
    }).join(', ');
    lines.push('// @wasm-globals ' + gl);
  }
  if (meta.customSections.length) {
    lines.push('// @wasm-customs ' + meta.customSections.join(' '));
  }
  if (meta.producers && meta.producers.raw) {
    lines.push('// @wasm-producer ' + meta.producers.raw);
  }
  lines.push('// @scavenged exports=' + meta.exports.length +
             ' imports=' + meta.imports.length +
             ' types=' + meta.types.length +
             ' funcs=' + meta.functions.length +
             ' name-section=' + (meta.nameSection ? 'yes' : 'no'));
  lines.push('//');
  return lines.join('\n') + '\n';
}

// ─── 6. SPLICE — inject per-function Cas9 lines into c2nb output ─────────
// c2nb-v9.js strips comments it doesn't recognize, so the @wasm-* lines
// stashed on meta.functionCas9 wouldn't survive the c2nb pass.  We find
// each `// @func NAME exported` marker (c2nb's per-function header) and
// inject our wasm-origin annotations directly above it.
function spliceFunctionCas9(nbText, meta) {
  if (!meta.functionCas9) return nbText;
  const lines = nbText.split('\n');
  const out = [];
  const headerRe = /^\/\/ @func (\S+) exported\b/;
  for (const line of lines) {
    const m = headerRe.exec(line);
    if (m && meta.functionCas9[m[1]]) {
      for (const c of meta.functionCas9[m[1]]) out.push(c);
    }
    out.push(line);
  }
  return out.join('\n');
}

// ─── DRIVE ────────────────────────────────────────────────────────────────
const meta = scavenge(wasmPath);
const cRaw = runWasm2c(wasmPath);
const cClean = postProcess(cRaw, meta);
const nbBody = runC2nb(cClean);
const nbWithCas9 = spliceFunctionCas9(nbBody, meta);
const header = buildHeader(meta, wasmPath);
process.stdout.write(header + nbWithCas9);
