#!/usr/bin/env node
/* nbrun.js — interpret NB bytecode from nbasm.js JSON output.
 *
 * Mirrors the kernel's nb_interp.c. Stack-based VM. Cross-module calls
 * via a registry built from all input modules. Host functions are
 * mocked: host_print → stdout, host_draw_* → trace ring, host_time_ms
 * → 0. Module memory is a Buffer of 4 KB.
 *
 * Usage:
 *   node nbrun.js --entry MODULE.FN MOD1.json [MOD2.json ...]
 *
 * Returns exit 0 on clean halt, 1 on trap.
 *
 * Opcode table (mirrors OPCODES.md + nb_interp.c):
 *   1  push        2  pushf      3  get        4  set      5  tee
 *   6  drop        7  dup
 *   10 add  11 sub  12 mul  13 div  14 mod
 *   20 eq   21 ne   22 lt   23 gt   24 le   25 ge   26 eqz
 *   30 and  31 or   32 xor  33 shl  34 shr
 *   40 load 41 store 42 load8 43 store8
 *   50 if   51 else  52 end   53 block 54 loop
 *   55 branch 56 jump 57 call 58 return
 */

const fs = require('fs');
const path = require('path');

/* ─── Opcode argument size ──────────────────────────────────────────── */

function opHasArg(op) {
  // push, pushf, get, set, tee, branch, jump, call
  return op === 1 || op === 2 || op === 3 || op === 4 || op === 5 ||
         op === 55 || op === 56 || op === 57 || op === 60;
}

function instructionSize(op) {
  return opHasArg(op) ? 5 : 1;
}

/* ─── Decode functions from JSON ────────────────────────────────────── */

function loadModule(jsonPath, registry) {
  const data = JSON.parse(fs.readFileSync(jsonPath, 'utf8'));
  // Module name = basename without .json
  const modName = path.basename(jsonPath).replace(/\.json$/, '');
  const meta = data['__module__'] || {};
  // load initialized data segments into memory (written after vm construction below)
  const mod = {
    name: meta.name || modName,
    fileName: modName,
    meta,
    fns: {},
    externs: data['__externs__'] || {},
    memory: Buffer.alloc(288 * 1024 * 1024),
  };
  mod.functable = data['__functable__'] || [];
  if (data['__data__']) {
    for (const seg of data['__data__']) {
      Buffer.from(seg.hex, "hex").copy(mod.memory, seg.addr);
    }
  }
  for (const fnName in data) {
    if (fnName === '__externs__' || fnName === '__module__' || fnName === '__data__' || fnName === '__functable__') continue;
    const fnData = data[fnName];
    const fn = {
      ...fnData,
      module: mod,
      bytecode: Buffer.from(fnData.bytecode, 'hex'),
      // call sites: positions in bytecode where 'call' op has a name string.
      // nbasm emits: [{ byteOffset, targetName }, ...] where byteOffset is
      // the position of the 4-byte arg (so call op is at byteOffset - 1).
      callSiteMap: {},
    };
    for (const cs of (fnData.callSites || [])) {
      fn.callSiteMap[cs.byteOffset - 1] = cs.targetName;
    }
    mod.fns[fnName] = fn;
    registry[fnName] = fn;
  }
  return mod;
}

/* ─── Compute jump table for if/else/end matching ───────────────────── */

function computeJumpTable(bc) {
  const elsePos = new Map();
  const endPos  = new Map();
  const stack = []; // entries: { pc, kind } where kind = 'if'|'block'|'loop'
  let i = 0;
  while (i < bc.length) {
    const op = bc[i];
    if (op === 50) {  // if
      stack.push({ pc: i, kind: 'if' });
    } else if (op === 53) {  // block
      stack.push({ pc: i, kind: 'block' });
    } else if (op === 54) {  // loop
      stack.push({ pc: i, kind: 'loop' });
    } else if (op === 51) {  // else
      if (stack.length === 0) throw new Error(`stray else at ${i}`);
      const top = stack[stack.length - 1];
      if (top.kind !== 'if') throw new Error(`else without if at ${i}`);
      elsePos.set(top.pc, i);
    } else if (op === 52) {  // end
      if (stack.length === 0) {
        // function-level end; ignore
      } else {
        const frame = stack.pop();
        endPos.set(frame.pc, i);
      }
    }
    i += instructionSize(op);
  }
  return { elsePos, endPos };
}

