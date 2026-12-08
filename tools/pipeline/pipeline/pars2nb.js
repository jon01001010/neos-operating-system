#!/usr/bin/env node
/* pars2nb.js — typed .pars JSON AST → NB text
 *
 * Third stage of the new pipeline:
 *
 *   foo.js ──js2pars──▶ foo.pars ──parstype──▶ foo.pars.typed ──pars2nb──▶ foo.nb
 *
 * Walks the typed AST and emits NB text. No parsing, no type inference;
 * those are done. This file is purely a code generator: each AST node
 * type maps to a sequence of NB ops.
 *
 * Compared to the v0.4 monolithic js2nb.js, this is shorter and clearer
 * because:
 *   - Types are pre-resolved on every expression node (.tsType, .shape).
 *   - Locals are pre-listed on each FunctionDeclaration.locals.
 *   - Shapes are pre-interned in Program.shapes.
 *   - Cas9 source-line annotations come from .loc instead of being recomputed.
 *
 * The output is byte-compatible with what js2nb.js produces (same Cas9
 * conventions, same call signatures, same headers) so existing back ends
 * (nbasm, nb2arm) consume it unchanged.
 *
 * Usage:
 *   node pars2nb.js prog.pars.typed > prog.nb
 *   node js2pars.js prog.js | node parstype.js | node pars2nb.js > prog.nb
 */
'use strict';

const fs = require('fs');
const path = require('path');

// ─── Cas9 validation ──────────────────────────────────────────────────────
// Load the Cas9 library and registry so that every annotation emitted
// by this tool is validated against the canonical flag set. Modes:
//   CAS9_MODE=strict  → unknown flags throw, build fails (CI default)
//   CAS9_MODE=dev     → unknown flags auto-register with TODOs (default for local dev)
//   CAS9_MODE=off     → no validation, emit verbatim (escape hatch)
const cas9 = require('./cas9');
cas9.loadRegistry(path.join(__dirname, 'cas9-registry.json'));
cas9.setMode(process.env.CAS9_MODE || 'dev');
cas9.declareEmitter('pars2nb');

// ─── Input ─────────────────────────────────────────────────────────────────

let raw;
let inputArg = null;
for (let i = 2; i < process.argv.length; i++) {
  if (!process.argv[i].startsWith('-')) {
    inputArg = process.argv[i];
    break;
  }
}
if (inputArg) {
  raw = fs.readFileSync(inputArg, 'utf8');
} else {
  raw = fs.readFileSync(0, 'utf8');
}
const program = JSON.parse(raw);
if (program.type !== 'Program') {
  console.error('pars2nb: input is not a Program node');
  process.exit(2);
}

// ─── Output buffer ─────────────────────────────────────────────────────────

let out = '';
function emit(s)   { out += s; }
function emitLn(s) { out += '  ' + s + '\n'; }
function emitFlag(flag, detail) {
  // Validate via the Cas9 library. In strict mode, unknown flags or
  // malformed details throw. In dev mode, unknown flags auto-register
  // with TODO placeholders (visible warning).
  cas9.emit(flag, detail);
  // Preserve the existing wire format: `  // @flag — detail` (em-dash).
  // The library's formatLine() uses a space; we keep our format for
  // byte-compatibility with all shipped .nb files.
  out += '  // ' + flag + (detail ? ' — ' + detail : '') + '\n';
}

// ─── String pool collection ────────────────────────────────────────────────
// Walk the AST once to gather all distinct string literals. They get an
// id assigned by appearance order; each StringLiteral node is rewritten
// in-place with its `.poolId`.

const stringPool = [];
const stringPoolByValue = {};

function escapeForCas9(s) {
  let out = '';
  for (let i = 0; i < s.length; i++) {
    const c = s.charCodeAt(i);
    if (c === 0x5c) out += '\\\\';
    else if (c === 0x22) out += '\\"';
    else if (c === 0x0a) out += '\\n';
    else if (c === 0x0d) out += '\\r';
    else if (c === 0x09) out += '\\t';
    else if (c >= 0x20 && c < 0x7f) out += s[i];
    else out += '\\x' + c.toString(16).padStart(2, '0');
  }
  return out;
}

function internLiteral(s) {
  if (stringPoolByValue.hasOwnProperty(s)) return stringPoolByValue[s];
  const id = stringPool.length;
  stringPool.push({
    raw: s,
    escaped: escapeForCas9(s),
    byteLen: Buffer.byteLength(s, 'utf8'),
  });
  stringPoolByValue[s] = id;
  return id;
}

function walkForLiterals(node) {
  if (!node || typeof node !== 'object') return;
  if (Array.isArray(node)) { for (const c of node) walkForLiterals(c); return; }
  if (node.type === 'StringLiteral') {
    node.poolId = internLiteral(node.value);
    node.byteLen = Buffer.byteLength(node.value, 'utf8');
  }
  if (node.type === 'RegexLiteral') {
    node.poolId = internLiteral(node.pattern);
    node.byteLen = Buffer.byteLength(node.pattern, 'utf8');
  }
  for (const k in node) {
    if (k === 'type' || k === 'loc' || k === 'tsType' || k === 'shape') continue;
    walkForLiterals(node[k]);
  }
}
for (const decl of program.body) walkForLiterals(decl);

// ─── Per-function emit ─────────────────────────────────────────────────────

let curFn = null;
const loopStack = [];
let curHasCalls = false;
// Track ObjectLiteral nesting depth so each nested literal uses its own
// _objbaseN scratch and doesn't clobber its parent. Reset per function.
let objLitDepth = 0;
let objLitDepthMax = 0;

// FNV-1a 32-bit hash for closure-name lookup. Must match closure_shim.c's
// fnv1a so that the hash baked into the .nb matches the runtime register.
// Multiplication uses 16-bit halves to avoid JS Number precision loss past
// 2^53 (which silently drops low bits of h*prime products).
function fnv1aHashStr(s) {
  let h = 2166136261 >>> 0;
  const prime = 16777619;
  for (let i = 0; i < s.length; i++) {
    h = (h ^ s.charCodeAt(i)) >>> 0;
    const hLo = h & 0xffff;
    const hHi = (h >>> 16) & 0xffff;
    h = (hLo * prime + ((hHi * prime) << 16)) >>> 0;
  }
  return h | 0;
}

// Variable accessor: a variable can be a function param or a local. The
// AST has these as separate lists, but at emit time we just need
// {tsType, shape}. Build a unified table on entry to each function.
let varTable = {};

function vt(name) {
  return varTable[name] || { tsType: 'i32', shape: -1 };
}

// emitGet/emitSet: for str-typed vars, expand to two ops (len, addr).
function emitGet(name) {
  const v = vt(name);
  if (v.tsType === 'str') {
    emitLn('get ' + name + '_len');
    emitLn('get ' + name + '_addr');
  } else {
    emitLn('get ' + name);
  }
}

function emitSet(name) {
  const v = vt(name);
  if (v.tsType === 'str') {
    // Stack: [..., len, addr]; set pops top first.
    emitLn('set ' + name + '_addr');
    emitLn('set ' + name + '_len');
  } else {
    emitLn('set ' + name);
  }
}

function emitDrop(t) {
  if (t === 'void') return;       // nothing on stack to drop
  emitLn('drop');
  if (t === 'str') emitLn('drop');
}

// Coerce stack-top to target type. Used at assignment / return / call-arg.
function coerce(currentType, target) {
  if (currentType === target) return;
  if (currentType === 'unknown' || target === 'unknown') return;
  // json → i32: extract integer value via json_int
  if (currentType === 'json' && target === 'i32') {
    emitLn('call json_int');
    program.usesJson = true;
    return;
  }
  if (currentType === 'str' || target === 'str' ||
      currentType === 'obj' || target === 'obj' ||
      currentType === 'arr' || target === 'arr' ||
      currentType === 'json' || target === 'json') {
    if (currentType !== target) {
      throw new Error(`pars2nb: cannot coerce ${currentType} → ${target}`);
    }
    return;
  }
  if (currentType === 'i32' && target === 'f32') emitLn('i2f');
  else if (currentType === 'f32' && target === 'i32') emitLn('f2i');
}

// fop returns the int- or float-prefixed op based on type
function fop(op, t) { return t === 'f32' ? 'f' + op : op; }

// ─── Expression emitter ────────────────────────────────────────────────────
// Each emitExpr returns the actual stack-top type after emission. Most
// of the time this matches node.tsType, but ops that produce a wider
// type than declared (rare) need to be handled at the call site.

