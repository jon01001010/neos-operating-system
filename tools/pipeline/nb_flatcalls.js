// nb_flatcalls.js: C recursion without NB recursion (pipeline part 8,
// c2nb.sh --flat). A post-pass over a translated module's NB text.
//
// NEos runs NB calls at most 256 deep (the interpreter recurses in C).
// C code that recurses deeper (a JavaScript engine's parser and
// interpreter, a recursive descent of deep data) traps there. Space
// software's way round it is the same as this: no recursion in the
// machine's own call stack. The functions that call each other in a
// cycle (each strongly connected part of the call graph: the only ones
// that can recurse) become ONE NB function, a "machine": its members'
// code is cut into parts (pieces with no call to a member inside), and a
// loop runs the part `__pc` names, found by halving. A call to a member
// pushes the part to come back to on the module's C stack (the memory
// __stack_pointer points into) and goes to the callee's first part,
// which saves the callee's own locals there (an outer run of the same
// function may still need them) before it starts; a return restores them
// and goes back to the part popped. So the C recursion's depth is bounded
// by the C stack's size (C2NB_STACK), not by NB's 256 calls. Everything
// else (calls to other functions, other modules, setjmp/longjmp's
// unwinding) stays as it was: they are ordinary NB in the parts.
//
// Kept structured (not cut): a block, loop or if with no member call in
// it (its branches out and its returns become "go to part N"), so a C
// loop without calls stays an NB loop. Members' names stay as small NB
// functions that start the machine (other functions and other modules
// call those).
'use strict';

const NEST_MAX = 32;
const ARG_OPS = new Set(['push', 'pushf', 'get', 'set', 'tee', 'global_get', 'global_set', 'call', 'branch', 'jump']);
const MEM_OPS = new Set(['load', 'store', 'load8', 'store8', 'load16', 'store16', 'fload', 'fstore']);
const I2 = new Set(['add', 'sub', 'mul', 'div', 'mod', 'div_u', 'mod_u', 'rem_u', 'and', 'or', 'xor', 'shl', 'shr', 'shr_u',
  'eq', 'ne', 'lt', 'lt_u', 'gt', 'gt_u', 'le', 'le_u', 'ge', 'ge_u']);
const F2 = new Set(['fadd', 'fsub', 'fmul', 'fdiv', 'fmin', 'fmax']);
const F2I = new Set(['feq', 'fne', 'flt', 'fgt', 'fle', 'fge']);
const I = 'i32', F = 'f32';

function parseModule(text) {
  const lines = text.split('\n');
  const fns = [], sig = new Map(), globals = new Map();
  for (const l of lines) {
    let m;
    if ((m = /^\/\/ extern (void|i32|f32) (\S+)\(([^)]*)\)/.exec(l))) {
      const ps = m[3].trim() ? m[3].split(',').map((x) => (x.trim() === 'f32' ? F : I)) : [];
      sig.set(m[2], { params: ps, ret: m[1] === 'void' ? null : m[1] });
    } else if ((m = /^global (\S+)(?: (i32|f32))?/.exec(l))) globals.set(m[1], m[2] === 'f32' ? F : I);
  }
  for (let i = 0; i < lines.length; i++) {
    const m = /^(export )?func (\S+)(?: -> (i32|f32))?\s*$/.exec(lines[i]);
    if (!m) continue;
    let j = i + 1;
    const params = [], locals = [];
    for (; j < lines.length; j++) {
      const pm = /^  (param|local) (\S+)( f32)?\s*$/.exec(lines[j]);
      if (!pm) break;
      (pm[1] === 'param' ? params : locals).push({ name: pm[2], t: pm[3] ? F : I });
    }
    let k = j;
    while (k < lines.length && lines[k] !== 'end') k++;
    // the comment lines just above the function (its C signature) go with it
    let c = i;
    while (c > 0 && /^\/\//.test(lines[c - 1]) && !/^\/\/ (data|end|cas10)/.test(lines[c - 1])) c--;
    const f = { name: m[2], exported: !!m[1], ret: m[3] || null, params, locals, body: lines.slice(j, k), from: c, at: i, to: k };
    fns.push(f);
    sig.set(f.name, { params: params.map((p) => p.t), ret: f.ret });
  }
  return { lines, fns, sig, globals };
}