/* ─── Host functions (mocked) ───────────────────────────────────────── */

// Mock array substrate. Each "array" is a JS array stored in this map,
// keyed by handle. arr_new returns a fresh handle.
const ARRAYS = new Map();
let nextArrHandle = 1;

const HOST_SIG = { calloc:{args:2,returns:true},malloc:{args:1,returns:true},free:{args:1,returns:false},memset:{args:3,returns:true},memcpy:{args:3,returns:true},memmove:{args:3,returns:true},strlen:{args:1,returns:true},strcmp:{args:2,returns:true},strncmp:{args:3,returns:true},strcasecmp:{args:2,returns:true},strncasecmp:{args:3,returns:true},strcpy:{args:2,returns:true},strncpy:{args:3,returns:true},strcat:{args:2,returns:true},strchr:{args:2,returns:true},strrchr:{args:2,returns:true},strstr:{args:2,returns:true},strdup:{args:1,returns:true},atoi:{args:1,returns:true},toupper:{args:1,returns:true},tolower:{args:1,returns:true},isspace:{args:1,returns:true},M_StringCopy:{args:3,returns:true},M_StringDuplicate:{args:1,returns:true},M_snprintf:{args:-1,returns:true},M_StringJoin:{args:-1,returns:true},M_FileExists:{args:1,returns:true},M_MakeDirectory:{args:1,returns:false},host_trap:{args:1,returns:false}, host_dumpfb:{args:5,returns:false}, host_write_ppm:{args:5,returns:true}, fopen:{args:2,returns:true}, fread:{args:4,returns:true},
  fseek:{args:3,returns:true}, ftell:{args:1,returns:true}, fclose:{args:1,returns:true},
  remove:{args:1,returns:true}, rename:{args:2,returns:true} };