function emitExpr(node) {
  if (!node) throw new Error('pars2nb: null expression');

  switch (node.type) {
    case 'NumberLiteral':
      if (node.kind === 'float') {
        emitLn('pushf ' + (node.raw || node.value));
        return 'f32';
      }
      emitLn('push ' + node.value);
      return 'i32';

    case '_EnvLoad': {
      // Load a captured value from the closure's env struct.
      // Pattern: get _env_addr; push offset; add; load
      emitLn('get _env_addr');
      if (node.offset !== 0) {
        emitLn('push ' + node.offset);
        emitLn('add');
      }
      emitLn('load');
      return 'i32';
    }

    case 'StringLiteral':
      emitFlag('@js-construct', 'string-literal');
      if (node.loc) emitFlag('@source-line', String(node.loc.line));
      emitLn('push ' + node.byteLen);
      emitLn('push ' + node.poolId);
      emitLn('call host_js_str_intern');
      return 'str';

    case 'RegexLiteral':
      emitFlag('@js-construct', 'regex-literal');
      emitFlag('@regex-pattern', node.pattern);
      if (node.flags) emitFlag('@regex-flags', node.flags);
      if (node.loc) emitFlag('@source-line', String(node.loc.line));
      // A regex value is a 2-slot (len, addr) — same shape as str, but
      // typed 'regex' so methods dispatch through rx_* instead of str ops.
      emitLn('push ' + node.byteLen);
      emitLn('push ' + node.poolId);
      emitLn('call host_js_str_intern');
      program.usesJsStrings = true;
      program.usesRegex = true;
      return 'regex';

    case 'BoolLiteral':
      emitFlag('@js-bool', node.value ? 'true' : 'false');
      emitLn('push ' + (node.value ? 1 : 0));
      return 'i32';
    case 'NullLiteral':
      emitFlag('@js-null', '');
      emitLn('push 0');
      return 'i32';
    case 'UndefinedLiteral':
      emitFlag('@js-undefined', '');
      emitLn('push 0');
      return 'i32';

    case 'Identifier': {
      emitGet(node.name);
      return vt(node.name).tsType;
    }

    case 'UnaryOp': {
      // For `-x`, `!x`, `~x`, `+x`
      const t = emitExpr(node.operand);
      switch (node.op) {
        case '+': return t;     // identity
        case '-':
          if (t === 'f32') {
            emitLn('fneg');
            return 'f32';
          }
          emitLn('push -1');
          emitLn('mul');
          return 'i32';
        case '!':
          if (t === 'f32') {
            emitLn('pushf 0');
            emitLn('feq');
            return 'i32';
          }
          emitLn('eqz');
          return 'i32';
        case '~':
          emitLn('push -1');
          emitLn('xor');
          return 'i32';
      }
      throw new Error('pars2nb: unknown unary op ' + node.op);
    }

    case 'InstanceOf': {
      // parstype already constant-folded the value into _foldValue.
      // We still emit the value expression for potential side effects,
      // then drop it and push the constant.
      const vt = emitExpr(node.value);
      emitDrop(vt);
      emitLn('push ' + (node._foldValue || 0));
      emitFlag('@js-construct', 'instanceof');
      return 'i32';
    }

    case 'BinaryOp': {
      const op = node.op;
      let lt = emitExpr(node.left);
      // Auto-coerce json operand to its int value for arithmetic/compares.
      if (lt === 'json') {
        emitLn('call json_int');
        program.usesJson = true;
        lt = 'i32';
      }
      // String-string ops
      if (op === '+' && lt === 'str') {
        // Need rt to also be str
        const rt = emitExpr(node.right);
        if (rt !== 'str') throw new Error('pars2nb: string + non-string');
        emitFlag('@js-construct', 'string-concat');
        // Concat: stash 4 args, two host calls, leave [len, addr]
        emitLn('set _s_ab');
        emitLn('set _s_lb');
        emitLn('set _s_aa');
        emitLn('set _s_la');
        emitLn('get _s_la'); emitLn('get _s_aa');
        emitLn('get _s_lb'); emitLn('get _s_ab');
        emitLn('call host_js_str_concat_len');
        emitLn('get _s_la'); emitLn('get _s_aa');
        emitLn('get _s_lb'); emitLn('get _s_ab');
        emitLn('call host_js_str_concat_addr');
        return 'str';
      }
      if ((op === '===' || op === '==') && lt === 'str') {
        const rt = emitExpr(node.right);
        if (rt !== 'str') throw new Error('pars2nb: string === non-string');
        emitFlag('@js-construct', 'string-eq');
        emitLn('call host_js_str_eq');
        return 'i32';
      }
      if ((op === '!==' || op === '!=') && lt === 'str') {
        const rt = emitExpr(node.right);
        if (rt !== 'str') throw new Error('pars2nb: string !== non-string');
        emitFlag('@js-construct', 'string-ne');
        emitLn('call host_js_str_eq');
        emitLn('eqz');
        return 'i32';
      }

      // Numeric / bitwise / comparison
      const rt0 = emitExpr(node.right);
      let rt = rt0;
      if (rt === 'json') {
        emitLn('call json_int');
        program.usesJson = true;
        rt = 'i32';
      }
      let resultType = lt;
      if (lt !== rt) {
        if (lt === 'f32' && rt === 'i32') {
          emitLn('i2f');
          resultType = 'f32';
        } else if (lt === 'i32' && rt === 'f32') {
          emit('  // TODO: i32 op f32 needs left-side promotion\n');
          resultType = 'f32';
        }
      }
      switch (op) {
        case '+': emitLn(fop('add', resultType)); return resultType;
        case '-': emitLn(fop('sub', resultType)); return resultType;
        case '*': emitLn(fop('mul', resultType)); return resultType;
        case '/': emitLn(fop('div', resultType)); return resultType;
        case '%':
          if (resultType === 'f32') throw new Error('pars2nb: f32 % not supported');
          emitLn('mod'); return 'i32';
        case '&':   emitLn('and'); return 'i32';
        case '|':   emitLn('or');  return 'i32';
        case '^':   emitLn('xor'); return 'i32';
        case '<<':  emitLn('shl'); return 'i32';
        case '>>':  emitLn('shr'); return 'i32';
        case '>>>': emitLn('shr'); return 'i32';
        case '==': case '===': emitLn(fop('eq', resultType)); return 'i32';
        case '!=': case '!==': emitLn(fop('ne', resultType)); return 'i32';
        case '<':  emitLn(fop('lt', resultType)); return 'i32';
        case '<=': emitLn(fop('le', resultType)); return 'i32';
        case '>':  emitLn(fop('gt', resultType)); return 'i32';
        case '>=': emitLn(fop('ge', resultType)); return 'i32';
      }
      throw new Error('pars2nb: unknown binary op ' + op);
    }

    case 'LogicalOp': {
      // && and || compile to if/else with dup+drop
      emitExpr(node.left);
      coerce(node.left.tsType || 'i32', 'i32');
      emitFlag('@js-construct', node.op === '&&' ? 'logical-and' : 'logical-or');
      if (node.op === '&&') {
        emitLn('dup');
        emitLn('eqz');
        emitLn('if');
        // left was 0; leave it
        emitLn('else');
        emitLn('drop');
        emitExpr(node.right);
        coerce(node.right.tsType || 'i32', 'i32');
        emitLn('end');
      } else {
        emitLn('dup');
        emitLn('if');
        // left was nonzero; leave it
        emitLn('else');
        emitLn('drop');
        emitExpr(node.right);
        coerce(node.right.tsType || 'i32', 'i32');
        emitLn('end');
      }
      return 'i32';
    }

    case 'Ternary': {
      emitExpr(node.test);
      coerce(node.test.tsType || 'i32', 'i32');
      emitFlag('@js-construct', 'ternary');
      emitLn('if');
      const tt = emitExpr(node.then);
      emitLn('else');
      const et = emitExpr(node.else);
      emitLn('end');
      return tt; // assume both branches typed compatibly by parstype
    }

    case 'NewExpression': {
      // Lower to a regular call to C__ctor.
      const ctorName = node._callee || (node.className + '__ctor');
      const calleeFn = program.body.find(d => d.type === 'FunctionDeclaration' && d.name === ctorName);
      for (let i = 0; i < node.arguments.length; i++) {
        const argT = emitExpr(node.arguments[i]);
        if (calleeFn && calleeFn.params[i]) {
          coerce(argT, calleeFn.params[i].tsType);
        }
      }
      emitFlag('@call', ctorName);
      emitFlag('@js-construct', 'new');
      if (node.loc) emitFlag('@source-line', String(node.loc.line));
      emitLn('call ' + ctorName);
      curHasCalls = true;
      return 'obj';
    }

    case 'Call': {
      const calleeName = node.callee;
      // Check if calleeName is a local/param of type 'fn' — if so, this is
      // a closure call. Dispatch through host_call_by_name.
      const calleeVT = vt(calleeName);
      if (calleeVT && calleeVT.tsType === 'fn') {
        emitFlag('@js-construct', 'closure-call');
        if (node.loc) emitFlag('@source-line', String(node.loc.line));
        emitFlag('@call-by-name', calleeName);
        // Load name_hash from handle[0] and env from handle[4]
        emitGet(calleeName);
        emitLn('tee _t');          // _t = handle addr
        emitLn('load');            // name_hash
        // Emit user args (pad with 0 to 2 args). host_call_by_name takes:
        //   (name_hash, arg0, arg1, env_addr)
        const userArgs = node.arguments || [];
        if (userArgs.length > 2) {
          throw new Error('pars2nb: closure call with >2 args not supported in v1.6');
        }
        for (let i = 0; i < userArgs.length; i++) {
          const t = emitExpr(userArgs[i]);
          coerce(t, 'i32');
        }
        // Pad to 2 user args with 0
        for (let i = userArgs.length; i < 2; i++) {
          emitLn('push 0');
        }
        // env_addr = *(handle + 4)
        emitLn('get _t');
        emitLn('push 4');
        emitLn('add');
        emitLn('load');
        emitLn('call host_call_by_name');
        program.usesClosures = true;
        curHasCalls = true;
        return 'i32';
      }
      // Regular call
      const calleeFn = program.body.find(d => d.type === 'FunctionDeclaration' && d.name === calleeName);
      for (let i = 0; i < node.arguments.length; i++) {
        const argT = emitExpr(node.arguments[i]);
        if (calleeFn && calleeFn.params[i]) {
          coerce(argT, calleeFn.params[i].tsType);
        }
      }
      emitFlag('@call', calleeName);
      emitFlag('@js-construct', 'call');
      if (node.loc) emitFlag('@source-line', String(node.loc.line));
      emitLn('call ' + calleeName);
      curHasCalls = true;
      if (calleeFn) {
        return calleeFn.returns;
      }
      // External / unknown callee. Check the EXTERN_SIGS table to know if
      // it returns void (so ExpressionStatement won't emit a bogus drop).
      if (typeof EXTERN_SIGS !== 'undefined' && EXTERN_SIGS[calleeName]) {
        if (EXTERN_SIGS[calleeName].ret === 'void') return 'void';
      }
      return 'i32';
    }

    case 'MethodCall': {
      // console.log(x) — special form for device output.
      //   console.log("string literal")  → push <addr>; call host_print_str
      //   console.log(<int expr>)        → emit expr; call host_print
      // String must be a literal so we can place its bytes in module memory
      // at a known offset during init. Computed strings aren't supported here
      // until we have substrate-side js_string.nb.
      if (node.object && node.object.type === 'Identifier' &&
          node.object.name === 'console' && node.method === 'log') {
        if (node.arguments.length !== 1) {
          throw new Error(`pars2nb: console.log takes exactly one argument (line ${node.loc && node.loc.line})`);
        }
        const arg = node.arguments[0];
        if (arg.type === 'StringLiteral') {
          // Mark this literal as needing a NUL-terminated in-module byte buffer.
          const id = arg.poolId;
          if (!program._cstringPool) program._cstringPool = {};
          if (program._cstringPool[id] === undefined) {
            program._cstringPool[id] = -1; // offset assigned in init-emit pass
          }
          emitFlag('@console-log-str', String(id));
          if (node.loc) emitFlag('@source-line', String(node.loc.line));
          // We push a placeholder; finalize will rewrite to the real offset
          // once the init pass has assigned addresses. For now use a marker.
          emitLn(`push __cstr_${id}__`);
          emitLn('call host_print_str');
          program._usesPrintStr = true;
          return 'void';
        }
        // Integer / numeric expression
        const t = emitExpr(arg);
        coerce(t, 'i32');
        emitFlag('@console-log-int', '');
        if (node.loc) emitFlag('@source-line', String(node.loc.line));
        emitLn('call host_print');
        program._usesPrint = true;
        return 'void';
      }

      // Class static method call: ClassName.foo(args)
      if (node._staticCall) {
        const fnName = node._staticCall;
        const calleeFn = program.body.find(d => d.type === 'FunctionDeclaration' && d.name === fnName);
        for (let i = 0; i < node.arguments.length; i++) {
          const argT = emitExpr(node.arguments[i]);
          if (calleeFn && calleeFn.params[i]) {
            coerce(argT, calleeFn.params[i].tsType);
          }
        }
        emitFlag('@call', fnName);
        emitFlag('@js-construct', 'static-method-call');
        if (node.loc) emitFlag('@source-line', String(node.loc.line));
        emitLn('call ' + fnName);
        curHasCalls = true;
        if (calleeFn) {
          if (calleeFn.returns === 'obj') return 'obj';
          return calleeFn.returns;
        }
        return 'i32';
      }

      // Class instance method call: parstype tagged the node with _userMethod.
      if (node._userMethod) {
        const fnName = node._userMethod;
        const calleeFn = program.body.find(d => d.type === 'FunctionDeclaration' && d.name === fnName);
        // Receiver becomes first arg
        emitExpr(node.object);
        for (let i = 0; i < node.arguments.length; i++) {
          const argT = emitExpr(node.arguments[i]);
          if (calleeFn && calleeFn.params[i + 1]) {
            coerce(argT, calleeFn.params[i + 1].tsType);
          }
        }
        emitFlag('@call', fnName);
        emitFlag('@js-construct', 'method-call');
        if (node.loc) emitFlag('@source-line', String(node.loc.line));
        emitLn('call ' + fnName);
        curHasCalls = true;
        if (calleeFn) {
          if (calleeFn.returns === 'obj') return 'obj';
          return calleeFn.returns;
        }
        return 'i32';
      }

      // Namespace-style static methods: String.fromCharCode, Number.parseInt,
      // Math.abs, etc. Detected before evaluating the object as an
      // expression — String/Number/Math aren't real values.
      if (node.object.type === 'Identifier') {
        const ns = node.object.name;
        if (ns === 'String' && node.method === 'fromCharCode') {
          // alloc 1 byte, store n, return (1, addr)
          if (node.arguments.length !== 1) {
            throw new Error('pars2nb: String.fromCharCode takes 1 arg');
          }
          emitFlag('@js-construct', 'string-fromCharCode');
          if (node.loc) emitFlag('@source-line', String(node.loc.line));
          emitLn('push 1');
          emitLn('call mem_alloc');
          program.usesAlloc = true;
          emitLn('tee _t');                 // [addr], _t=addr
          // emit the char code, store as byte at addr
          const at = emitExpr(node.arguments[0]);
          coerce(at, 'i32');
          // Stack: [addr, val]
          emitLn('store8');
          // Result is (length=1, addr=_t) — push as a str
          emitLn('push 1');                 // len
          emitLn('get _t');                 // addr
          return 'str';
        }
        if (ns === 'Number' && (node.method === 'parseInt' || node.method === 'parseFloat')) {
          // parseInt(s) → atoi(s_addr). Note: atoi expects null-terminated;
          // we copy s into a fresh buffer with a 0 terminator.
          if (node.arguments.length < 1) {
            throw new Error(`pars2nb: ${node.method} takes 1 arg`);
          }
          if (node.method === 'parseFloat') {
            throw new Error('pars2nb: parseFloat needs an atof in substrate (not yet)');
          }
          emitFlag('@js-construct', 'parseInt');
          if (node.loc) emitFlag('@source-line', String(node.loc.line));
          const at = emitExpr(node.arguments[0]);
          if (at !== 'str') throw new Error('pars2nb: parseInt needs a string arg');
          // Stack: [len, addr]. Need to call atoi(addr_with_null_term).
          // Cheapest: alloc len+1, mcpy, store 0, atoi.
          emitLn('set _s_aa');              // pop addr
          emitLn('set _s_la');              // pop len
          emitLn('get _s_la');
          emitLn('push 1');
          emitLn('add');                    // len+1
          emitLn('call mem_alloc');
          program.usesAlloc = true;
          emitLn('tee _t');                 // [new_addr]
          // mcpy(new, src, len)
          emitLn('get _s_aa');              // src
          emitLn('get _s_la');              // len
          emitLn('call mcpy');
          program.usesMcpy = true;
          // Store 0 at new + len
          emitLn('get _t');
          emitLn('get _s_la');
          emitLn('add');
          emitLn('push 0');
          emitLn('store8');
          // atoi(new)
          emitLn('get _t');
          emitLn('call atoi');
          program.usesString = true;
          return 'i32';
        }
        if (ns === 'JSON' && node.method === 'parse') {
          // JSON.parse(s) — parses string s; returns root token index.
          // Result type is 'json' (a single i32: index 0).
          if (node.arguments.length !== 1) {
            throw new Error('pars2nb: JSON.parse takes 1 arg');
          }
          emitFlag('@js-construct', 'json-parse');
          if (node.loc) emitFlag('@source-line', String(node.loc.line));
          const at = emitExpr(node.arguments[0]);
          if (at !== 'str') throw new Error('pars2nb: JSON.parse needs a string arg');
          // Stack: [len, addr]. Need json_parse(addr, length).
          // Substrate API: json_parse(addr:i32, length:i32) -> void
          // So we want stack to be [addr, length].
          emitLn('set _s_aa');           // pop addr → _s_aa
          emitLn('set _s_la');           // pop len → _s_la
          emitLn('get _s_aa');           // push addr
          emitLn('get _s_la');           // push length
          emitLn('call json_parse');
          program.usesJson = true;
          // json_parse is void, so we push the root index (always 0).
          emitLn('push 0');
          return 'json';
        }
        if (ns === 'JSON' && node.method === 'stringify') {
          throw new Error('pars2nb: JSON.stringify not yet supported');
        }
      }

      const objT = emitExpr(node.object);
      // Built-in method dispatch: arr.push, arr.pop, str.toString, str.slice
      if (objT === 'arr') {
        if (node.method === 'push') {
          if (node.arguments.length !== 1) throw new Error('pars2nb: arr.push wants 1 arg');
          const at = emitExpr(node.arguments[0]);
          coerce(at, 'i32');
          emitLn('call arr_push');
          program.usesArray = true;
          emitFlag('@js-construct', 'array-push');
          // arr.push is void on substrate; pretend it returned i32 0 for
          // expression compatibility (statement context drops it)
          emitLn('push 0');
          return 'i32';
        }
        if (node.method === 'pop') {
          emitLn('call arr_pop');
          program.usesArray = true;
          emitFlag('@js-construct', 'array-pop');
          return 'i32';
        }
        // arr.indexOf(x) — linear scan, return i or -1
        if (node.method === 'indexOf' || node.method === 'includes') {
          if (node.arguments.length !== 1) throw new Error(`pars2nb: arr.${node.method} wants 1 arg`);
          emitFlag('@js-construct', 'array-' + node.method);
          // Stack: [arr_id]
          emitLn('set _t');                   // _t = arr_id
          const xt = emitExpr(node.arguments[0]);
          coerce(xt, 'i32');
          emitLn('set _str_n');               // _str_n = needle
          // result default: -1 for indexOf, 0 for includes
          emitLn('push ' + (node.method === 'indexOf' ? -1 : 0));
          emitLn('set _s_la');                // _s_la = result
          // i = 0
          emitLn('push 0');
          emitLn('set _str_i');
          emitLn('block');
          emitLn('loop');
          // i >= len? exit
          emitLn('get _str_i');
          emitLn('get _t');
          emitLn('call arr_len');
          emitLn('lt');
          emitLn('eqz');
          emitLn('branch 1');
          // arr_get(arr_id, i) == needle?
          emitLn('get _t');
          emitLn('get _str_i');
          emitLn('call arr_get');
          emitLn('get _str_n');
          emitLn('eq');
          emitLn('if');
          if (node.method === 'indexOf') {
            emitLn('get _str_i');
            emitLn('set _s_la');
          } else {
            emitLn('push 1');
            emitLn('set _s_la');
          }
          emitLn('jump 2');
          emitLn('end');
          // i++
          emitLn('get _str_i');
          emitLn('push 1');
          emitLn('add');
          emitLn('set _str_i');
          emitLn('jump 0');
          emitLn('end');
          emitLn('end');
          emitLn('get _s_la');
          program.usesArray = true;
          return 'i32';
        }
        // arr.slice(start, end) — alloc new arr, copy [start..end)
        if (node.method === 'slice') {
          if (node.arguments.length !== 2) throw new Error('pars2nb: arr.slice wants 2 args');
          emitFlag('@js-construct', 'array-slice');
          emitLn('set _t');                   // _t = src arr_id
          const startT = emitExpr(node.arguments[0]);
          coerce(startT, 'i32');
          emitLn('set _s_la');                // _s_la = start
          const endT = emitExpr(node.arguments[1]);
          coerce(endT, 'i32');
          emitLn('set _s_lb');                // _s_lb = end
          // new = arr_new(end - start) — use end-start as cap (or 16 min)
          emitLn('get _s_lb');
          emitLn('get _s_la');
          emitLn('sub');
          emitLn('call arr_new');
          emitLn('set _s_aa');                // _s_aa = dst arr_id
          // i = start
          emitLn('get _s_la');
          emitLn('set _str_i');
          emitLn('block');
          emitLn('loop');
          emitLn('get _str_i');
          emitLn('get _s_lb');
          emitLn('lt');
          emitLn('eqz');
          emitLn('branch 1');
          // arr_push(dst, arr_get(src, i))
          emitLn('get _s_aa');
          emitLn('get _t');
          emitLn('get _str_i');
          emitLn('call arr_get');
          emitLn('call arr_push');
          emitLn('get _str_i');
          emitLn('push 1');
          emitLn('add');
          emitLn('set _str_i');
          emitLn('jump 0');
          emitLn('end');
          emitLn('end');
          emitLn('get _s_aa');
          program.usesArray = true;
          return 'arr';
        }
        // arr.concat(other) — new arr with all elements of self then other
        if (node.method === 'concat') {
          if (node.arguments.length !== 1) throw new Error('pars2nb: arr.concat wants 1 arg');
          emitFlag('@js-construct', 'array-concat');
          emitLn('set _t');                   // _t = first arr_id
          const ot = emitExpr(node.arguments[0]);
          if (ot !== 'arr') throw new Error('pars2nb: arr.concat needs arr arg');
          emitLn('set _s_la');                // _s_la = second arr_id
          // dst = arr_new(len(a) + len(b))
          emitLn('get _t');
          emitLn('call arr_len');
          emitLn('get _s_la');
          emitLn('call arr_len');
          emitLn('add');
          emitLn('call arr_new');
          emitLn('set _s_aa');                // _s_aa = dst
          // copy from first
          emitLn('push 0');
          emitLn('set _str_i');
          emitLn('block');
          emitLn('loop');
          emitLn('get _str_i');
          emitLn('get _t');
          emitLn('call arr_len');
          emitLn('lt');
          emitLn('eqz');
          emitLn('branch 1');
          emitLn('get _s_aa');
          emitLn('get _t');
          emitLn('get _str_i');
          emitLn('call arr_get');
          emitLn('call arr_push');
          emitLn('get _str_i');
          emitLn('push 1');
          emitLn('add');
          emitLn('set _str_i');
          emitLn('jump 0');
          emitLn('end');
          emitLn('end');
          // copy from second
          emitLn('push 0');
          emitLn('set _str_i');
          emitLn('block');
          emitLn('loop');
          emitLn('get _str_i');
          emitLn('get _s_la');
          emitLn('call arr_len');
          emitLn('lt');
          emitLn('eqz');
          emitLn('branch 1');
          emitLn('get _s_aa');
          emitLn('get _s_la');
          emitLn('get _str_i');
          emitLn('call arr_get');
          emitLn('call arr_push');
          emitLn('get _str_i');
          emitLn('push 1');
          emitLn('add');
          emitLn('set _str_i');
          emitLn('jump 0');
          emitLn('end');
          emitLn('end');
          emitLn('get _s_aa');
          program.usesArray = true;
          return 'arr';
        }
        // arr.reverse() — in-place swap, return self
        if (node.method === 'reverse') {
          emitFlag('@js-construct', 'array-reverse');
          emitLn('set _t');                   // _t = arr_id
          // i = 0; j = len-1
          emitLn('push 0');
          emitLn('set _str_i');
          emitLn('get _t');
          emitLn('call arr_len');
          emitLn('push 1');
          emitLn('sub');
          emitLn('set _str_n');               // _str_n = j
          emitLn('block');
          emitLn('loop');
          emitLn('get _str_i');
          emitLn('get _str_n');
          emitLn('lt');
          emitLn('eqz');
          emitLn('branch 1');
          // tmp = arr_get(_t, i)
          emitLn('get _t');
          emitLn('get _str_i');
          emitLn('call arr_get');
          emitLn('set _s_la');                // _s_la = a[i]
          // arr_set(_t, i, arr_get(_t, j))
          emitLn('get _t');
          emitLn('get _str_i');
          emitLn('get _t');
          emitLn('get _str_n');
          emitLn('call arr_get');
          emitLn('call arr_set');
          // arr_set(_t, j, tmp)
          emitLn('get _t');
          emitLn('get _str_n');
          emitLn('get _s_la');
          emitLn('call arr_set');
          // i++; j--
          emitLn('get _str_i');
          emitLn('push 1');
          emitLn('add');
          emitLn('set _str_i');
          emitLn('get _str_n');
          emitLn('push 1');
          emitLn('sub');
          emitLn('set _str_n');
          emitLn('jump 0');
          emitLn('end');
          emitLn('end');
          emitLn('get _t');
          program.usesArray = true;
          return 'arr';
        }
        // arr.sort() — call substrate sort_asc on the array's underlying buffer
        // We don't have direct access to the buffer addr from the arr_id, but
        // we can sort by repeatedly comparing via arr_get/arr_set. Use insertion
        // sort for simplicity — fine for the usual small-array case in JS.
        if (node.method === 'sort') {
          emitFlag('@js-construct', 'array-sort');
          emitLn('set _t');                   // _t = arr_id
          // for i = 1; i < len; i++:
          //   key = a[i]; j = i - 1
          //   while j >= 0 && a[j] > key: a[j+1] = a[j]; j--
          //   a[j+1] = key
          emitLn('push 1');
          emitLn('set _str_i');               // _str_i = i
          emitLn('block');
          emitLn('loop');
          emitLn('get _str_i');
          emitLn('get _t');
          emitLn('call arr_len');
          emitLn('lt');
          emitLn('eqz');
          emitLn('branch 1');
          // key = a[i]
          emitLn('get _t');
          emitLn('get _str_i');
          emitLn('call arr_get');
          emitLn('set _s_la');                // _s_la = key
          // j = i - 1
          emitLn('get _str_i');
          emitLn('push 1');
          emitLn('sub');
          emitLn('set _str_n');               // _str_n = j
          // inner while
          emitLn('block');
          emitLn('loop');
          // exit if j < 0
          emitLn('get _str_n');
          emitLn('push 0');
          emitLn('lt');
          emitLn('if');
          emitLn('jump 2');
          emitLn('end');
          // exit if a[j] <= key
          emitLn('get _t');
          emitLn('get _str_n');
          emitLn('call arr_get');
          emitLn('get _s_la');
          emitLn('le');
          emitLn('if');
          emitLn('jump 2');
          emitLn('end');
          // a[j+1] = a[j]
          emitLn('get _t');
          emitLn('get _str_n');
          emitLn('push 1');
          emitLn('add');
          emitLn('get _t');
          emitLn('get _str_n');
          emitLn('call arr_get');
          emitLn('call arr_set');
          // j--
          emitLn('get _str_n');
          emitLn('push 1');
          emitLn('sub');
          emitLn('set _str_n');
          emitLn('jump 0');
          emitLn('end');
          emitLn('end');
          // a[j+1] = key
          emitLn('get _t');
          emitLn('get _str_n');
          emitLn('push 1');
          emitLn('add');
          emitLn('get _s_la');
          emitLn('call arr_set');
          // i++
          emitLn('get _str_i');
          emitLn('push 1');
          emitLn('add');
          emitLn('set _str_i');
          emitLn('jump 0');
          emitLn('end');
          emitLn('end');
          emitLn('get _t');                   // return self
          program.usesArray = true;
          return 'arr';
        }
        if (['map','filter','forEach','reduce'].includes(node.method)) {
          // Higher-order: inline-emit a loop with the arrow's body.
          // The arrow value is at node.arguments[0] (and for reduce,
          // the initial value at node.arguments[1]).
          const arrow = node.arguments[0];
          if (!arrow || arrow.type !== 'ArrowFunction') {
            throw new Error(`pars2nb: ${node.method} requires an arrow function arg in v0.6`);
          }
          return emitArrayHOF(node.method, arrow, node);
        }
      }
      if (objT === 'str') {
        if (node.method === 'slice') {
          // s.slice(start, end) → alloc(end-start), mcpy(new, s_addr+start, end-start)
          if (node.arguments.length !== 2) {
            throw new Error('pars2nb: s.slice wants 2 args (start, end) in v0.5');
          }
          emitFlag('@js-construct', 'string-slice');
          if (node.loc) emitFlag('@source-line', String(node.loc.line));
          // Stack: [s_len, s_addr]
          emitLn('set _s_aa');              // s_addr
          emitLn('set _s_la');              // s_len
          const startT = emitExpr(node.arguments[0]);
          coerce(startT, 'i32');
          emitLn('set _s_lb');              // start
          const endT = emitExpr(node.arguments[1]);
          coerce(endT, 'i32');
          emitLn('set _s_ab');              // end
          // length = end - start
          emitLn('get _s_ab');
          emitLn('get _s_lb');
          emitLn('sub');
          emitLn('tee _t');                 // _t = newlen
          emitLn('call mem_alloc');
          program.usesAlloc = true;
          // Stack: [new_addr]; need to mcpy(new_addr, s_addr+start, newlen)
          emitLn('tee _s_la');              // _s_la = new_addr (reuse scratch)
          emitLn('get _s_aa');              // s_addr
          emitLn('get _s_lb');              // start
          emitLn('add');                    // s_addr + start
          emitLn('get _t');                 // newlen
          emitLn('call mcpy');
          program.usesMcpy = true;
          // Result: [newlen, new_addr]
          emitLn('get _t');                 // newlen
          emitLn('get _s_la');              // new_addr
          return 'str';
        }
        // s.toString() is a no-op for strings
        if (node.method === 'toString') {
          emitFlag('@js-construct', 'string-toString');
          // Stack already has [len, addr]; no-op.
          return 'str';
        }
        // s.charCodeAt(i) → load8 at (addr + i)
        if (node.method === 'charCodeAt') {
          if (node.arguments.length !== 1) throw new Error('pars2nb: s.charCodeAt wants 1 arg');
          emitFlag('@js-construct', 'string-charCodeAt');
          // Stack: [len, addr]
          emitLn('set _s_aa');           // addr
          emitLn('drop');                 // drop len
          const ix = emitExpr(node.arguments[0]);
          coerce(ix, 'i32');
          emitLn('get _s_aa');
          emitLn('add');
          emitLn('load8');
          return 'i32';
        }
        // s.startsWith(p) and s.endsWith(p):
        //   build a tiny inline routine that:
        //     - checks length condition
        //     - calls mcmp on the addr range
        //     - returns 1 or 0
        if (node.method === 'startsWith' || node.method === 'endsWith') {
          emitFlag('@js-construct', 'string-' + node.method);
          // Stack: [s_len, s_addr]
          emitLn('set _s_aa');           // s_addr
          emitLn('set _s_la');           // s_len
          const argT = emitExpr(node.arguments[0]);
          if (argT !== 'str') throw new Error(`pars2nb: ${node.method}() needs string arg`);
          // Stack: [p_len, p_addr]
          emitLn('set _s_ab');           // p_addr
          emitLn('set _s_lb');           // p_len
          // if (p_len > s_len) return 0; else return mcmp(s_addr [+ offset], p_addr, p_len) == 0
          emitLn('get _s_lb');           // p_len
          emitLn('get _s_la');           // s_len
          emitLn('gt');                  // p_len > s_len?
          emitLn('if');
          emitLn('push 0');
          emitLn('else');
          if (node.method === 'startsWith') {
            emitLn('get _s_aa');           // s_addr
          } else {
            // endsWith: compare at s_addr + (s_len - p_len)
            emitLn('get _s_aa');
            emitLn('get _s_la');
            emitLn('add');
            emitLn('get _s_lb');
            emitLn('sub');
          }
          emitLn('get _s_ab');           // p_addr
          emitLn('get _s_lb');           // p_len
          emitLn('call mcmp');
          program.usesMcpy = true;
          emitLn('eqz');                 // mcmp == 0 → match
          emitLn('end');
          return 'i32';
        }
        // s.includes(sub) and s.indexOf(sub) — linear search with mcmp
        if (node.method === 'includes' || node.method === 'indexOf') {
          emitFlag('@js-construct', 'string-' + node.method);
          // Stack: [s_len, s_addr]
          emitLn('set _s_aa');           // s_addr
          emitLn('set _s_la');           // s_len
          const argT = emitExpr(node.arguments[0]);
          if (argT !== 'str') throw new Error(`pars2nb: s.${node.method}() needs string arg`);
          emitLn('set _s_ab');           // sub_addr
          emitLn('set _s_lb');           // sub_len
          // sentinel value
          const wantIdx = node.method === 'indexOf';
          // local _t = -1 (result if not found) or 0 (found-flag)
          emitLn('push ' + (wantIdx ? -1 : 0));
          emitLn('set _t');
          // i = 0
          emitLn('push 0');
          emitLn('set _str_i');
          // limit = s_len - sub_len; if negative, skip loop
          emitLn('get _s_la');
          emitLn('get _s_lb');
          emitLn('sub');
          emitLn('set _str_n');           // _str_n = s_len - sub_len (max valid i)
          // if _str_n < 0, sub can't fit
          emitLn('get _str_n');
          emitLn('push 0');
          emitLn('lt');
          emitLn('if');
          // skip — leave _t as default
          emitLn('else');
          emitLn('block');
          emitLn('loop');
          // i > limit → exit
          emitLn('get _str_i');
          emitLn('get _str_n');
          emitLn('gt');
          emitLn('branch 1');
          // if mcmp(s_addr+i, sub_addr, sub_len) == 0 → found
          emitLn('get _s_aa');
          emitLn('get _str_i');
          emitLn('add');
          emitLn('get _s_ab');
          emitLn('get _s_lb');
          emitLn('call mcmp');
          program.usesMcpy = true;
          emitLn('eqz');
          emitLn('if');
          emitLn('push ' + (wantIdx ? 0 : 1));   // placeholder; replaced below
          if (wantIdx) {
            emitLn('drop');
            emitLn('get _str_i');
          }
          emitLn('set _t');
          emitLn('jump 2');             // exit if, loop, AND block
          emitLn('end');
          // i++
          emitLn('get _str_i');
          emitLn('push 1');
          emitLn('add');
          emitLn('set _str_i');
          emitLn('jump 0');
          emitLn('end');
          emitLn('end');
          emitLn('end');
          emitLn('get _t');
          return 'i32';
        }
        // s.repeat(n) — alloc(len*n), copy n times
        if (node.method === 'repeat') {
          emitFlag('@js-construct', 'string-repeat');
          // Stack: [s_len, s_addr]
          emitLn('set _s_aa');           // s_addr
          emitLn('set _s_la');           // s_len
          const nT = emitExpr(node.arguments[0]);
          coerce(nT, 'i32');
          emitLn('set _s_lb');           // n
          // new_len = s_len * n
          emitLn('get _s_la');
          emitLn('get _s_lb');
          emitLn('mul');
          emitLn('tee _t');              // _t = new_len
          emitLn('call mem_alloc');
          program.usesAlloc = true;
          emitLn('set _s_ab');           // new_addr
          // loop: for i in 0..n: mcpy(new_addr + i*s_len, s_addr, s_len)
          emitLn('push 0');
          emitLn('set _str_i');
          emitLn('block');
          emitLn('loop');
          emitLn('get _str_i');
          emitLn('get _s_lb');           // n
          emitLn('lt');
          emitLn('eqz');
          emitLn('branch 1');
          emitLn('get _s_ab');           // new_addr
          emitLn('get _str_i');
          emitLn('get _s_la');           // s_len
          emitLn('mul');
          emitLn('add');                  // dest = new_addr + i*s_len
          emitLn('get _s_aa');           // s_addr
          emitLn('get _s_la');
          emitLn('call mcpy');
          program.usesMcpy = true;
          emitLn('get _str_i');
          emitLn('push 1');
          emitLn('add');
          emitLn('set _str_i');
          emitLn('jump 0');
          emitLn('end');
          emitLn('end');
          // Result: [new_len, new_addr]
          emitLn('get _t');
          emitLn('get _s_ab');
          return 'str';
        }
        // s.toUpperCase() / s.toLowerCase() — alloc + byte transform
        if (node.method === 'toUpperCase' || node.method === 'toLowerCase') {
          emitFlag('@js-construct', 'string-' + node.method);
          // Stack: [len, addr]
          emitLn('set _s_aa');           // src_addr
          emitLn('tee _s_la');           // _s_la = len, also keep on stack
          // alloc len bytes
          emitLn('call mem_alloc');
          program.usesAlloc = true;
          emitLn('set _s_ab');           // new_addr
          // Loop i in 0..len: byte = load8(src+i); if in range, ±32; store8 to new+i
          emitLn('push 0');
          emitLn('set _str_i');
          emitLn('block');
          emitLn('loop');
          emitLn('get _str_i');
          emitLn('get _s_la');           // len
          emitLn('lt');
          emitLn('eqz');
          emitLn('branch 1');
          emitLn('get _s_aa');           // src
          emitLn('get _str_i');
          emitLn('add');
          emitLn('load8');
          emitLn('set _t');              // byte
          // Transform
          if (node.method === 'toUpperCase') {
            // if byte >= 'a' && byte <= 'z', subtract 32
            emitLn('get _t');
            emitLn('push 97');
            emitLn('ge');
            emitLn('get _t');
            emitLn('push 122');
            emitLn('le');
            emitLn('and');
            emitLn('if');
            emitLn('get _t');
            emitLn('push 32');
            emitLn('sub');
            emitLn('set _t');
            emitLn('end');
          } else {
            // if byte >= 'A' && byte <= 'Z', add 32
            emitLn('get _t');
            emitLn('push 65');
            emitLn('ge');
            emitLn('get _t');
            emitLn('push 90');
            emitLn('le');
            emitLn('and');
            emitLn('if');
            emitLn('get _t');
            emitLn('push 32');
            emitLn('add');
            emitLn('set _t');
            emitLn('end');
          }
          // store8(new+i, byte)
          emitLn('get _s_ab');
          emitLn('get _str_i');
          emitLn('add');
          emitLn('get _t');
          emitLn('store8');
          emitLn('get _str_i');
          emitLn('push 1');
          emitLn('add');
          emitLn('set _str_i');
          emitLn('jump 0');
          emitLn('end');
          emitLn('end');
          // Result: [len, new_addr]
          emitLn('get _s_la');
          emitLn('get _s_ab');
          return 'str';
        }
        // s.trim() — find first/last non-whitespace, slice
        if (node.method === 'trim') {
          emitFlag('@js-construct', 'string-trim');
          // Stack: [len, addr]
          emitLn('set _s_aa');           // addr
          emitLn('set _s_la');           // len
          // Find start: first i where byte(addr+i) is not space/tab/newline
          emitLn('push 0');
          emitLn('set _str_i');
          emitLn('block');
          emitLn('loop');
          emitLn('get _str_i');
          emitLn('get _s_la');
          emitLn('lt');
          emitLn('eqz');
          emitLn('branch 1');
          // byte = load8(addr + i)
          emitLn('get _s_aa');
          emitLn('get _str_i');
          emitLn('add');
          emitLn('load8');
          emitLn('set _t');
          // is whitespace? (32 space, 9 tab, 10 lf, 13 cr)
          emitLn('get _t');
          emitLn('push 32');
          emitLn('eq');
          emitLn('get _t');
          emitLn('push 9');
          emitLn('eq');
          emitLn('or');
          emitLn('get _t');
          emitLn('push 10');
          emitLn('eq');
          emitLn('or');
          emitLn('get _t');
          emitLn('push 13');
          emitLn('eq');
          emitLn('or');
          emitLn('eqz');                 // not whitespace?
          emitLn('if');
          emitLn('jump 2');             // exit if, loop, block
          emitLn('end');
          emitLn('get _str_i');
          emitLn('push 1');
          emitLn('add');
          emitLn('set _str_i');
          emitLn('jump 0');
          emitLn('end');
          emitLn('end');
          emitLn('get _str_i');
          emitLn('set _str_n');           // _str_n = start
          // Find end: last i where byte is not whitespace (scan backwards)
          emitLn('get _s_la');
          emitLn('push 1');
          emitLn('sub');
          emitLn('set _str_i');
          emitLn('block');
          emitLn('loop');
          emitLn('get _str_i');
          emitLn('get _str_n');
          emitLn('lt');
          emitLn('if');
          emitLn('jump 2');
          emitLn('end');
          emitLn('get _s_aa');
          emitLn('get _str_i');
          emitLn('add');
          emitLn('load8');
          emitLn('set _t');
          emitLn('get _t');
          emitLn('push 32');
          emitLn('eq');
          emitLn('get _t');
          emitLn('push 9');
          emitLn('eq');
          emitLn('or');
          emitLn('get _t');
          emitLn('push 10');
          emitLn('eq');
          emitLn('or');
          emitLn('get _t');
          emitLn('push 13');
          emitLn('eq');
          emitLn('or');
          emitLn('eqz');
          emitLn('if');
          emitLn('jump 2');
          emitLn('end');
          emitLn('get _str_i');
          emitLn('push 1');
          emitLn('sub');
          emitLn('set _str_i');
          emitLn('jump 0');
          emitLn('end');
          emitLn('end');
          // new_len = _str_i + 1 - _str_n
          emitLn('get _str_i');
          emitLn('push 1');
          emitLn('add');
          emitLn('get _str_n');
          emitLn('sub');
          emitLn('set _t');               // _t = new_len
          // if new_len <= 0, return empty string
          emitLn('get _t');
          emitLn('push 0');
          emitLn('le');
          emitLn('if');
          emitLn('push 0');
          emitLn('push 0');
          emitLn('else');
          emitLn('get _t');
          emitLn('call mem_alloc');
          program.usesAlloc = true;
          emitLn('set _s_ab');             // new_addr
          emitLn('get _s_ab');
          emitLn('get _s_aa');
          emitLn('get _str_n');
          emitLn('add');                  // src + start
          emitLn('get _t');                // newlen
          emitLn('call mcpy');
          program.usesMcpy = true;
          emitLn('get _t');
          emitLn('get _s_ab');
          emitLn('end');
          return 'str';
        }
        // s.match(r) and s.search(r) — regex methods on string side
        if ((node.method === 'match' || node.method === 'search') &&
            node.arguments[0] && node.arguments[0].tsType === 'regex') {
          // Stack: [s_len, s_addr]
          emitLn('set _s_aa');
          emitLn('set _s_la');
          emitExpr(node.arguments[0]);   // [pat_len, pat_addr]
          emitLn('set _s_ab');
          emitLn('set _s_lb');
          emitLn('get _s_aa');
          emitLn('get _s_la');
          emitLn('get _s_ab');
          emitLn('get _s_lb');
          if (node.method === 'search') {
            emitLn('call rx_find');
          } else {
            // s.match(r): return matched-length (0 if no match)
            emitLn('call rx_match');
            emitLn('if');
            emitLn('call rx_len');
            emitLn('else');
            emitLn('push 0');
            emitLn('end');
          }
          program.usesRegex = true;
          emitFlag('@js-construct', 'string-' + node.method + '-regex');
          return 'i32';
        }
      }
      if (objT === 'json') {
        // Stack: [j_idx]
        if (node.method === 'intValue') {
          emitFlag('@js-construct', 'json-intValue');
          emitLn('call json_int');
          program.usesJson = true;
          return 'i32';
        }
        if (node.method === 'strValue') {
          emitFlag('@js-construct', 'json-strValue');
          // Need (len, addr) on stack. We have j_idx; need to call
          // json_str_len(idx) and json_str_addr(idx). Save idx in _t.
          emitLn('tee _t');                 // dup, store in _t
          emitLn('call json_str_len');      // pops idx, pushes len
          emitLn('get _t');
          emitLn('call json_str_addr');     // push addr
          program.usesJson = true;
          return 'str';
        }
        if (node.method === 'boolValue') {
          // True if type==2 and ival==1. For now just call json_int —
          // shim stores 1/0 in ival for bools.
          emitFlag('@js-construct', 'json-boolValue');
          emitLn('call json_int');
          program.usesJson = true;
          return 'i32';
        }
        if (node.method === 'typeOf') {
          emitFlag('@js-construct', 'json-typeOf');
          emitLn('call json_type');
          program.usesJson = true;
          return 'i32';
        }
      }
      if (objT === 'regex') {
        // Stack: [pat_len, pat_addr]
        if (node.method === 'test' || node.method === 'exec') {
          if (node.arguments.length !== 1) {
            throw new Error(`pars2nb: r.${node.method} wants 1 arg`);
          }
          // Save pat (currently on stack) into _s_lb, _s_ab
          emitLn('set _s_ab');           // pop pat_addr
          emitLn('set _s_lb');           // pop pat_len
          const at = emitExpr(node.arguments[0]);
          if (at !== 'str') throw new Error(`pars2nb: r.${node.method} needs string arg`);
          // Stack: [s_len, s_addr]
          emitLn('set _s_aa');
          emitLn('set _s_la');
          // Substrate: rx_match(txt:i32, tlen:i32, pat:i32, plen:i32) → i32
          emitLn('get _s_aa');           // txt
          emitLn('get _s_la');           // tlen
          emitLn('get _s_ab');           // pat
          emitLn('get _s_lb');           // plen
          if (node.method === 'test') {
            emitLn('call rx_match');
          } else {
            emitLn('call rx_find');
          }
          program.usesRegex = true;
          emitFlag('@js-construct', 'regex-' + node.method);
          return 'i32';
        }
      }
      if (objT === 'i32' || objT === 'f32') {
        if (node.method === 'toString') {
          // (n).toString() → alloc 16 bytes (max int width), fmt_int(n, addr),
          // result is (fmt_len(), addr).
          emitFlag('@js-construct', 'number-toString');
          if (node.loc) emitFlag('@source-line', String(node.loc.line));
          // Stack has [n]
          emitLn('set _s_la');              // _s_la = n
          emitLn('push 16');
          emitLn('call mem_alloc');
          program.usesAlloc = true;
          emitLn('tee _t');                 // _t = addr
          // fmt_int(n, addr)
          emitLn('get _s_la');              // n
          emitLn('get _t');                 // addr
          emitLn('call fmt_int');
          program.usesFmt = true;
          // length = fmt_len()
          emitLn('call fmt_len');
          // Stack: [len]; want [len, addr]
          emitLn('get _t');                 // addr
          return 'str';
        }
      }
      throw new Error(`pars2nb: unknown method call ${objT}.${node.method}`);
    }

    case 'MemberAccess': {
      // Class static field: emit the literal value directly.
      // parstype attached the literal's value via _staticField/_staticValue.
      if (node._staticField) {
        // Look up the actual literal value from the program-level class table.
        // We stashed it on the node via parstype's staticFields map; for
        // simplicity, find the class registry entry on program if we have it.
        // The node carries its tsType already; we re-emit the value.
        const cn = node._staticField.className;
        const fn = node._staticField.fieldName;
        // Look up from program.body's class registry. parstype attached
        // staticFields on each ClassDeclaration in resolvedClasses, but
        // those don't survive serialization. Easiest path: parstype
        // copies the literal value onto the node itself.
        // We expect parstype to have set node._staticValue.
        if (node._staticValue !== undefined) {
          const v = node._staticValue;
          if (typeof v === 'number') {
            emitLn('push ' + v);
            return 'i32';
          }
        }
        throw new Error(`pars2nb: static field ${cn}.${fn} value not resolved`);
      }
      const objT = emitExpr(node.object);
      const prop = node.property;
      if (objT === 'str' && prop === 'length') {
        emitLn('drop');                            // drop addr, keep len
        emitFlag('@js-construct', 'string-length');
        return 'i32';
      }
      if (objT === 'arr' && prop === 'length') {
        emitLn('call arr_len');
        program.usesArray = true;
        emitFlag('@js-construct', 'array-length');
        return 'i32';
      }
      if (objT === 'dict' && prop === 'length') {
        emitLn('call map_count');
        program.usesDict = true;
        emitFlag('@js-construct', 'dict-length');
        return 'i32';
      }
      if (objT === 'json') {
        if (prop === 'length') {
          // For arrays. For non-arrays json_arr_len returns 0.
          emitLn('call json_arr_len');
          program.usesJson = true;
          emitFlag('@js-construct', 'json-length');
          return 'i32';
        }
        // j.<name> → json_obj_field(j, key_len, key_addr)
        // Stack now: [j_idx]
        // Need to push key_len, key_addr by interning the property name
        // as a string literal.
        emitFlag('@js-construct', 'json-field');
        emitFlag('@json-field', prop);
        const poolId = internLiteral(prop);
        const poolEntry = stringPool[poolId];
        emitLn('push ' + poolEntry.byteLen);
        emitLn('push ' + poolId);
        emitLn('call host_js_str_intern');
        program.usesJsStrings = true;
        // Stack now: [j_idx, key_len, key_addr]. json_obj_field takes
        // (obj_idx, key_len, key_addr). Args pushed in order.
        emitLn('call json_obj_field');
        program.usesJson = true;
        return 'json';
      }
      if (objT === 'obj') {
        const sh = node.object.shape;
        if (sh == null || sh < 0) {
          throw new Error(`pars2nb: field access ${prop} on unknown shape`);
        }
        const shape = program.shapes.find(s => s.id === sh);
        const f = shape.fields.find(f => f.name === prop);
        if (!f) throw new Error(`pars2nb: shape ${sh} has no field ${prop}`);
        if (f.type === 'str') {
          // Stack: [..., addr]. Emit [..., len, addr].
          emitLn('tee _t');
          emitLn('drop');
          emitLn('get _t');
          if (f.offset !== 0) { emitLn('push ' + f.offset); emitLn('add'); }
          emitLn('load');
          emitLn('get _t');
          emitLn('push ' + (f.offset + 4));
          emitLn('add');
          emitLn('load');
          emitFlag('@js-construct', 'field-read');
          return 'str';
        }
        if (f.offset !== 0) { emitLn('push ' + f.offset); emitLn('add'); }
        emitLn(f.type === 'f32' ? 'fload' : 'load');
        emitFlag('@js-construct', 'field-read');
        return f.type;
      }
      throw new Error(`pars2nb: member access .${prop} on ${objT}`);
    }

    case 'IndexAccess': {
      const objT = emitExpr(node.object);
      if (objT === 'arr') {
        const it = emitExpr(node.index);
        coerce(it, 'i32');
        emitLn('call arr_get');
        program.usesArray = true;
        emitFlag('@js-construct', 'array-index');
        return 'i32';
      }
      if (objT === 'str') {
        // Stack: [len, addr]. Want load8(addr + idx).
        emitLn('set _t');     // pop addr → _t
        emitLn('drop');       // drop len
        emitLn('get _t');
        const it = emitExpr(node.index);
        coerce(it, 'i32');
        emitLn('add');
        emitLn('load8');
        emitFlag('@js-construct', 'string-index');
        return 'i32';
      }
      if (objT === 'dict') {
        // map_get(map_id, key_or_hashed_key)
        // Index is on stack as the dict id was just pushed, key value next.
        const it = emitExpr(node.index);
        if (it === 'str') {
          emitLn('call host_js_str_hash');
          program.usesJsStrings = true;
        } else {
          coerce(it, 'i32');
        }
        emitLn('call map_get');
        program.usesDict = true;
        emitFlag('@js-construct', 'dict-index');
        return 'i32';
      }
      if (objT === 'json') {
        // Indexing into json: integer index → json_arr_get,
        //                     string index  → json_obj_field
        const it = emitExpr(node.index);
        if (it === 'str') {
          // [j_idx, len, addr] → json_obj_field
          emitLn('call json_obj_field');
        } else {
          coerce(it, 'i32');
          emitLn('call json_arr_get');
        }
        program.usesJson = true;
        emitFlag('@js-construct', 'json-index');
        return 'json';
      }
      throw new Error(`pars2nb: index access on ${objT}`);
    }

    case 'PreUpdate':
    case 'PostUpdate': {
      // ++x / --x / x++ / x--
      const target = node.target;
      if (target.type !== 'Identifier') {
        throw new Error('pars2nb: ++/-- on non-identifier not supported in v0.4');
      }
      const t = vt(target.name).tsType;
      if (t === 'str' || t === 'obj' || t === 'arr') {
        throw new Error(`pars2nb: ++/-- on ${t}`);
      }
      emitGet(target.name);
      if (node.type === 'PostUpdate') {
        // leave old value on stack, update var
        emitLn('dup');
        emitLn(t === 'f32' ? 'pushf 1' : 'push 1');
        emitLn(t === 'f32' ? (node.op === '++' ? 'fadd' : 'fsub') : (node.op === '++' ? 'add' : 'sub'));
        emitLn('set ' + target.name);
        return t;
      } else {
        emitLn(t === 'f32' ? 'pushf 1' : 'push 1');
        emitLn(t === 'f32' ? (node.op === '++' ? 'fadd' : 'fsub') : (node.op === '++' ? 'add' : 'sub'));
        emitLn('tee ' + target.name);
        return t;
      }
    }

    case 'AssignmentExpr': {
      // Statements use AssignmentExpr too if not hoisted by js2pars.
      // Treat like an assignment statement that leaves the value on stack.
      // We support only Identifier targets for the expression form.
      if (node.target.type !== 'Identifier') {
        throw new Error('pars2nb: AssignmentExpr to non-identifier not supported');
      }
      const target = node.target;
      const op = node.op || '=';
      const lhsT = vt(target.name).tsType;
      if (op !== '=') {
        // Compound op: a OP= expr → a = a OP expr; leave value on stack.
        if (lhsT === 'str' || lhsT === 'obj' || lhsT === 'arr') {
          throw new Error(`pars2nb: compound op ${op} not supported on ${lhsT} in expression position`);
        }
        emitFlag('@compound', target.name + ' ' + op);
        emitLn('get ' + target.name);
        const rhsT = emitExpr(node.value);
        coerce(rhsT, lhsT);
        const baseOp = op.slice(0, op.length - 1);
        switch (baseOp) {
          case '+': emitLn(fop('add', lhsT)); break;
          case '-': emitLn(fop('sub', lhsT)); break;
          case '*': emitLn(fop('mul', lhsT)); break;
          case '/': emitLn(fop('div', lhsT)); break;
          case '%': emitLn('mod'); break;
          case '&': emitLn('and'); break;
          case '|': emitLn('or'); break;
          case '^': emitLn('xor'); break;
          case '<<': emitLn('shl'); break;
          case '>>': case '>>>': emitLn('shr'); break;
          default: throw new Error(`pars2nb: unknown compound op ${op}`);
        }
        // Now stack has the new value; tee to leave it there.
        emitLn('tee ' + target.name);
        return lhsT;
      }
      const rhsT = emitExpr(node.value);
      coerce(rhsT, lhsT);
      // Tee-equivalent: leave value on stack. For str (2 slots) we'd need
      // dup ×2 — not supported in v0.4 except for primitives.
      if (lhsT === 'str' || lhsT === 'obj' || lhsT === 'arr') {
        // Set then re-get — costlier but simple
        emitSet(target.name);
        emitGet(target.name);
      } else {
        emitLn('tee ' + target.name);
      }
      return lhsT;
    }

    case 'ObjectLiteral': {
      const sh = node.shape;
      const shape = program.shapes.find(s => s.id === sh);
      emitFlag('@js-construct', 'object-literal');
      emitFlag('@js-shape', `${sh} { ${shape.fields.map(f => `${f.name}:${f.type}@${f.offset}`).join(', ')} }`);
      if (node.loc) emitFlag('@source-line', String(node.loc.line));
      // Pick a depth-numbered scratch name for THIS object's base, so that
      // nested literals (which use their own deeper scratch) don't clobber
      // the parent's base mid-way through field initialization.
      objLitDepth++;
      const baseName = '_objbase' + objLitDepth;
      objLitDepthMax = Math.max(objLitDepthMax, objLitDepth);
      try {
        emitLn('push ' + shape.totalSize);
        emitLn('call mem_alloc');
        program.usesAlloc = true;
        emitLn('set ' + baseName);
        // Store each property.
        for (const prop of node.properties) {
          const f = shape.fields.find(f => f.name === prop.name);
          emitFlag('@json-key', prop.name);   // Cas9: preserve original key spelling
          if (f.type === 'str') {
            // Compute value first; save into _s_la/_s_aa scratches.
            emitExpr(prop.value);
            emitLn('set _s_aa');
            emitLn('set _s_la');
            // Store len at offset
            emitLn('get ' + baseName);
            if (f.offset !== 0) { emitLn('push ' + f.offset); emitLn('add'); }
            emitLn('get _s_la');
            emitLn('store');
            // Store addr at offset+4
            emitLn('get ' + baseName);
            emitLn('push ' + (f.offset + 4));
            emitLn('add');
            emitLn('get _s_aa');
            emitLn('store');
          } else {
            // For non-str: compute address first, leave on stack, emit value
            // (which may use deeper scratch names — won't touch baseName).
            emitLn('get ' + baseName);
            if (f.offset !== 0) { emitLn('push ' + f.offset); emitLn('add'); }
            const vt2 = emitExpr(prop.value);
            coerce(vt2, f.type);
            emitLn(f.type === 'f32' ? 'fstore' : 'store');
          }
        }
        emitLn('get ' + baseName);
      } finally {
        objLitDepth--;
      }
      return 'obj';
    }

    case 'ArrayLiteral': {
      emitFlag('@js-construct', 'array-literal');
      if (node.loc) emitFlag('@source-line', String(node.loc.line));
      const cap = Math.max(node.elements.length, 16);
      emitLn('push ' + cap);
      emitLn('call arr_new');
      program.usesArray = true;
      emitLn('tee _t');
      emitLn('drop');
      for (const el of node.elements) {
        emitLn('get _t');
        const t = emitExpr(el);
        coerce(t, 'i32');
        emitLn('call arr_push');
      }
      emitLn('get _t');
      return 'arr';
    }
    case 'DictLiteral': {
      emitFlag('@js-construct', 'dict-literal');
      if (node.loc) emitFlag('@source-line', String(node.loc.line));
      const cap = Math.max(node.entries.length * 2, 16);
      emitLn('push ' + cap);
      emitLn('call map_new');
      program.usesDict = true;
      emitLn('tee _t');
      emitLn('drop');
      for (const ent of node.entries) {
        // map_set(map_id, key_hash, val)
        emitLn('get _t');             // map id
        const kt = emitExpr(ent.key);
        if (kt === 'str') {
          // hash the (len, addr) string. host_js_str_hash takes (len, addr)
          // and returns i32. The strings on stack are [len, addr].
          emitLn('call host_js_str_hash');
          program.usesJsStrings = true;
        } else {
          // i32 key — pass directly. map_set hashes internally.
        }
        const vt = emitExpr(ent.value);
        coerce(vt, 'i32');
        emitLn('call map_set');
      }
      emitLn('get _t');
      return 'dict';
    }

    case 'ArrowFunction': {
      // Escaping arrow → emit fn-handle creation site.
      // The arrow body itself has been hoisted to a top-level function
      // named arrow._hoistName by emitClosureFunction.
      //
      // Build:
      //   1. alloc env struct: alloc(captures.length * 4)
      //   2. populate env: for each capture, store current value at offset
      //   3. alloc fn-handle: alloc(8)
      //   4. store name_hash at offset 0
      //   5. store env_addr at offset 4
      //   6. return handle address (i32, type 'fn')
      if (!node._escapes) {
        throw new Error('pars2nb: ArrowFunction without _escapes — should have been inlined');
      }
      emitFlag('@js-construct', 'closure');
      if (node.loc) emitFlag('@source-line', String(node.loc.line));
      emitFlag('@closure-name', node._hoistName);
      const captures = node._captureList || [];
      const envSize = Math.max(captures.length * 4, 4);

      program.usesAlloc = true;
      program.usesClosures = true;

      // 1. alloc env
      emitLn('push ' + envSize);
      emitLn('call mem_alloc');
      emitLn('set _t');                  // _t = env_addr (will hold)

      // 2. populate env with current values of captures
      for (let i = 0; i < captures.length; i++) {
        emitLn('get _t');                // env base
        if (i * 4 !== 0) {
          emitLn('push ' + (i * 4));
          emitLn('add');
        }
        emitGet(captures[i]);            // current value
        emitLn('store');
      }

      // 3. alloc fn-handle (8 bytes: hash@0, env@4)
      emitLn('push 8');
      emitLn('call mem_alloc');
      emitLn('set _s_la');                // _s_la = handle (reusing scratch)

      // 4. name_hash @ 0 — emit the FNV-1a hash of the name as a constant.
      const nameHash = fnv1aHashStr(node._hoistName);
      emitLn('get _s_la');
      emitLn('push ' + nameHash);
      emitLn('store');

      // 5. env_addr @ 4
      emitLn('get _s_la');
      emitLn('push 4');
      emitLn('add');
      emitLn('get _t');
      emitLn('store');

      // 6. return handle
      emitLn('get _s_la');
      return 'fn';
    }
  }
  throw new Error('pars2nb: unhandled expression type ' + node.type);
}