// a body's lines -> a tree: {op, arg} | {ctl, body, els} | {cmt}
function tree(body) {
  const root = { ctl: 'func', body: [] };
  const st = [{ node: root, list: root.body }];
  for (const raw of body) {
    const ci = raw.indexOf('//');
    const code = ci >= 0 ? raw.slice(0, ci) : raw;
    const cmt = ci >= 0 ? raw.slice(ci + 2).trim() : '';
    const tk = code.trim() ? code.trim().split(/\s+/) : [];
    const top = () => st[st.length - 1];
    if (!tk.length && cmt) { top().list.push({ cmt }); continue; }
    for (let i = 0; i < tk.length; i++) {
      const w = tk[i];
      if (w === 'block' || w === 'loop' || w === 'if') {
        const n = { ctl: w, body: [], els: null };
        top().list.push(n); st.push({ node: n, list: n.body });
      } else if (w === 'else') { const t = top(); t.node.els = []; t.list = t.node.els; }
      else if (w === 'end') st.pop();
      else if (ARG_OPS.has(w)) top().list.push({ op: w, arg: tk[++i] });
      else if (MEM_OPS.has(w) && i + 1 < tk.length && /^-?\d+$/.test(tk[i + 1])) top().list.push({ op: w, arg: tk[++i] });
      else top().list.push({ op: w });
    }
  }
  return root.body;
}

function callsIn(list, into) {
  for (const it of list) {
    if (it.ctl) { callsIn(it.body, into); if (it.els) callsIn(it.els, into); }
    else if (it.op === 'call') into.add(it.arg);
  }
  return into;
}

// Tarjan: the call graph's strongly connected parts that can recurse
function cycles(fns, edges) {
  const idx = new Map(), low = new Map(), on = new Set(), st = [], out = [];
  let n = 0;
  const visit = (v) => {
    idx.set(v, n); low.set(v, n); n++; st.push(v); on.add(v);
    for (const w of edges.get(v) || []) {
      if (!edges.has(w)) continue;
      if (!idx.has(w)) { visit(w); low.set(v, Math.min(low.get(v), low.get(w))); }
      else if (on.has(w)) low.set(v, Math.min(low.get(v), idx.get(w)));
    }
    if (low.get(v) === idx.get(v)) {
      const c = [];
      let w;
      do { w = st.pop(); on.delete(w); c.push(w); } while (w !== v);
      if (c.length > 1 || (edges.get(v) || new Set()).has(v)) out.push(c.reverse());
    }
  };
  for (const f of fns) if (!idx.has(f.name)) visit(f.name);
  return out;
}

function depthOf(list) {
  let d = 0;
  for (const it of list) if (it.ctl) d = Math.max(d, 1 + depthOf(it.body), it.els ? 1 + depthOf(it.els) : 0);
  return d;
}

function flatten(text, opt) {
  opt = opt || {};
  const M = parseModule(text);
  const byName = new Map(M.fns.map((f) => [f.name, f]));
  for (const f of M.fns) f.tree = tree(f.body);
  const edges = new Map(M.fns.map((f) => [f.name, new Set([...callsIn(f.tree, new Set())].filter((x) => byName.has(x)))]));
  const sccs = cycles(M.fns, edges);
  if (!sccs.length) {
    if (!/__nb_fsp/.test(text)) return { text, machines: [] };
    const ls = text.split('\n');
    const gi = ls.findIndex((l) => /^global |^export func|^func /.test(l));
    ls.splice(gi, 0, 'global __nb_fsp i32 16    // (c2nb.sh --flat; no function here recurses)');
    return { text: ls.join('\n'), machines: [] };
  }
  const replace = new Map();      // function -> its new text (lines)
  const extra = [];               // machines (lines)
  const report = [];
  sccs.forEach((members, k) => {
    const res = machine(M, byName, members, k);
    for (const [nm, L] of res.wrappers) replace.set(nm, L);
    for (const x of res.lines) extra.push(x);
    report.push({ name: res.name, members: members.length, parts: res.parts, locals: res.locals });
  });
  // the module again: members' functions become their wrappers, the machines after the last function
  const out = [];
  const lastTo = Math.max(...M.fns.map((f) => f.to));
  const skip = new Map();
  for (const f of M.fns) if (replace.has(f.name)) skip.set(f.at, f);
  for (let i = 0; i < M.lines.length; i++) {
    if (skip.has(i)) {
      const f = skip.get(i);
      for (const x of replace.get(f.name)) out.push(x);
      i = f.to;
      if (i === lastTo) { out.push(''); for (const x of extra) out.push(x); }
      continue;
    }
    out.push(M.lines[i]);
    if (i === lastTo) { out.push(''); for (const x of extra) out.push(x); }
  }
  // the machines' stack: frames grow up from address 16, the C stack down to them
  const gi = out.findIndex((l) => /^global /.test(l));
  out.splice(gi >= 0 ? gi : out.findIndex((l) => /^export func|^func /.test(l)), 0,
    'global __nb_fsp i32 16    // the flat calls\' frames (tools/pipeline/nb_flatcalls.js): up from 16, the C stack down');
  return { text: out.join('\n'), machines: report };
}