const __fds = {}; let __nextfd = 3;
function readCStr(mem, addr) { let s=''; while (addr < mem.length && mem[addr] !== 0) s += String.fromCharCode(mem[addr++]); return s; }
const HOST = {

  // ---- libc / m_misc string+mem hosts ----
  calloc: (vm,n,sz)=>{const a=vm.heapAlloc(n*sz);vm.caller_memory.fill(0,a,a+n*sz);return a;},
  malloc: (vm,n)=>vm.heapAlloc(n),
  free: (vm,p)=>null,
  memset: (vm, dst, val, n) => { vm.caller_memory.fill(val & 255, dst, dst + n); return dst; },
  memcpy: (vm, dst, src, n) => { vm.caller_memory.copyWithin(dst, src, src + n); return dst; },
  memmove: (vm, dst, src, n) => { vm.caller_memory.copyWithin(dst, src, src + n); return dst; },
  strlen: (vm, p) => { let n=0; const m=vm.caller_memory; while(m[p+n]!==0)n++; return n; },
  strcmp: (vm, a, b) => { const m=vm.caller_memory; let i=0; while(m[a+i]&&m[a+i]===m[b+i])i++; return (m[a+i]||0)-(m[b+i]||0); },
  strncmp:(vm,a,b,n)=>{const m=vm.caller_memory;for(let i=0;i<n;i++){const d=(m[a+i]||0)-(m[b+i]||0);if(d||!m[a+i])return d;}return 0;},
  strcasecmp:(vm,a,b)=>{const m=vm.caller_memory;let i=0;const lc=x=>x>=65&&x<=90?x+32:x;while(m[a+i]&&lc(m[a+i])===lc(m[b+i]))i++;return lc(m[a+i]||0)-lc(m[b+i]||0);},
  strncasecmp:(vm,a,b,n)=>{const m=vm.caller_memory;const lc=x=>x>=65&&x<=90?x+32:x;for(let i=0;i<n;i++){const d=lc(m[a+i]||0)-lc(m[b+i]||0);if(d||!m[a+i])return d;}return 0;},
  strcpy: (vm, d, s) => { const m=vm.caller_memory; let i=0; while(m[s+i]){m[d+i]=m[s+i];i++;} m[d+i]=0; return d; },
  strncpy:(vm,d,s,n)=>{const m=vm.caller_memory;let i=0;for(;i<n&&m[s+i];i++)m[d+i]=m[s+i];for(;i<n;i++)m[d+i]=0;return d;},
  strcat: (vm, d, s) => { const m=vm.caller_memory; let e=d; while(m[e])e++; let i=0; while(m[s+i]){m[e+i]=m[s+i];i++;} m[e+i]=0; return d; },
  strchr: (vm, p, c) => { const m=vm.caller_memory; while(m[p]){ if(m[p]===c) return p; p++; } return c===0?p:0; },
  strrchr:(vm,p,c)=>{const m=vm.caller_memory;let last=0;while(m[p]){if(m[p]===c)last=p;p++;}return c===0?p:last;},
  strstr: (vm, h, n) => { const m=vm.caller_memory; const rd=q=>{let s='';while(m[q])s+=String.fromCharCode(m[q++]);return s;}; const H=rd(h),N=rd(n); const k=H.indexOf(N); return k<0?0:h+k; },
  strdup: (vm, p) => { const m=vm.caller_memory; let n=0; while(m[p+n])n++; const a=vm.heapAlloc(n+1); m.copy(m,a,p,p+n+1); return a; },
  atoi:   (vm, p) => { const m=vm.caller_memory; let s=''; while(m[p]&&m[p]!==0)s+=String.fromCharCode(m[p++]); return parseInt(s)|0||0; },
  toupper:(vm,c)=> (c>=97&&c<=122)?c-32:c,
  tolower:(vm,c)=> (c>=65&&c<=90)?c+32:c,
  isspace:(vm,c)=> (c===32||c===9||c===10||c===13||c===11||c===12)?1:0,
  // m_misc helpers
  M_StringCopy: (vm,d,s,n)=>{const m=vm.caller_memory;let i=0;for(;i<n-1&&m[s+i];i++)m[d+i]=m[s+i];if(n>0)m[d+i]=0;return m[s+i]===0?1:0;},
  M_StringDuplicate: (vm,p)=>HOST.strdup(vm,p),
  M_snprintf: (vm, buf, len, fmtAddr, ...rest) => {
    const m = vm.caller_memory;
    const rd = q => { let s=''; while(m[q])s+=String.fromCharCode(m[q++]); return s; };
    const fmt = rd(fmtAddr);
    let ai = 0, out = '';
    for (let i=0;i<fmt.length;i++){
      if(fmt[i]==='%'){
        let spec='%'; i++;
        while(i<fmt.length && '-+ 0123456789.*lh'.includes(fmt[i])){spec+=fmt[i];i++;}
        const c=fmt[i]; spec+=c;
        const a = rest[ai++];
        if(c==='d'||c==='i')out+=String(a|0);
        else if(c==='u')out+=String(a>>>0);
        else if(c==='x')out+=(a>>>0).toString(16);
        else if(c==='X')out+=(a>>>0).toString(16).toUpperCase();
        else if(c==='c')out+=String.fromCharCode(a&255);
        else if(c==='s')out+=rd(a);
        else if(c==='p')out+='0x'+(a>>>0).toString(16);
        else if(c==='%'){out+='%';ai--;}
        else out+=spec;
      } else out+=fmt[i];
    }
    const bytes = out.slice(0, len-1);
    for(let k=0;k<bytes.length;k++)m[buf+k]=bytes.charCodeAt(k)&255;
    m[buf+bytes.length]=0;
    return bytes.length;
  },
  M_StringJoin: (vm, dest, ...rest) => {
    const m=vm.caller_memory; const rd=q=>{let s='';while(m[q])s+=String.fromCharCode(m[q++]);return s;};
    let out=''; for(const a of rest){ if(a===0)break; out+=rd(a); }
    for(let k=0;k<out.length;k++)m[dest+k]=out.charCodeAt(k)&255; m[dest+out.length]=0; return dest;
  },
  M_FileExists: (vm, p) => { const fs2=require('fs'); const rd=q=>{let s='';const m=vm.caller_memory;while(m[q])s+=String.fromCharCode(m[q++]);return s;}; try{fs2.accessSync(rd(p));return 1;}catch(e){return 0;} },
  M_MakeDirectory: (vm, p) => { return 0; },

  host_trap: (vm, id) => {
    const nm = (vm.trapNames && vm.trapNames[id]) || ('#'+id);
    if (!vm.trapSeen) vm.trapSeen = [];
    if (vm.trapSeen.length < 200) vm.trapSeen.push(nm);
    if (!vm.trapCount) vm.trapCount = {};
    vm.trapCount[nm] = (vm.trapCount[nm]||0)+1;
    return null;
  },
  host_dumpfb: (vm, fbAddr, palAddr, w, h, pathAddr) => {
    const fs2 = require('fs');
    const mem = vm.caller_memory;
    const path2 = readCStr(mem, pathAddr);
    const out = Buffer.alloc(w * h * 3);
    for (let i = 0; i < w * h; i++) {
      const ci = mem[fbAddr + i];
      out[i*3]   = mem[palAddr + ci*3];
      out[i*3+1] = mem[palAddr + ci*3 + 1];
      out[i*3+2] = mem[palAddr + ci*3 + 2];
    }
    fs2.writeFileSync(path2, Buffer.concat([Buffer.from(`P6\n${w} ${h}\n255\n`), out]));
    return null;
  },
  host_write_ppm: (vm, fbAddr, palAddr, w, h, pathAddr) => {
    const fs2 = require('fs');
    const mem = vm.caller_memory;
    const path2 = readCStr(mem, pathAddr);
    const out = Buffer.alloc(w * h * 3);
    for (let i = 0; i < w * h; i++) {
      const c = mem[fbAddr + i];
      out[i*3]   = mem[palAddr + c*3];
      out[i*3+1] = mem[palAddr + c*3 + 1];
      out[i*3+2] = mem[palAddr + c*3 + 2];
    }
    fs2.writeFileSync(path2, Buffer.concat([Buffer.from(`P6\n${w} ${h}\n255\n`), out]));
    return 0;
  },
  fopen: (vm, pathAddr, modeAddr) => {
    const fs2 = require('fs');
    const path2 = readCStr(vm.caller_memory, pathAddr);
    const mode = readCStr(vm.caller_memory, modeAddr).replace('b','') || 'r';
    try { const fd = fs2.openSync(path2, mode); __fds[__nextfd] = { fd, pos: 0 }; return __nextfd++; }
    catch (e) { return 0; }
  },
  fread: (vm, bufAddr, size, nmemb, stream) => {
    const fs2 = require('fs');
    const h = __fds[stream]; if (!h) return 0;
    const want = size * nmemb;
    const tmp = Buffer.alloc(want);
    const got = fs2.readSync(h.fd, tmp, 0, want, h.pos);
    tmp.copy(vm.caller_memory, bufAddr, 0, got);
    h.pos += got;
    return size ? (got / size) | 0 : 0;
  },
  fseek: (vm, stream, off, whence) => {
    const fs2 = require('fs');
    const h = __fds[stream]; if (!h) return -1;
    if (whence === 0) h.pos = off;
    else if (whence === 1) h.pos += off;
    else { const st = fs2.fstatSync(h.fd); h.pos = st.size + off; }
    return 0;
  },
  ftell: (vm, stream) => { const h = __fds[stream]; return h ? h.pos : -1; },
  fclose: (vm, stream) => {
    const fs2 = require('fs');
    const h = __fds[stream]; if (!h) return -1;
    fs2.closeSync(h.fd); delete __fds[stream]; return 0;
  },

  host_print: (vm, v) => {
    process.stdout.write(String(v) + '\n');
    return null; // void
  },
  host_print_str: (vm, addr) => {
    // Read NUL-terminated bytes from caller memory
    const mem = vm.caller_memory;
    let s = '';
    while (mem[addr] !== 0 && addr < mem.length) {
      s += String.fromCharCode(mem[addr++]);
    }
    process.stdout.write(s);
    return null;
  },
  host_time_ms: () => 0,
  host_draw_fill:        () => null,
  host_draw_rect:        () => null,
  host_draw_rect_stroke: () => null,
  host_draw_stroke:      () => null,
  host_draw_stroke_color:() => null,
  host_draw_str:         () => null,
  host_draw_text:        () => null,
  host_draw_textnum:     () => null,
  host_cas10_get_int:    () => 0,
  host_cas10_set_int:    () => 0,
  host_cas10_get_int_by_app_type: () => 0,
  host_cas10_set_int_by_app_type: () => 0,
  host_cas10_commit:     () => 0,
  host_cas10_set_hex:    () => 0,
  host_cas10_get_hex_byte: () => 0,
  host_ignore_for:       () => null,
  launcher_open_app:     () => 0,
  // Array substrate mock — implements the array.nb interface.
  arr_new: (vm, capacity) => {
    const h = nextArrHandle++;
    ARRAYS.set(h, []);
    return h;
  },
  arr_push: (vm, handle, value) => {
    const a = ARRAYS.get(handle);
    if (!a) return null;
    a.push(value);
    return null;
  },
  arr_get: (vm, handle, index) => {
    const a = ARRAYS.get(handle);
    if (!a) return 0;
    return a[index] | 0;
  },
  arr_len: (vm, handle) => {
    const a = ARRAYS.get(handle);
    if (!a) return 0;
    return a.length;
  },
  arr_set: (vm, handle, index, value) => {
    const a = ARRAYS.get(handle);
    if (a) a[index] = value;
    return null;
  },
};