// ─── Statement emitter ─────────────────────────────────────────────────────

function emitStmt(stmt) {
  if (!stmt) return;
  switch (stmt.type) {
    case 'Block':
      for (const s of stmt.body) emitStmt(s);
      return;

    case 'EmptyStatement':
      return;

    case 'ExpressionStatement': {
      const t = emitExpr(stmt.expression);
      emitDrop(t);
      return;
    }

    case 'VarDeclaration': {
      if (stmt.init) {
        const t = emitExpr(stmt.init);
        const declT = vt(stmt.name).tsType;
        coerce(t, declT);
        emitFlag('@declaration', stmt.name + ' : ' + declT +
          (declT === 'obj' && stmt.shape >= 0 ? ' shape ' + stmt.shape : ''));
        emitFlag('@js-construct', 'declaration');
        emitSet(stmt.name);
      } else {
        emitFlag('@declaration', stmt.name + ' : ' + vt(stmt.name).tsType);
      }
      return;
    }

    case 'Assignment': {
      const target = stmt.target;
      const op = stmt.op;
      // Identifier target
      if (target.type === 'Identifier') {
        const lhsT = vt(target.name).tsType;
        if (op === '=') {
          const rhsT = emitExpr(stmt.value);
          coerce(rhsT, lhsT);
          emitFlag('@assignment', target.name);
          emitSet(target.name);
        } else {
          // compound: a OP= expr → a = a OP expr
          if (lhsT === 'str' && op === '+=') {
            // String concat compound
            emitGet(target.name);
            const rt = emitExpr(stmt.value);
            if (rt !== 'str') throw new Error('pars2nb: += on string requires string RHS');
            emitFlag('@compound', target.name + ' +=');
            emitLn('set _s_ab');
            emitLn('set _s_lb');
            emitLn('set _s_aa');
            emitLn('set _s_la');
            emitLn('get _s_la'); emitLn('get _s_aa');
            emitLn('get _s_lb'); emitLn('get _s_ab');
            emitLn('call host_js_str_concat_len');
            emitLn('get _s_la'); emitLn('get _s_aa');
            emitLn('get _s_lb'); emitLn('get _s_ab');
            emitLn('call host_js_str_concat_addr');
            emitSet(target.name);
            return;
          }
          if (lhsT === 'str' || lhsT === 'obj' || lhsT === 'arr') {
            throw new Error(`pars2nb: compound op ${op} not supported on ${lhsT}`);
          }
          emitFlag('@compound', target.name + ' ' + op);
          emitLn('get ' + target.name);
          const rhsT = emitExpr(stmt.value);
          coerce(rhsT, lhsT);
          const baseOp = op.slice(0, op.length - 1);
          switch (baseOp) {
            case '+': emitLn(fop('add', lhsT)); break;
            case '-': emitLn(fop('sub', lhsT)); break;
            case '*': emitLn(fop('mul', lhsT)); break;
            case '/': emitLn(fop('div', lhsT)); break;
            case '%': emitLn('mod'); break;
            case '&': emitLn('and'); break;
            case '|': emitLn('or'); break;
            case '^': emitLn('xor'); break;
            case '<<': emitLn('shl'); break;
            case '>>': case '>>>': emitLn('shr'); break;
            default: throw new Error('pars2nb: unhandled compound op ' + op);
          }
          emitLn('set ' + target.name);
        }
        return;
      }
      // MemberAccess target: obj.field = expr
      if (target.type === 'MemberAccess') {
        const objT = target.object.tsType;
        if (objT !== 'obj') throw new Error('pars2nb: field write on non-object');
        const sh = target.object.shape;
        const shape = program.shapes.find(s => s.id === sh);
        const f = shape.fields.find(f => f.name === target.property);
        if (op === '=') {
          emitExpr(target.object);              // [addr]
          if (f.offset !== 0) { emitLn('push ' + f.offset); emitLn('add'); }
          const vt2 = emitExpr(stmt.value);
          coerce(vt2, f.type);
          emitLn(f.type === 'f32' ? 'fstore' : 'store');
          emitFlag('@js-construct', 'field-write');
          emitFlag('@assignment', '<obj>.' + target.property);
        } else {
          // compound on field
          emitExpr(target.object);
          if (f.offset !== 0) { emitLn('push ' + f.offset); emitLn('add'); }
          emitLn('tee _t');
          emitLn(f.type === 'f32' ? 'fload' : 'load');
          const rhsT = emitExpr(stmt.value);
          coerce(rhsT, f.type);
          const baseOp = op.slice(0, op.length - 1);
          switch (baseOp) {
            case '+': emitLn(fop('add', f.type)); break;
            case '-': emitLn(fop('sub', f.type)); break;
            case '*': emitLn(fop('mul', f.type)); break;
            case '/': emitLn(fop('div', f.type)); break;
            case '%': emitLn('mod'); break;
            case '&': emitLn('and'); break;
            case '|': emitLn('or'); break;
            case '^': emitLn('xor'); break;
            case '<<': emitLn('shl'); break;
            case '>>': case '>>>': emitLn('shr'); break;
            default: throw new Error('pars2nb: unhandled compound op ' + op);
          }
          // Stack: [new_val]. Need [addr, new_val]. Swap via scratch.
          emitLn('get _t');
          emitLn('set _s_la');
          emitLn('set _s_aa');
          emitLn('get _s_la');
          emitLn('get _s_aa');
          emitLn(f.type === 'f32' ? 'fstore' : 'store');
          emitFlag('@js-construct', 'field-write-compound');
          emitFlag('@compound', '<obj>.' + target.property + ' ' + op);
        }
        return;
      }
      // IndexAccess target: arr[i] = expr  or  d[k] = expr
      if (target.type === 'IndexAccess') {
        const objT = target.object.tsType;
        if (objT === 'arr') {
          if (op !== '=') throw new Error('pars2nb: compound index assignment not in v0.4');
          emitExpr(target.object);                // [id]
          const it = emitExpr(target.index);      // [id, idx]
          coerce(it, 'i32');
          const vt2 = emitExpr(stmt.value);       // [id, idx, val]
          coerce(vt2, 'i32');
          emitLn('call arr_set');
          program.usesArray = true;
          emitFlag('@js-construct', 'array-set');
          emitFlag('@assignment', '<arr>[…]');
          return;
        }
        if (objT === 'dict') {
          if (op !== '=') throw new Error('pars2nb: compound dict assignment not yet supported');
          emitExpr(target.object);                // [map_id]
          const it = emitExpr(target.index);      // [map_id, key]
          if (it === 'str') {
            emitLn('call host_js_str_hash');
            program.usesJsStrings = true;
          } else {
            coerce(it, 'i32');
          }
          const vt2 = emitExpr(stmt.value);       // [map_id, key_hashed, val]
          coerce(vt2, 'i32');
          emitLn('call map_set');
          program.usesDict = true;
          emitFlag('@js-construct', 'dict-set');
          emitFlag('@assignment', '<dict>[…]');
          return;
        }
        throw new Error('pars2nb: index write on non-array/dict');
      }
      throw new Error('pars2nb: assignment target ' + target.type);
    }

    case 'If': {
      emitExpr(stmt.test);
      coerce(stmt.test.tsType || 'i32', 'i32');
      emitFlag('@branch', 'if');
      emitFlag('@js-construct', 'if');
      if (stmt.loc) emitFlag('@source-line', String(stmt.loc.line));
      emitLn('if');
      // While emitting the if body, we are one extra ctrl-stack level
      // deeper. Bump every active loop's ifDepth so any break/continue
      // emitted inside knows to skip past this if.
      for (const ls of loopStack) ls.ifDepth = (ls.ifDepth || 0) + 1;
      emitStmt(stmt.then);
      if (stmt.else) {
        emitLn('else');
        emitFlag('@branch', 'else');
        emitStmt(stmt.else);
      }
      emitLn('end');
      for (const ls of loopStack) ls.ifDepth = (ls.ifDepth || 0) - 1;
      return;
    }

    case 'While': {
      emitFlag('@loop', 'while');
      emitFlag('@js-construct', 'while');
      if (stmt.loc) emitFlag('@source-line', String(stmt.loc.line));
      emitLn('block');
      emitLn('loop');
      loopStack.push({ kind: 'while', ifDepth: 0 });
      emitExpr(stmt.test);
      coerce(stmt.test.tsType || 'i32', 'i32');
      emitLn('eqz');
      emitLn('branch 1');
      emitStmt(stmt.body);
      emitLn('jump 0');
      emitLn('end');
      emitLn('end');
      loopStack.pop();
      return;
    }

    case 'For': {
      emitFlag('@loop', 'for');
      emitFlag('@js-construct', 'for');
      if (stmt.loc) emitFlag('@source-line', String(stmt.loc.line));
      if (stmt.init) emitStmt(stmt.init);
      emitLn('block');
      emitLn('loop');
      loopStack.push({ kind: 'for', ifDepth: 0, hasContinueBlock: true });
      if (stmt.test) {
        emitExpr(stmt.test);
        coerce(stmt.test.tsType || 'i32', 'i32');
        emitLn('eqz');
        emitLn('branch 1');
      }
      // Wrap body in a block so `continue` (jump to its end) runs the
      // update step, not the loop top (which would skip the update).
      emitLn('block');
      emitStmt(stmt.body);
      emitLn('end');
      if (stmt.update) {
        const t = emitExpr(stmt.update);
        emitDrop(t);
      }
      emitLn('jump 0');
      emitLn('end');
      emitLn('end');
      loopStack.pop();
      return;
    }

    case 'Return': {
      if (stmt.argument) {
        const t = emitExpr(stmt.argument);
        coerce(t, curFn.returns);
        emitFlag('@return');
        if (stmt.loc) emitFlag('@source-line', String(stmt.loc.line));
        emitLn('return');
      } else {
        emitFlag('@return');
        emitLn('return');
      }
      return;
    }

    case 'Break': {
      const ls = loopStack[loopStack.length - 1];
      const hasContBlock = ls && ls.hasContinueBlock;
      // From the body level: break-target is outer block. Levels above
      // body: [inner-block?, loop, outer-block]. Then ifDepth more.
      const blockOffset = hasContBlock ? 2 : 1;
      const ifDepth = ls ? (ls.ifDepth || 0) : 0;
      const depth = ifDepth + blockOffset;
      emitFlag('@break', String(depth));
      emitLn('jump ' + depth);
      return;
    }

    case 'Continue': {
      const ls = loopStack[loopStack.length - 1];
      const hasContBlock = ls && ls.hasContinueBlock;
      // Continue: for-loop with inner block → jump to inner-block end.
      // While-loop without inner block → jump to loop top.
      const blockOffset = hasContBlock ? 0 : 0;  // both end up as 0 from body level
      // For with inner block: from body, depth 0 = inner block end (right place).
      // While: from body, depth 0 = loop = top (re-runs test, right place).
      const ifDepth = ls ? (ls.ifDepth || 0) : 0;
      const depth = ifDepth + blockOffset;
      emitFlag('@continue', String(depth));
      emitLn('jump ' + depth);
      return;
    }
  }
  throw new Error('pars2nb: unhandled statement type ' + stmt.type);
}