function machine(M, byName, members, k) {
  const mset = new Set(members);
  const mname = '__nb_flat' + (k ? k + 1 : '');
  const locals = new Map();               // machine local -> type
  const L = (nm, t) => { if (!locals.has(nm)) locals.set(nm, t || I); return nm; };
  let nparts = 0;
  const parts = [];                       // {id, fn, why, lines: [text with relative indent], d}
  const fninfo = new Map();
  // the arguments: shared slots, by position and type
  let nai = 0, naf = 0;
  for (const nm of members) {
    const f = byName.get(nm);
    let a = 0, b = 0;
    for (const p of f.params) if (p.t === F) b++; else a++;
    nai = Math.max(nai, a); naf = Math.max(naf, b);
  }
  const argSlot = (params) => { let a = 0, b = 0; return params.map((t) => (t === F ? '__af' + b++ : '__ai' + a++)); };
  for (const nm of members) {
    const f = byName.get(nm);
    const pre = nm + '__';
    const ltype = new Map();
    for (const v of f.params.concat(f.locals)) ltype.set(v.name, v.t);
    fninfo.set(nm, { f, pre, ltype, entry: ++nparts, epi: ++nparts, spills: new Map(), own: new Set() });
  }
  // the parts' depth in the halving tree is known only at the end: limit
  // what stays structured so tree + part fit NB's 32 levels
  const estParts = members.reduce((s, nm) => s + 4 + 3 * countCalls(byName.get(nm).tree, new Set(members)), 0);
  const Test = Math.ceil(Math.log2(Math.max(2, estParts * 2 + 8)));
  const DMAX = NEST_MAX - Test - 4;
  if (DMAX < 4) throw new Error('flat calls: too many parts for NB\'s 32 levels');

  for (const nm of members) emitFunction(nm);

  function emitFunction(nm) {
    const I_ = fninfo.get(nm), f = I_.f;
    const loc = (x) => { const t = I_.ltype.get(x); if (!t) throw new Error(nm + ': unknown local ' + x); const n = I_.pre + x; I_.own.add(n); return L(n, t); };
    const spill = (i, t) => { const key = i + t; if (!I_.spills.has(key)) I_.spills.set(key, L(I_.pre + '_s' + i + (t === F ? 'f' : ''), t)); I_.own.add(I_.spills.get(key)); return I_.spills.get(key); };
    let cur = null;
    let stk = [];
    let d = 0;                 // open NB constructs inside the part
    let live = true;
    const labels = new Map();  // part id -> stack types there
    const E = (s) => cur.lines.push({ d, s });
    const begin = (id, why) => {
      cur = { id, fn: nm, why, lines: [] };
      parts.push(cur); d = 0; live = true;
      if (!labels.has(id) && id !== I_.entry) {      // no way leads here
        E('// (never reached)'); E('push 0  set __pc  ' + toLoop()); live = false; stk = []; return;
      }
      const st = labels.get(id) || [];
      stk = st.slice();
      st.forEach((t, i) => E('get ' + spill(i, t)));
    };
    const toLoop = () => 'jump @' + d + '@';    // the dispatch loop, from inside the part (@d@: d + the tree's depth)
    // go to part `id` with the stack as it is (spilled), from here
    const goTo = (id) => {
      const have = labels.get(id);
      if (have && have.length !== stk.length) {      // (code the checker counts but that never runs)
        E('// (never runs: the stack as the part expects it)');
        while (stk.length > have.length) { E('drop'); stk.pop(); }
        while (stk.length < have.length) { const t = have[stk.length]; E(t === F ? 'pushf 0.0' : 'push 0'); stk.push(t); }
      }
      if (!have) labels.set(id, stk.slice());
      for (let i = stk.length - 1; i >= 0; i--) E('set ' + spill(i, stk[i]));
      E('push ' + id + '  set __pc  ' + toLoop());
    };
    const goToIf = (id) => {     // a condition on the stack: go there if it is not 0
      stk.pop();
      E('if'); d++;
      const keep = stk.slice();
      goTo(id);
      d--; E('end');
      stk = keep;
    };
    const ret = () => {          // C's return: the result kept, this run's locals back, the caller's part
      if (f.ret && !stk.length) { E('// (never runs)'); E(f.ret === F ? 'pushf 0.0' : 'push 0'); stk.push(f.ret); }
      if (f.ret) { const t = stk.pop(); E('set ' + (t === F ? L('__rvf', F) : L('__rv', I))); }
      for (let i = stk.length - 1; i >= 0; i--) E('drop');
      E('push ' + I_.epi + '  set __pc  ' + toLoop());
    };
    const sigOf = (name) => M.sig.get(name) || null;
    const op = (it) => {
      const o = it.op, a = it.arg;
      const pop = (n) => { for (let i = 0; i < n && stk.length; i++) stk.pop(); };
      switch (o) {
        case 'push': E('push ' + a); stk.push(I); return;
        case 'pushf': E('pushf ' + a); stk.push(F); return;
        case 'get': E('get ' + loc(a)); stk.push(I_.ltype.get(a)); return;
        case 'set': E('set ' + loc(a)); pop(1); return;
        case 'tee': E('tee ' + loc(a)); return;
        case 'global_get': E('global_get ' + a); stk.push(M.globals.get(a) || I); return;
        case 'global_set': E('global_set ' + a); pop(1); return;
        case 'drop': E('drop'); pop(1); return;
        case 'dup': E('dup'); stk.push(stk[stk.length - 1]); return;
        case 'select': E('select'); { stk.pop(); const t = stk.pop(); stk.pop(); stk.push(t); } return;
        case 'nop': return;
        case 'mem_size': E(o); stk.push(I); return;
        case 'eqz': case 'mem_grow': case 'load': case 'load8': case 'load16': E(o + (a ? ' ' + a : '')); pop(1); stk.push(I); return;
        case 'fload': E(o + (a ? ' ' + a : '')); pop(1); stk.push(F); return;
        case 'store': case 'store8': case 'store16': case 'fstore': E(o + (a ? ' ' + a : '')); pop(2); return;
        case 'i2f': E(o); pop(1); stk.push(F); return;
        case 'f2i': E(o); pop(1); stk.push(I); return;
        case 'fneg': case 'fabs': case 'fsqrt': E(o); return;
        default:
      }
      if (I2.has(o)) { E(o); pop(2); stk.push(I); return; }
      if (F2.has(o)) { E(o); pop(2); stk.push(F); return; }
      if (F2I.has(o)) { E(o); pop(2); stk.push(I); return; }
      throw new Error(nm + ': NB op ' + o + ' not known to the flat-call pass');
    };
    const call = (name) => {
      const s = sigOf(name);
      if (!s) throw new Error(nm + ': calls ' + name + ', whose signature is not known');
      if (!mset.has(name)) {
        E('call ' + name);
        for (let i = 0; i < s.params.length; i++) stk.pop();
        if (s.ret) stk.push(s.ret);
        return;
      }
      if (d) throw new Error('internal: a member call inside a structured construct');
      // a call to a member: its arguments into the shared slots, the stack
      // below them spilled, the part after the call pushed, then its entry
      const slots = argSlot(s.params);
      for (let i = s.params.length - 1; i >= 0; i--) { E('set ' + L(slots[i], s.params[i])); stk.pop(); }
      const back = ++nparts;
      const after = stk.slice();
      labels.set(back, after);
      for (let i = stk.length - 1; i >= 0; i--) E('set ' + spill(i, stk[i]));
      E('global_get __nb_fsp  tee __t  push 4  add  global_set __nb_fsp  get __t  push ' + back + '  store    // the part to come back to');
      E('push ' + fninfo.get(name).entry + '  set __pc  ' + toLoop() + '    // ' + name);
      L('__t', I);
      begin(back, 'after the call to ' + name);
      if (s.ret) { const t = s.ret; E('get ' + (t === F ? L('__rvf', F) : L('__rv', I))); stk.push(t); }
    };
    // env: the original constructs around: {cut, kind, head, end} or {cut: false}
    const env = [];
    const hot = (it) => {
      if (it.hot !== undefined) return it.hot;
      let h = false;
      const scan = (list) => { for (const x of list) { if (x.ctl) { if (hot(x)) h = true; } else if (x.op === 'call' && mset.has(x.arg)) h = true; } };
      scan(it.body); if (it.els) scan(it.els);
      it.hot = h;
      return h;
    };
    const items = (list) => {
      for (const it of list) {
        if (!live) return;
        if (it.cmt !== undefined) { E('// ' + it.cmt); continue; }
        if (it.ctl) { construct(it); continue; }
        if (it.op === 'call') { call(it.arg); continue; }
        if (it.op === 'return') { ret(); live = false; return; }
        if (it.op === 'branch' || it.op === 'jump') {
          const n = +it.arg;
          const tgt = env[env.length - 1 - n];
          if (!tgt) throw new Error(nm + ': branch out of the function');
          if (!tgt.cut) {
            E(it.op + ' ' + n);
            if (it.op === 'branch') stk.pop();
            if (tgt.kind !== 'loop' && !tgt.endStk) tgt.endStk = stk.slice();
            if (it.op === 'jump') { live = false; return; }
            continue;
          }
          const id = tgt.kind === 'loop' ? tgt.head : tgt.end;
          if (it.op === 'branch') goToIf(id);
          else { goTo(id); live = false; return; }
          continue;
        }
        op(it);
      }
    };
    const construct = (it) => {
      const cut = d === 0 && (hot(it) || d + 1 + depthOf([it]) > DMAX || stk.length - (it.ctl === 'if' ? 1 : 0) > 0);
      if (!cut) {
        if (d + depthOf([it]) > DMAX) throw new Error(nm + ': nested too deep to keep structured');
        if (it.ctl === 'if') stk.pop();
        const base = stk.slice();
        E(it.ctl); d++;
        const fr = { cut: false, kind: it.ctl, endStk: null };
        env.push(fr);
        items(it.body);
        if (live && !fr.endStk) fr.endStk = stk.slice();
        if (it.els) { d--; E('else'); d++; stk = base.slice(); live = true; items(it.els); if (live && !fr.endStk) fr.endStk = stk.slice(); }
        env.pop();
        d--; E('end');
        // after it: the stack where it ends (or, if no way reaches its end,
        // as it began: what follows is the translator's never-run padding)
        live = true;
        stk = fr.endStk || base.slice();
        return;
      }
      const end = ++nparts;
      if (it.ctl === 'loop') {
        const head = ++nparts;
        goTo(head);
        begin(head, 'loop');
        env.push({ cut: true, kind: 'loop', head, end });
        items(it.body);
        env.pop();
        if (live) goTo(end);
        begin(end, 'after the loop');
        return;
      }
      if (it.ctl === 'block') {
        env.push({ cut: true, kind: 'block', end });
        items(it.body);
        env.pop();
        if (live) goTo(end);
        begin(end, 'after the block');
        return;
      }
      // if: then / else as parts
      const thn = ++nparts, els = it.els ? ++nparts : end;
      stk.pop();
      const base = stk.slice();
      E('if'); d++;
      goTo(thn);
      d--; E('else'); d++;
      stk = base.slice();
      goTo(els);
      d--; E('end');
      begin(thn, 'then');
      env.push({ cut: true, kind: 'if', end });
      items(it.body);
      if (live) goTo(end);
      if (it.els) { begin(els, 'else'); items(it.els); if (live) goTo(end); }
      env.pop();
      begin(end, 'after the if');
    };
    // the first part: this run's locals saved (an outer run may need them),
    // the arguments in, the others 0 as WebAssembly starts them
    begin(I_.entry, 'start');
    const entryPart = cur;
    items(f.tree);
    if (live) ret();
    // (the entry's frame save is written now: the spill locals are known)
    const own = [...I_.own];
    const save = [];
    save.push('global_get __nb_fsp  tee __t  push ' + 4 * own.length + '  add  global_set __nb_fsp    // ' +
              own.length + ' locals of an earlier run of ' + nm + ' kept');
    save.push('global_get __nb_fsp  global_get __stack_pointer  gt_u  if  push 1  push 0  div  drop  end    // (the C stack is full: stop)');
    own.forEach((v, j) => save.push('get __t  get ' + v + '  ' + (locals.get(v) === F ? 'fstore' : 'store') + ' ' + 4 * j));
    const slots = argSlot(f.params.map((p) => p.t));
    f.params.forEach((p, j) => { if (I_.own.has(I_.pre + p.name)) save.push('get ' + L(slots[j], p.t) + '  set ' + I_.pre + p.name); });
    for (const v of own) if (!f.params.some((p) => I_.pre + p.name === v)) save.push((locals.get(v) === F ? 'pushf 0.0' : 'push 0') + '  set ' + v);
    entryPart.lines = save.map((s) => ({ d: 0, s })).concat(entryPart.lines);
    // the end of a run: the locals back, the part to go back to
    const epi = { id: I_.epi, fn: nm, why: 'return', lines: [] };
    const P = (s) => epi.lines.push({ d: 0, s });
    P('global_get __nb_fsp  push ' + 4 * own.length + '  sub  set __t');
    own.forEach((v, j) => P('get __t  ' + (locals.get(v) === F ? 'fload' : 'load') + ' ' + 4 * j + '  set ' + v));
    P('get __t  push 4  sub  tee __t  load  set __pc  get __t  global_set __nb_fsp');
    P('jump @0@');
    parts.push(epi);
  }

  // the machine
  parts.sort((a, b) => a.id - b.id);
  const ids = parts.map((p) => p.id);
  for (let i = 0; i < ids.length; i++) if (ids[i] !== i + 1) throw new Error('internal: parts not numbered 1..' + ids.length);
  const out = [];
  out.push('// ' + mname + ': the C functions ' + members.join(', ') + ' call each other in a cycle;');
  out.push('// they run here, without NB calls between them (tools/pipeline/nb_flatcalls.js):');
  out.push('// each is cut into parts at its calls to the others; __pc names the part to');
  out.push('// run, found by halving. A call keeps the part to come back to on the C stack,');
  out.push('// and the callee keeps its earlier run\'s locals there; a return gives them back.');
  out.push('func ' + mname + ' -> i32');
  out.push('  param __entry');
  for (let i = 0; i < nai; i++) out.push('  param ' + L('__ai' + i, I));
  for (let i = 0; i < naf; i++) out.push('  param ' + L('__af' + i, F) + ' f32');
  L('__pc', I); L('__rv', I); L('__rvf', F); L('__t', I);
  const argNames = new Set([...Array(nai).keys()].map((i) => '__ai' + i).concat([...Array(naf).keys()].map((i) => '__af' + i)));
  for (const [v, t] of locals) if (!argNames.has(v)) out.push('  local ' + v + (t === F ? ' f32' : ''));
  out.push('  global_get __nb_fsp  tee __t  push 4  add  global_set __nb_fsp  get __t  push 0  store    // part 0: the way out');
  out.push('  get __entry  set __pc');
  out.push('  block');
  out.push('    loop');
  out.push('      get __pc  eqz  branch 1');
  const ind = (n) => '  '.repeat(n);
  const treeOut = (a, b, depth) => {        // parts[a..b), at `depth` ifs inside the loop
    if (b - a === 1) {
      const p = parts[a];
      const pad = T - depth;                  // keep every part at T ifs deep: its jumps say `jump d + T`
      for (let i = 0; i < pad; i++) out.push(ind(3) + 'push 1  if    // (a level, so every part is as deep)');
      const base = 3;
      out.push(ind(base) + '// part ' + p.id + ': ' + p.fn + ', ' + p.why);
      for (const x of p.lines) out.push(ind(base + x.d) + x.s);
      for (let i = pad - 1; i >= 0; i--) out.push(ind(3) + 'end');
      return;
    }
    const mid = a + ((b - a) >> 1);
    // (the halving's levels are not indented, or the parts would sit 30 spaces in)
    out.push(ind(3) + 'get __pc  push ' + parts[mid].id + '  lt_u  if    // level ' + (depth + 1) + ': parts ' + parts[a].id + '-' + (parts[mid].id - 1) + ' / ' + parts[mid].id + '-' + parts[b - 1].id);
    treeOut(a, mid, depth + 1);
    out.push(ind(3) + 'else    // level ' + (depth + 1));
    treeOut(mid, b, depth + 1);
    out.push(ind(3) + 'end    // level ' + (depth + 1));
  };
  const T = Math.ceil(Math.log2(Math.max(2, parts.length)));
  if (T > Test + 1) throw new Error('flat calls: more parts (' + parts.length + ') than the structure was sized for');
  for (const p of parts) for (const x of p.lines) x.s = x.s.replace(/@(\d+)@/g, (_, n) => String(+n + T));
  treeOut(0, parts.length, 0);
  out.push('    end');
  out.push('  end');
  out.push('  get __rv');
  out.push('end');
  out.push('');
  // the wrappers: each member's own name starts the machine there
  const wrappers = new Map();
  for (const nm of members) {
    const I_ = fninfo.get(nm), f = I_.f;
    const W = [];
    W.push((f.exported ? 'export ' : '') + 'func ' + nm + (f.ret ? ' -> ' + f.ret : ''));
    for (const p of f.params) W.push('  param ' + p.name + (p.t === F ? ' f32' : ''));
    W.push('  // runs in ' + mname + ' (C recursion without NB recursion: tools/pipeline/nb_flatcalls.js)');
    const slots = argSlot(f.params.map((p) => p.t));
    const args = ['push ' + I_.entry];
    for (let i = 0; i < nai; i++) { const j = slots.indexOf('__ai' + i); args.push(j >= 0 ? 'get ' + f.params[j].name : 'push 0'); }
    for (let i = 0; i < naf; i++) { const j = slots.indexOf('__af' + i); args.push(j >= 0 ? 'get ' + f.params[j].name : 'pushf 0.0'); }
    W.push('  ' + args.join('  ') + '  call ' + mname);
    if (f.ret === F) W.push('  drop  global_get __nb_rvf');
    else if (!f.ret) W.push('  drop');
    W.push('end');
    wrappers.set(nm, W);
  }
  // an f32 result leaves the machine through a global
  if (members.some((nm) => byName.get(nm).ret === F)) throw new Error('flat calls: a member with a float result (not done yet)');
  return { name: mname, lines: out, wrappers, parts: parts.length, locals: locals.size };
}

function countCalls(list, mset) {
  let n = 0;
  for (const it of list) {
    if (it.ctl) n += 1 + countCalls(it.body, mset) + (it.els ? countCalls(it.els, mset) : 0);
    else if (it.op === 'call' && mset.has(it.arg)) n++;
    else if (it.op === 'branch' || it.op === 'jump' || it.op === 'return') n++;
  }
  return n;
}

module.exports = { flatten };

if (require.main === module) {
  const fs = require('fs');
  const r = flatten(fs.readFileSync(process.argv[2], 'utf8'));
  process.stdout.write(r.text);
  for (const m of r.machines) console.error(m.name + ': ' + m.members + ' functions, ' + m.parts + ' parts, ' + m.locals + ' locals');
}