function isHost(name) { return name in HOST; }
function callHost(vm, name, args) {
  try { return HOST[name](vm, ...args); }
  catch (e) { throw new Error('host ' + name + '(' + args.join(',') + '): ' + e.message); }
}

/* ─── Interpreter ───────────────────────────────────────────────────── */

function runFunction(vm, fn, args) {
  if(!global.__CALLS)global.__CALLS={}; global.__CALLS[fn.name]=(global.__CALLS[fn.name]||0)+1;
  const bc = fn.bytecode;
  const locals = new Int32Array(fn.paramCount + fn.localCount);
  for (let i = 0; i < args.length && i < fn.paramCount; i++) {
    locals[i] = args[i] | 0;
  }
  const stack = [];
  const blockStack = []; // { kind, start, end, else_pc, stack_in }
  const jt = computeJumpTable(bc);
  let pc = 0;
  let trap = null;

  // Memory accesses always go to the CALLER's module memory in NB —
  // each function operates on its module's memory page.
  const mem = fn.module.memory;
  const prevCallerMem = vm.caller_memory;
  vm.caller_memory = mem;

  // Track call sites to resolve string call args
  const callSiteMap = fn.callSiteMap || {};

  if(global.__STEPS===undefined)global.__STEPS=0;
  while (pc < bc.length && !trap) {
    if(++global.__STEPS>500000000){throw new Error('STEP BUDGET EXCEEDED (500M) — likely reached main loop');}
    const op = bc[pc];
    let arg = 0;
    if (opHasArg(op)) {
      arg = bc.readInt32LE(pc + 1);
    }
    const next = pc + instructionSize(op);

    switch (op) {
      case 1: stack.push(arg); break;             // push
      case 3: stack.push(locals[arg]); break;     // get
      case 4: locals[arg] = stack.pop(); break;   // set
      case 5: locals[arg] = stack[stack.length-1]; break; // tee
      case 6: stack.pop(); break;                 // drop
      case 7: stack.push(stack[stack.length-1]); break; // dup

      case 10: { const b = stack.pop(); const a = stack.pop(); stack.push((a+b)|0); break; }
      case 11: { const b = stack.pop(); const a = stack.pop(); stack.push((a-b)|0); break; }
      case 12: { const b = stack.pop(); const a = stack.pop(); stack.push(Math.imul(a,b)); break; }
      case 13: { const b = stack.pop(); const a = stack.pop(); stack.push((a/b)|0); break; }
      case 14: { const b = stack.pop(); const a = stack.pop(); stack.push((a%b)|0); break; }

      case 20: { const b = stack.pop(); const a = stack.pop(); stack.push(a===b?1:0); break; }
      case 21: { const b = stack.pop(); const a = stack.pop(); stack.push(a!==b?1:0); break; }
      case 22: { const b = stack.pop(); const a = stack.pop(); stack.push(a<b?1:0); break; }
      case 23: { const b = stack.pop(); const a = stack.pop(); stack.push(a>b?1:0); break; }
      case 24: { const b = stack.pop(); const a = stack.pop(); stack.push(a<=b?1:0); break; }
      case 25: { const b = stack.pop(); const a = stack.pop(); stack.push(a>=b?1:0); break; }
      case 26: { const a = stack.pop(); stack.push(a===0?1:0); break; }

      case 30: { const b = stack.pop(); const a = stack.pop(); stack.push((a&b)|0); break; }
      case 31: { const b = stack.pop(); const a = stack.pop(); stack.push((a|b)|0); break; }
      case 32: { const b = stack.pop(); const a = stack.pop(); stack.push((a^b)|0); break; }
      case 33: { const b = stack.pop(); const a = stack.pop(); stack.push((a<<b)|0); break; }
      case 34: { const b = stack.pop(); const a = stack.pop(); stack.push((a>>b)|0); break; }

      case 40: { const addr = stack.pop(); if(addr<0||addr>mem.length-4){throw new Error("OOR load @"+addr+" in "+fn.name);} stack.push(mem.readInt32LE(addr)); break; }
      case 41: { const v = stack.pop(); const addr = stack.pop(); if(addr<0||addr>=mem.length){throw new Error("OOR store @"+addr+" in "+fn.name);} mem.writeInt32LE(v|0, addr); break; }
      case 42: { const addr = stack.pop(); if(addr<0||addr>=mem.length){throw new Error("OOR load8 @"+addr+" in "+fn.name);} stack.push(mem[addr]); break; }
      case 43: { const v = stack.pop(); const addr = stack.pop(); if(addr<0||addr>=mem.length){throw new Error("OOR store8 @"+addr+" in "+fn.name);} mem[addr] = v & 0xFF; break; }

      case 50: {  // if
        const cond = stack.pop();
        const elsePc = jt.elsePos.get(pc);
        const endPc = jt.endPos.get(pc);
        blockStack.push({ kind: 'if', start: pc, end: endPc, else_pc: elsePc });
        if (!cond) {
          // jump to else (or past end if no else)
          if (elsePc !== undefined) {
            pc = elsePc + 1;
            continue;
          } else {
            // pop the if frame since we won't see its end
            blockStack.pop();
            pc = endPc + 1;
            continue;
          }
        }
        break;
      }
      case 51: {  // else — end of then branch
        if (blockStack.length === 0) { trap = `stray else at ${pc}`; break; }
        const frame = blockStack[blockStack.length - 1];
        // skip past matching end
        pc = frame.end + 1;
        blockStack.pop();
        continue;
      }
      case 52: {  // end
        if (blockStack.length === 0) {
          // function-level end
          pc = bc.length;
          continue;
        }
        blockStack.pop();
        break;
      }
      case 53: {  // block
        const endPc = jt.endPos.get(pc);
        blockStack.push({ kind: 'block', start: pc, end: endPc, else_pc: -1 });
        break;
      }
      case 54: {  // loop
        const endPc = jt.endPos.get(pc);
        blockStack.push({ kind: 'loop', start: pc, end: endPc, else_pc: -1 });
        break;
      }
      case 55: {  // branch — br_if: if cond, branch out N levels
        const cond = stack.pop();
        if (cond) {
          if (arg >= blockStack.length) { trap = `branch ${arg} out of range`; break; }
          const target = blockStack.length - 1 - arg;
          const tf = blockStack[target];
          if (tf.kind === 'loop') {
            // branch to a loop = continue from loop start
            pc = tf.start + 1;
            // pop frames above (and not including) target
            blockStack.length = target + 1;
            continue;
          } else {
            // branch to block/if = exit it (jump past end)
            pc = tf.end + 1;
            blockStack.length = target;
            continue;
          }
        }
        break;
      }
      case 56: {  // jump — unconditional br
        if (arg >= blockStack.length) { trap = `jump ${arg} out of range`; break; }
        const target = blockStack.length - 1 - arg;
        const tf = blockStack[target];
        if (tf.kind === 'loop') {
          pc = tf.start + 1;
          blockStack.length = target + 1;
          continue;
        } else {
          pc = tf.end + 1;
          blockStack.length = target;
          continue;
        }
      }
      case 57: {  // call
        // Resolve target name from callSiteMap (keyed by pc of call opcode)
        const targetName = callSiteMap[pc];
        if (!targetName) { trap = `call site at ${pc} has no name`; break; }
        // Determine signature: count of args from extern map or target fn
        let argCount, returns;
        if (isHost(targetName)) {
          argCount = HOST[targetName].length - 1; // first arg is vm
          // host signature lookup is loose — pop based on what we know
          // For now: use externs declaration count
          const ext = fn.module.externs[targetName];
          if (ext) { argCount = ext.paramCount; returns = ext.returns; }
          else if (HOST_SIG[targetName]) { argCount = HOST_SIG[targetName].args; returns = HOST_SIG[targetName].returns; }
          else { argCount = 0; returns = false; }
        } else {
          const target = vm.registry[targetName];
          if (!target) { trap = `unknown call target ${targetName}`; break; }
          argCount = target.paramCount;
          returns = target.returns;
        }
        let callArgs = [];
        if (argCount === -1) {
          // variadic host: pop fixed args by name, count %specs in fmt, pop rest
          // M_snprintf(buf,len,fmt,...) fixed=3 ; M_StringJoin(dest,...NULL) drain to 0
          if (targetName === 'M_snprintf') {
            // stack top-down: last pushed = last vararg ... fmt, len, buf
            // We must read fmt to know count. Peek: fixed order buf,len,fmt pushed first
            // so from top: varargs..., fmt is at depth (nvar), len, buf below.
            // Simpler: pop everything the caller pushed for THIS call is unknown; instead
            // reconstruct: buf,len,fmt are 3 deepest of this call. Count specs in fmt.
            // Strategy: pop all remaining stack values into a temp until we can identify fmt.
            // Use recorded push count if available:
            const cnt = (fn.callArgCounts && fn.callArgCounts[pc]) || null;
            if (cnt) { for (let i=0;i<cnt;i++) callArgs.unshift(stack.pop()); }
            else {
              // fallback: pop 3 fixed + scan fmt for specs
              const tmp = [];
              // need buf,len,fmt at bottom: pop conservatively 8, inspect
              const grab = Math.min(16, stack.length);
              for (let i=0;i<grab;i++) tmp.unshift(stack.pop());
              // tmp = [ ...older, buf, len, fmt, v1, v2 ] hard to locate; push back all but assume 4
              // Reliable path handled below via callArgCounts; here assume 4 args
              for (let i=0;i<grab-4;i++) stack.push(tmp.shift());
              callArgs = tmp;
            }
          } else if (targetName === 'M_StringJoin') {
            // drain until NULL(0) inclusive
            const tmp=[]; while(stack.length){ const v=stack.pop(); tmp.unshift(v); if(v===0)break; }
            callArgs = tmp;
          }
        } else {
          for (let i = 0; i < argCount; i++) callArgs.unshift(stack.pop());
        }
        let result;
        if (isHost(targetName)) {
          result = callHost(vm, targetName, callArgs);
          if (returns && result === null) result = 0;
        } else {
          result = runFunction(vm, vm.registry[targetName], callArgs);
        }
        if (returns) stack.push((result|0));
        break;
      }
      case 59: {  // calli — wasm call_indirect mirror: [args..., idx]
        const fidx = stack.pop();
        const ft = fn.module.functable || [];
        const tName = ft[fidx];
        if (tName === undefined) { trap = `calli: bad functable index ${fidx}`; break; }
        const tgt = vm.registry[tName];
        if (!tgt) { trap = `calli: unknown target ${tName}`; break; }
        const cArgs = [];
        for (let i = 0; i < tgt.paramCount; i++) cArgs.unshift(stack.pop());
        const res = runFunction(vm, tgt, cArgs);
        if (tgt.returns) stack.push(res | 0);
        break;
      }
      case 60: stack.push(arg); break; // funcref — push table index
      case 58: {  // return
        const ret = fn.returns ? stack.pop() : null;
        vm.caller_memory = prevCallerMem;
        return ret;
      }
      default:
        trap = `unknown opcode ${op} at pc=${pc}`;
        break;
    }
    pc = next;
  }

  vm.caller_memory = prevCallerMem;
  if (trap) {
    process.stderr.write(`TRAP in ${fn.module.name}.${fn.name}: ${trap}\n`);
    throw new Error(trap);
  }
  // Implicit return at function end
  return fn.returns ? (stack.length > 0 ? stack[stack.length-1] : 0) : null;
}