// ─── Higher-order array methods (.map / .filter / .forEach / .reduce) ─────
// Inline-emit a loop over the array, with the arrow's body inserted as
// the loop body. Captures from the enclosing function are read via
// regular `get NAME` since they're locals/params there.
//
// At entry: array id is on stack.
// At exit (map/filter): result array id on stack.
//   forEach: empty (returns 0 placeholder).
//   reduce: accumulator on stack.

function emitArrayHOF(method, arrow, callNode) {
  emitFlag('@js-construct', 'array-' + method);
  if (callNode.loc) emitFlag('@source-line', String(callNode.loc.line));
  // Stack: [src_arr_id]
  emitLn('set _hof_src');                 // _hof_src = src
  emitLn('get _hof_src');
  emitLn('call arr_len');
  program.usesArray = true;
  emitLn('set _hof_n');
  emitLn('push 0');
  emitLn('set _hof_i');

  const elemParam = arrow.params[0]?.name || '_x';
  const accParam  = arrow.params[1]?.name;     // reduce: acc is param 0, elem is param 1

  if (method === 'map') {
    // Pre-allocate result array.
    emitLn('get _hof_n');
    emitLn('call arr_new');
    emitLn('set _hof_dst');
  } else if (method === 'filter') {
    // Cap = src len; might shrink.
    emitLn('get _hof_n');
    emitLn('call arr_new');
    emitLn('set _hof_dst');
  } else if (method === 'reduce') {
    // Init the accumulator from arguments[1] (or 0 if missing).
    if (callNode.arguments[1]) {
      const t = emitExpr(callNode.arguments[1]);
      coerce(t, 'i32');
    } else {
      emitLn('push 0');
    }
    emitLn('set _hof_dst');
  }

  // Loop  while (i < n) { ... ; i++ }
  emitLn('block');
  emitLn('loop');
  emitLn('get _hof_i');
  emitLn('get _hof_n');
  emitLn('lt');
  emitLn('eqz');
  emitLn('branch 1');

  // Bind the element to the arrow's param name. For reduce, also bind acc.
  if (method === 'reduce') {
    // arrow.params: [acc, elem]
    const accName = arrow.params[0]?.name || '_acc';
    const elemName = arrow.params[1]?.name || '_x';
    emitLn('get _hof_dst');
    emitLn('set ' + accName);
    emitLn('get _hof_src');
    emitLn('get _hof_i');
    emitLn('call arr_get');
    emitLn('set ' + elemName);
  } else {
    // map/filter/forEach: arrow.params: [elem]
    const elemName = arrow.params[0]?.name || '_x';
    emitLn('get _hof_src');
    emitLn('get _hof_i');
    emitLn('call arr_get');
    emitLn('set ' + elemName);
  }

  // Emit the arrow body. The body is a list of statements (parser
  // wrapped single-expr bodies in [Return ...]).
  // We want the LAST emitted Return value to leave on the stack so
  // we can use it (for map/filter/reduce). For forEach we just drop.
  //
  // Cheapest: walk the arrow body emitting statements, but treat
  // top-level Return specially: emit the arg, leave on stack, don't
  // emit the `return` op (we're not returning from the enclosing fn).
  for (const stmt of arrow.body) {
    if (stmt.type === 'Return' && stmt.argument) {
      emitExpr(stmt.argument);
      // The result is on the stack as i32 (v0.6 element type).
    } else {
      emitStmt(stmt);
    }
  }

  // Now stack has the arrow's return value (i32) on top.
  if (method === 'map') {
    // arr_set(_hof_dst, _hof_i, value)? No — substrate's arr_set requires
    // the index to be in bounds (idx < len). Since _hof_dst starts empty,
    // we use arr_push instead, building up.
    emitLn('set _t');                     // val
    emitLn('get _hof_dst');
    emitLn('get _t');
    emitLn('call arr_push');
  } else if (method === 'filter') {
    // If predicate true, push the original element; if false, skip.
    emitLn('if');
    emitLn('get _hof_dst');
    emitLn('get _hof_src');
    emitLn('get _hof_i');
    emitLn('call arr_get');
    emitLn('call arr_push');
    emitLn('end');
  } else if (method === 'forEach') {
    // Drop the return value (forEach is void).
    emitLn('drop');
  } else if (method === 'reduce') {
    // The arrow body's value becomes the new accumulator.
    emitLn('set _hof_dst');
  }

  // i++
  emitLn('get _hof_i');
  emitLn('push 1');
  emitLn('add');
  emitLn('set _hof_i');
  emitLn('jump 0');
  emitLn('end');
  emitLn('end');

  // Return the right thing on the stack.
  if (method === 'map' || method === 'filter') {
    emitLn('get _hof_dst');
    return 'arr';
  }
  if (method === 'reduce') {
    emitLn('get _hof_dst');
    return 'i32';
  }
  // forEach: no value, but expression context wants something.
  emitLn('push 0');
  return 'i32';
}



function emitFunction(fn) {
  curFn = fn;
  curHasCalls = false;
  loopStack.length = 0;

  // Build the var table from params + locals.
  varTable = {};
  for (const p of fn.params) {
    varTable[p.name] = { tsType: p.tsType, shape: p.shape != null ? p.shape : -1 };
  }
  for (const l of fn.locals) {
    varTable[l.name] = { tsType: l.tsType, shape: l.shape != null ? l.shape : -1 };
  }

  emit('\n');
  emit(`// @js-func ${fn.name} exported\n`);
  if (fn.returns === 'void') {
    emit(`export func ${fn.name}\n`);
  } else if (fn.returns === 'str') {
    throw new Error(`pars2nb: string return values not supported (${fn.name})`);
  } else if (fn.returns === 'obj') {
    emit(`export func ${fn.name} -> i32\n`);
    if (fn.returnShape != null && fn.returnShape >= 0) {
      emitFlag('@js-return-shape', String(fn.returnShape));
    }
  } else if (fn.returns === 'arr') {
    emit(`export func ${fn.name} -> i32\n`);
    emitFlag('@js-return-type', 'arr');
  } else {
    emit(`export func ${fn.name} -> ${fn.returns}\n`);
  }

  for (const p of fn.params) {
    if (p.tsType === 'str') {
      emit(`  param ${p.name}_len\n`);
      emit(`  param ${p.name}_addr\n`);
    } else if (p.tsType === 'obj') {
      emit(`  param ${p.name}\n`);
      if (p.shape != null && p.shape >= 0) {
        emit(`  // @js-param-shape ${p.name} = ${p.shape}\n`);
      }
    } else if (p.tsType === 'arr') {
      emit(`  param ${p.name}\n`);
      emit(`  // @js-param-type ${p.name} = arr\n`);
    } else if (p.tsType === 'i32') {
      emit(`  param ${p.name}\n`);
    } else {
      emit(`  param ${p.name} ${p.tsType}\n`);
    }
  }

  // Locals
  for (const l of fn.locals) {
    if (l.tsType === 'str') {
      emit(`  local ${l.name}_len\n`);
      emit(`  local ${l.name}_addr\n`);
    } else if (l.tsType === 'i32' || l.tsType === 'obj' || l.tsType === 'arr') {
      emit(`  local ${l.name}\n`);
    } else {
      emit(`  local ${l.name} ${l.tsType}\n`);
    }
  }
  // Extra locals introduced by HOFs (arrow params, accumulators).
  // Walk the function body collecting unique names so we emit one
  // `local NAME` per. These are unique per-function because parstype
  // already gave each scope its own names.
  const hofNames = new Set();
  let hasHOF = false;
  function collectHOFLocals(n) {
    if (!n || typeof n !== 'object') return;
    if (Array.isArray(n)) { for (const c of n) collectHOFLocals(c); return; }
    if (n.type === 'MethodCall' &&
        ['map','filter','forEach','reduce'].includes(n.method)) {
      hasHOF = true;
    }
    if (n.type === 'ArrowFunction') {
      for (const p of n.params) {
        const known = fn.params.find(fp => fp.name === p.name) ||
                      fn.locals.find(l => l.name === p.name);
        if (!known) hofNames.add(p.name);
      }
    }
    for (const k in n) {
      if (k === 'type' || k === 'loc' || k === 'tsType' || k === 'shape' ||
          k === '_captures' || k === '_captureList') continue;
      collectHOFLocals(n[k]);
    }
  }
  for (const s of fn.body) collectHOFLocals(s);
  // HOF scratch: only when the function actually contains HOF calls.
  if (hasHOF) {
    hofNames.add('_hof_i');
    hofNames.add('_hof_n');
    hofNames.add('_hof_src');     // source array id
    hofNames.add('_hof_dst');     // result array (map/filter) OR accumulator (reduce)
  }
  for (const n of hofNames) {
    emit(`  local ${n}\n`);
    if (!varTable[n]) varTable[n] = { tsType: 'i32', shape: -1 };
  }

  // Decide which scratches to emit by scanning the body. We always need
  // _t, _s_la, _s_aa (used by field-write-compound, index access, etc.).
  // _s_lb, _s_ab are needed only for 4-arg string ops (concat, eq, slice,
  // and new methods like startsWith/endsWith/includes/indexOf/repeat/case/trim).
  // _str_i / _str_n are needed for methods that contain inline loops over
  // string bytes (includes, indexOf, repeat, case, trim).
  let needs4ArgStrScratch = false;
  let needsStrIter = false;
  const STR_4ARG_METHODS = new Set([
    'slice', 'startsWith', 'endsWith', 'includes', 'indexOf',
    'repeat', 'toUpperCase', 'toLowerCase', 'trim',
    // arr methods that also need 4-arg scratches (_s_la, _s_aa, _s_lb)
    'concat', 'reverse', 'sort',
    // regex methods on either side need 4 scratches
    'test', 'exec', 'match', 'search',
  ]);
  const STR_ITER_METHODS = new Set([
    'includes', 'indexOf', 'repeat', 'toUpperCase', 'toLowerCase', 'trim',
    // arr methods that loop with _str_i, _str_n
    'slice', 'concat', 'reverse', 'sort',
  ]);
  function scanFor4Arg(n) {
    if (!n || typeof n !== 'object') return;
    if (Array.isArray(n)) { for (const c of n) scanFor4Arg(c); return; }
    if (n.type === 'BinaryOp' && (n.op === '+' || n.op === '===' || n.op === '!==' || n.op === '==' || n.op === '!=')) {
      if ((n.left && n.left.tsType === 'str') || (n.right && n.right.tsType === 'str')) {
        needs4ArgStrScratch = true;
      }
    }
    if (n.type === 'MethodCall' && STR_4ARG_METHODS.has(n.method)) {
      needs4ArgStrScratch = true;
    }
    if (n.type === 'MethodCall' && STR_ITER_METHODS.has(n.method)) {
      needsStrIter = true;
    }
    if (n.type === 'Assignment' && n.op === '+=' && n.value && n.value.tsType === 'str') {
      needs4ArgStrScratch = true;
    }
    for (const k in n) {
      if (k === 'type' || k === 'loc' || k === 'tsType' || k === 'shape' ||
          k === '_captures' || k === '_captureList') continue;
      scanFor4Arg(n[k]);
    }
  }
  for (const s of fn.body) scanFor4Arg(s);

  // Pre-scan max ObjectLiteral nesting depth in this function. We need
  // one _objbaseN local per level so nested literals don't collide.
  let maxObjDepth = 0;
  function scanObjDepth(n, depth) {
    if (!n || typeof n !== 'object') return;
    if (Array.isArray(n)) { for (const c of n) scanObjDepth(c, depth); return; }
    let d = depth;
    if (n.type === 'ObjectLiteral') {
      d = depth + 1;
      if (d > maxObjDepth) maxObjDepth = d;
    }
    for (const k in n) {
      if (k === 'type' || k === 'loc' || k === 'tsType' || k === 'shape' ||
          k === '_captures' || k === '_captureList') continue;
      scanObjDepth(n[k], d);
    }
  }
  for (const s of fn.body) scanObjDepth(s, 0);
  for (let i = 1; i <= maxObjDepth; i++) {
    emit(`  local _objbase${i}\n`);
    if (!varTable['_objbase' + i]) varTable['_objbase' + i] = { tsType: 'i32', shape: -1 };
  }

  emit(`  local _t\n`);
  emit(`  local _s_la\n`);
  emit(`  local _s_aa\n`);
  if (needs4ArgStrScratch) {
    emit(`  local _s_lb\n`);
    emit(`  local _s_ab\n`);
  }
  if (needsStrIter) {
    emit(`  local _str_i\n`);
    emit(`  local _str_n\n`);
    if (!varTable['_str_i']) varTable['_str_i'] = { tsType: 'i32', shape: -1 };
    if (!varTable['_str_n']) varTable['_str_n'] = { tsType: 'i32', shape: -1 };
  }

  // Reset depth counters for this function
  objLitDepth = 0;
  objLitDepthMax = 0;

  emitFlag('@hotpatch', 'start of function body');

  for (const s of fn.body) emitStmt(s);

  // Make sure the function ends with a return.
  if (fn.returns === 'void') {
    emitLn('return');
  } else {
    // If the last emitted op isn't a `return`, add a default.
    if (!/return\n[^]*$/.test(out.slice(-50)) && !out.endsWith('return\n  ')) {
      // Cheap test: did the last non-comment line end in `return`?
      const lines = out.split('\n');
      let lastReal = '';
      for (let i = lines.length - 1; i >= 0; i--) {
        const t = lines[i].trim();
        if (t && !t.startsWith('//')) { lastReal = t; break; }
      }
      if (lastReal !== 'return') {
        emitLn(fn.returns === 'f32' ? 'pushf 0' : 'push 0');
        emitLn('return');
      }
    }
  }

  if (!curHasCalls) emitFlag('@leaf', 'no calls, safe to inline');
  emitFlag('@hotpatch', 'end of function body');
  emit('end\n');
}