/* ─── Driver ────────────────────────────────────────────────────────── */

function main() {
  if(process.env.TRAPNAMES_FILE){try{global.__TRAPNAMES=require("fs").readFileSync(process.env.TRAPNAMES_FILE,"utf8").split("\n");}catch(e){}} // __TRAPNAMES from env
  const args = process.argv.slice(2);
  let entry = null;
  let runInits = false;
  const inputs = [];
  for (let i = 0; i < args.length; i++) {
    if (args[i] === '--entry' || args[i] === '-e') entry = args[++i];
    else if (args[i] === '--init') runInits = true;
    else inputs.push(args[i]);
  }
  if (inputs.length === 0) {
    console.error('usage: nbrun.js [--entry MOD.FN] [--init] <module.json> [...]');
    process.exit(2);
  }

  const registry = {};
  const modules = [];
  for (const inp of inputs) {
    modules.push(loadModule(inp, registry));
  }

  const vm = {
    trapNames: (global.__TRAPNAMES||[]), registry, modules, caller_memory: null };
  global.__VM = vm;
  vm.__heapPtr = 260*1024*1024; vm.heapAlloc = (n)=>{const a=vm.__heapPtr; vm.__heapPtr+=(n+7)&~7; return a;};

  // If --init: walk modules in load order, call the function declared
  // in each module's // init: header. Falls back to <modname>_init if
  // no header (for old modules that didn't emit __module__).
  if (runInits) {
    for (const m of modules) {
      const initName = (m.meta && m.meta.init) || (m.name + '_init');
      if (registry[initName]) {
        try { runFunction(vm, registry[initName], []); }
        catch (e) { process.exit(1); }
      }
    }
  }

  if (entry) {
    const target = registry[entry] || registry[entry.split('.').pop()];
    if (!target) {
      console.error(`entry function not found: ${entry}`);
      process.exit(2);
    }
    try {
      const result = runFunction(vm, target, []);
      if (target.returns) process.stdout.write(String(result) + '\n');
    } catch (e) {
      console.error('TRAP: ' + (e && e.message ? e.message : e));
      process.exit(1);
    }
  }
}

process.on('exit', () => {
  try {
    const v = global.__VM;
    if (v && v.trapSeen) {
      console.error('=== TOP FUNCTIONS BY CALL COUNT ===');
      {const e=Object.entries(global.__CALLS||{}).sort((a,b)=>b[1]-a[1]).slice(0,25);for(const[k,c]of e)console.error('  '+c+'x '+k);}
      console.error('=== FIRST 60 STUB HITS (execution order) ===');
      console.error(v.trapSeen.slice(0,60).join(' -> '));
      console.error('=== TOP STUBS BY COUNT ===');
      const e=Object.entries(v.trapCount||{}).sort((a,b)=>b[1]-a[1]).slice(0,20);
      for (const [k,c] of e) console.error(`  ${c}x ${k}`);
    }
  } catch(e){}
});
if (require.main === module) main();
module.exports = { loadModule, runFunction };