// Emit an escaping arrow function as a top-level `__closure_N` function.
// Convention:
//   func __closure_N -> <returns>
//     param arg0 i32
//     param arg1 i32         (if 2 user params)
//     param _env_addr i32    (always; 0 if no captures)
//     <load captures from env at entry>
//     <body>
function emitClosureFunction(arrow) {
  const name = arrow._hoistName;
  const userParams = arrow.params || [];
  const captureList = arrow._captureList || [];

  // Convention (v1.6): closures always have 3 i32 params: (arg0, arg1, _env_addr).
  // host_call_by_name(hash, a0, a1, env) dispatches to fn(a0, a1, env).
  // If the source arrow had fewer user params, the unused slots are still
  // declared so the calling convention is fixed.
  const params = [];
  // arg0: first user param (or synthetic if none)
  if (userParams[0]) {
    params.push({ name: userParams[0].name, tsType: userParams[0].tsType || 'i32', shape: -1 });
  } else {
    params.push({ name: '_arg0_unused', tsType: 'i32', shape: -1 });
  }
  // arg1: second user param (or synthetic)
  if (userParams[1]) {
    params.push({ name: userParams[1].name, tsType: userParams[1].tsType || 'i32', shape: -1 });
  } else {
    params.push({ name: '_arg1_unused', tsType: 'i32', shape: -1 });
  }
  // _env_addr always last
  params.push({ name: '_env_addr', tsType: 'i32', shape: -1 });

  // Capture-loading prologue
  const prologue = [];
  for (let i = 0; i < captureList.length; i++) {
    const capName = captureList[i];
    prologue.push({
      type: 'VarDeclaration',
      kind: 'let',
      name: capName,
      init: { type: '_EnvLoad', offset: i * 4 },
      loc: arrow.loc,
    });
  }
  const body = [...prologue, ...arrow.body];

  const locals = [];
  for (const cap of captureList) {
    locals.push({ name: cap, tsType: 'i32', shape: -1 });
  }

  const fn = {
    type: 'FunctionDeclaration',
    name,
    params,
    body,
    locals,
    returns: arrow.returns || 'i32',
    _isClosure: true,
  };

  emitFunction(fn);
}

// ─── Main: header + per-function emit ──────────────────────────────────────

// Derive module name from --module=foo CLI flag or from source path basename.
// NEos's nb_parse reads `// name:` to identify the module; if absent it falls
// back to "anon" which can't be loaded sensibly. Always emit a real name.
function deriveModuleName(srcPath) {
  const cliMod = process.argv.find(a => a.startsWith('--module='));
  if (cliMod) return cliMod.slice('--module='.length);
  if (!srcPath || srcPath === '<stdin>') return 'anon';
  let base = String(srcPath).replace(/.*[\/\\]/, '');           // basename
  base = base.replace(/\.(js|py|pars\.json|json)$/i, '');        // strip ext
  return base || 'anon';
}
function deriveCategory() {
  const cliCat = process.argv.find(a => a.startsWith('--category='));
  if (cliCat) return cliCat.slice('--category='.length);
  return 'app';
}
function deriveVersion() {
  const cliVer = process.argv.find(a => a.startsWith('--version='));
  if (cliVer) return cliVer.slice('--version='.length);
  return '1';
}
function deriveDescription() {
  const cliDesc = process.argv.find(a => a.startsWith('--description='));
  if (cliDesc) return cliDesc.slice('--description='.length);
  return '';
}
function deriveEntry() {
  const cliEntry = process.argv.find(a => a.startsWith('--entry='));
  if (cliEntry) return cliEntry.slice('--entry='.length);
  return null;
}

const moduleName = deriveModuleName(program.source);
const moduleVersion = deriveVersion();
const moduleCategory = deriveCategory();
const moduleDescription = deriveDescription();
const moduleEntry = deriveEntry();

// Extern signatures table — must be defined BEFORE the emit loop so that
// emitExpr can consult it when typing void/i32 returns from extern calls.
// pars2nb's ExpressionStatement uses this via the return-type check; the
// header-building code later iterates over collected names to emit
// `// extern <ret> name(<types>)` lines.
const EXTERN_SIGS = {
  // alloc.nb
  mem_alloc:               { ret: 'i32',  params: ['i32'] },
  // array.nb
  arr_new:                 { ret: 'i32',  params: ['i32'] },
  arr_set:                 { ret: 'void', params: ['i32','i32','i32'] },
  arr_get:                 { ret: 'i32',  params: ['i32','i32'] },
  arr_len:                 { ret: 'i32',  params: ['i32'] },
  arr_push:                { ret: 'void', params: ['i32','i32'] },
  arr_pop:                 { ret: 'i32',  params: ['i32'] },
  arr_fill:                { ret: 'void', params: ['i32','i32','i32'] },
  // memcpy.nb
  mcpy:                    { ret: 'void', params: ['i32','i32','i32'] },
  mcmp:                    { ret: 'i32',  params: ['i32','i32','i32'] },
  // string.nb
  mset:                    { ret: 'void', params: ['i32','i32','i32'] },
  str_len:                 { ret: 'i32',  params: ['i32'] },
  atoi:                    { ret: 'i32',  params: ['i32'] },
  // fmt.nb
  fmt_int:                 { ret: 'void', params: ['i32','i32'] },
  fmt_hex:                 { ret: 'void', params: ['i32','i32'] },
  fmt_float:               { ret: 'void', params: ['f32','i32','i32'] },
  fmt_len:                 { ret: 'i32',  params: [] },
  // hash.nb
  hash_str:                { ret: 'i32',  params: ['i32'] },
  hash_i32:                { ret: 'i32',  params: ['i32'] },
  map_new:                 { ret: 'i32',  params: ['i32'] },
  map_set:                 { ret: 'void', params: ['i32','i32','i32'] },
  map_get:                 { ret: 'i32',  params: ['i32','i32'] },
  map_has:                 { ret: 'i32',  params: ['i32','i32'] },
  map_del:                 { ret: 'void', params: ['i32','i32'] },
  map_count:               { ret: 'i32',  params: ['i32'] },
  map_clear:               { ret: 'void', params: ['i32'] },
  // json.nb
  json_parse:              { ret: 'void', params: ['i32','i32'] },
  json_type:               { ret: 'i32',  params: ['i32'] },
  json_int:                { ret: 'i32',  params: ['i32'] },
  json_count:              { ret: 'i32',  params: [] },
  json_key:                { ret: 'i32',  params: ['i32'] },
  json_val:                { ret: 'i32',  params: ['i32'] },
  json_reset:              { ret: 'void', params: [] },
  // regex.nb
  rx_match:                { ret: 'i32',  params: ['i32','i32','i32','i32'] },
  rx_find:                 { ret: 'i32',  params: ['i32','i32','i32','i32'] },
  rx_count:                { ret: 'i32',  params: ['i32','i32','i32','i32'] },
  rx_len:                  { ret: 'i32',  params: [] },
  // host calls
  host_js_str_intern:      { ret: 'i32',  params: ['i32','i32'] },
  host_js_str_concat_len:  { ret: 'i32',  params: ['i32','i32','i32','i32'] },
  host_js_str_concat_addr: { ret: 'i32',  params: ['i32','i32','i32','i32'] },
  host_js_str_eq:          { ret: 'i32',  params: ['i32','i32','i32','i32'] },
  host_js_str_hash:        { ret: 'i32',  params: ['i32','i32'] },
  host_call_by_name:       { ret: 'i32',  params: ['i32','i32','i32','i32'] },
  // host_draw — for UI modules from css2pars and friends
  host_draw_fill:          { ret: 'void', params: ['i32','i32','i32'] },
  host_draw_stroke_color:  { ret: 'void', params: ['i32','i32','i32'] },
  host_draw_stroke:        { ret: 'void', params: ['i32'] },
  host_draw_rect:          { ret: 'void', params: ['i32','i32','i32','i32'] },
  host_draw_rect_stroke:   { ret: 'void', params: ['i32','i32','i32','i32'] },
  host_draw_str:           { ret: 'void', params: ['i32','i32','i32'] },
  host_draw_clear:         { ret: 'void', params: ['i32','i32','i32'] },
  host_draw_line:          { ret: 'void', params: ['i32','i32','i32','i32'] },
  host_draw_circle:        { ret: 'void', params: ['i32','i32','i32'] },
  host_print_str:          { ret: 'void', params: ['i32'] },
  host_print:              { ret: 'void', params: ['i32'] },
  host_printnum:           { ret: 'void', params: ['i32'] },
  host_time_ms:            { ret: 'i32',  params: [] },
};

// usesAlloc / usesArray are set during emit; we have to emit functions
// first to populate them, then prepend the header.
for (const decl of program.body) {
  if (decl.type === 'FunctionDeclaration') emitFunction(decl);
}

// Emit each escaping closure as a top-level function.
if (program.closures && program.closures.length > 0) {
  for (const arrow of program.closures) {
    emitClosureFunction(arrow);
  }
  program.usesClosures = true;
  program.usesAlloc = true;        // for env structs
}

// Collect exported function names from the emit output. Every `export func X`
// becomes a public symbol.
const publicNames = [];
const exportRe = /^export func ([A-Za-z_][A-Za-z0-9_]*)/gm;
let exportMatch;
while ((exportMatch = exportRe.exec(out)) !== null) {
  publicNames.push(exportMatch[1]);
}

// Collect cross-module/host calls from the emit output. Any `call X` where
// X isn't an export of this module needs a `// extern <ret> X(<types>)` line
// so NEos's nb_parse picks it up and the runtime can wire it. The substrate's
// public modules document their signatures; we use a static table here.
// (EXTERN_SIGS moved above the emit loop so it's available during emit)
const externNames = new Set();
const callRe = /^\s*call ([A-Za-z_][A-Za-z0-9_]*)/gm;
let callMatch;
const publicSet = new Set(publicNames);
while ((callMatch = callRe.exec(out)) !== null) {
  const name = callMatch[1];
  if (publicSet.has(name)) continue;       // own function
  externNames.add(name);
}

const requires = [];
if (program.usesAlloc) requires.push('alloc');
if (program.usesArray) requires.push('array');
if (program.usesMcpy)  requires.push('memcpy');
if (program.usesString) requires.push('string');
if (program.usesFmt)   requires.push('fmt');
if (program.usesDict)  requires.push('hash');
if (program.usesJson)  requires.push('json');
if (program.usesRegex) requires.push('regex');

// ─── C-string pool finalization ────────────────────────────────────────
//
// Any console.log("literal") emits `push __cstr_<id>__; call host_print_str`.
// Now we assign each cstring a memory offset inside the module's memory
// window, append an init function that store8's the bytes (with a trailing
// NUL), and rewrite the placeholders in `out` to the real offsets.
//
// Layout: cstrings start at byte offset 256 of the module's memory page
// (reserving 0..255 for any other module data). Each cstring stored as
// raw bytes followed by NUL, in pool-id order.
let cstrInitFnName = null;
const hasCstrings = program._cstringPool && Object.keys(program._cstringPool).length > 0;
if (hasCstrings || moduleEntry) {
  cstrInitFnName = `${moduleName}_init`;
  let initFn = '\n';
  initFn += `// @pipeline-emit pipeline-init\n`;
  initFn += `export func ${cstrInitFnName}\n`;
  if (hasCstrings) {
    const CSTR_BASE = 256;
    let off = CSTR_BASE;
    const offsets = {};
    for (const idStr of Object.keys(program._cstringPool)) {
      const id = parseInt(idStr, 10);
      offsets[id] = off;
      const bytes = Buffer.from(stringPool[id].raw, 'utf8');
      off += bytes.length + 1;   // +1 for NUL
    }
    for (const idStr of Object.keys(program._cstringPool)) {
      const id = parseInt(idStr, 10);
      const bytes = Buffer.from(stringPool[id].raw, 'utf8');
      const base = offsets[id];
      initFn += `  // string ${id}: "${stringPool[id].escaped}" → addr ${base}\n`;
      for (let i = 0; i < bytes.length; i++) {
        initFn += `  push ${base + i}\n`;
        initFn += `  push ${bytes[i]}\n`;
        initFn += `  store8\n`;
      }
      // NUL terminator
      initFn += `  push ${base + bytes.length}\n`;
      initFn += `  push 0\n`;
      initFn += `  store8\n`;
    }
    // Rewrite placeholders in out
    for (const idStr of Object.keys(program._cstringPool)) {
      const id = parseInt(idStr, 10);
      const re = new RegExp(`__cstr_${id}__`, 'g');
      out = out.replace(re, String(offsets[id]));
    }
  }
  // If --entry= was specified, call it from init so the function actually
  // runs at module load time.
  if (moduleEntry) {
    initFn += `  // entry point\n`;
    initFn += `  call ${moduleEntry}\n`;
  }
  initFn += `end\n`;
  out += initFn;
}

// Re-collect public names (the init function we just appended is now exported)
publicNames.length = 0;
{
  const reExp = /^export func ([A-Za-z_][A-Za-z0-9_]*)/gm;
  let m;
  while ((m = reExp.exec(out)) !== null) publicNames.push(m[1]);
}

const hostCalls = [];
if (program.usesJsStrings) {
  hostCalls.push('host_js_str_intern');
  hostCalls.push('host_js_str_concat_len');
  hostCalls.push('host_js_str_concat_addr');
  hostCalls.push('host_js_str_eq');
  if (program.usesDict) hostCalls.push('host_js_str_hash');
}
if (program.usesClosures) {
  hostCalls.push('host_call_by_name');
}

// Build the NEos header. Comes FIRST so nb_parse picks up the metadata.
let header = '';
header += `// name: ${moduleName}\n`;
header += `// version: ${moduleVersion}\n`;
header += `// category: ${moduleCategory}\n`;
if (moduleDescription) {
  header += `// description: ${moduleDescription}\n`;
}
header += `// public: ${publicNames.join(' ')}\n`;
header += `// memory: 1\n`;
header += `// requires:${requires.length ? ' ' + requires.join(' ') : ''}\n`;
header += `// init:${cstrInitFnName ? ' ' + cstrInitFnName : ''}\n`;
header += `// host:${hostCalls.length ? ' ' + hostCalls.join(' ') : ''}\n`;
header += `//\n`;
// Extern declarations: cross-module/host calls. NEos's nb_parse reads
// `// extern <ret> name(<types>)` to know each call's signature.
const externSorted = Array.from(externNames).sort();
for (const ex of externSorted) {
  const sig = EXTERN_SIGS[ex];
  if (sig) {
    header += `// extern ${sig.ret} ${ex}(${sig.params.join(',')})\n`;
  } else {
    // Unknown signature — declare as void (placeholder). Best practice:
    // add it to EXTERN_SIGS so the right types flow through.
    header += `// extern i32 ${ex}()  /* WARNING: unknown signature, treating as i32 () */\n`;
  }
}
if (externSorted.length > 0) {
  header += `//\n`;
}
// Pipeline provenance, kept as Cas9 metadata after the NEos block:
header += `// @source-lang js\n`;
header += `// @source-file ${program.source || ''}\n`;
header += `// translated from JavaScript by pars2nb v0.6 (NEos-compatible)\n`;

if (stringPool.length > 0) {
  header += `// @js-string-pool-size ${stringPool.length}\n`;
  for (let i = 0; i < stringPool.length; i++) {
    header += `// @js-string-literal ${i} "${stringPool[i].escaped}"\n`;
  }
}
if (program.shapes && program.shapes.length > 0) {
  header += `// @js-shape-count ${program.shapes.length}\n`;
  for (const sh of program.shapes) {
    const inner = sh.fields.map(f => `${f.name}:${f.type}@${f.offset}`).join(', ');
    header += `// @js-shape ${sh.id} { ${inner} } size=${sh.totalSize}\n`;
  }
}
header += '\n';

process.stdout.write(header + out);
