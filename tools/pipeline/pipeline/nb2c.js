#!/usr/bin/env node
/* nb2c.js — NB text → C source decompiler
 * Usage: node nb2c.js input.nb > output.c
 *
 * Pattern-matches NB instruction sequences back to C constructs.
 * Recognizes: assignments, struct access, array indexing, if/else,
 * while/for loops, function calls, arithmetic, comparisons.
 */
const fs = require('fs');
const lines = fs.readFileSync(process.argv[2], 'utf8').split('\n');

let out = '';
function em(s) { out += s + '\n'; }

// Pass 1: collect metadata
let structs = {}, consts = {}, arrays = {}, globals = {};
let funcs = [];
let currentFunc = null;

// Reverse lookup: address → global name, base → array name
let addrToGlobal = {}, baseToArray = {};

for (let line of lines) {
  let t = line.trim();
  if (!t || t.startsWith('//')) continue;
  let p = t.split(/\s+/);

  if (p[0] === 'struct') {
    let name = p[1], size = parseInt(p[2]);
    structs[name] = { size, fields: {}, fieldsByOffset: {} };
    continue;
  }
  if (p[0] === 'field') {
    let lastStruct = Object.keys(structs).pop();
    if (lastStruct) {
      let off = parseInt(p[2]), type = p[3] || 'i32';
      structs[lastStruct].fields[p[1]] = { offset: off, type };
      structs[lastStruct].fieldsByOffset[off] = { name: p[1], type };
    }
    continue;
  }
  if (p[0] === 'const') {
    let v = parseInt(p[2]);
    consts[p[1]] = isNaN(v) ? p[2] : v;
    if (p[1].endsWith('_ADDR')) {
      let gname = p[1].replace('_ADDR', '');
      globals[gname] = v;
      addrToGlobal[v] = gname;
    }
    if (p[1].endsWith('_BASE')) {
      let aname = p[1].replace('_BASE', '');
      baseToArray[v] = aname;
    }
    continue;
  }

  if (p[0] === 'export' || p[0] === 'func') {
    let exported = p[0] === 'export';
    let parts = exported ? p.slice(1) : p;
    let name = parts[1];
    let retType = 'void';
    let arrowIdx = t.indexOf('->');
    if (arrowIdx >= 0) retType = t.substring(arrowIdx + 2).trim();
    currentFunc = { name, retType, params: [], locals: [], body: [], exported };
    funcs.push(currentFunc);
    continue;
  }
  if (p[0] === 'param' && currentFunc) {
    currentFunc.params.push({ name: p[1], type: p[2] || 'i32' });
    continue;
  }
  if (p[0] === 'local' && currentFunc) {
    currentFunc.locals.push({ name: p[1], type: p[2] || 'i32' });
    continue;
  }
  if (p[0] === 'end' && currentFunc && !line.startsWith(' ')) {
    currentFunc = null;
    continue;
  }
  if (currentFunc) currentFunc.body.push(t);
}

// Resolve const names from addresses
function addrName(v) { return addrToGlobal[v] || null; }
function baseName(v) { return baseToArray[v] || null; }
function cType(t) { return t === 'f32' ? 'float' : t === 'f64' ? 'double' : 'int'; }

// Find struct by element size
function structBySize(sz) {
  for (let sn in structs) if (structs[sn].size === sz) return sn;
  return null;
}
function fieldByOffset(structName, off) {
  if (!structs[structName]) return null;
  return structs[structName].fieldsByOffset[off] || null;
}

// Emit struct typedefs
for (let sn in structs) {
  em('typedef struct {');
  for (let fn in structs[sn].fields) {
    let f = structs[sn].fields[fn];
    em('    ' + cType(f.type) + ' ' + fn + ';');
  }
  em('} ' + sn + ';');
  em('');
}

// Emit array declarations
let emittedArrays = {};
for (let aname in baseToArray) {
  let name = baseToArray[aname];
  let sizeConst = consts[name + '_SIZE'];
  let sn = structBySize(sizeConst);
  let typeName = sn || 'int';
  // Guess count from address gaps or const
  let count = '?';
  for (let cn in consts) {
    if (cn === 'MAX_ITEMS' || cn === 'MAX_' + name.toUpperCase() || cn === name.toUpperCase() + '_MAX') {
      count = cn;
    }
  }
  // Try to find count from comments in original nb
  em('static ' + typeName + ' ' + name + '[' + count + '];');
  emittedArrays[name] = { type: typeName, elemSize: sizeConst };
}

// Emit global variables
for (let gn in globals) {
  if (emittedArrays[gn]) continue;
  em('static int ' + gn + ' = 0;');
}
em('');

// Pass 2: decompile each function body
for (let func of funcs) {
  // Skip hidden internal funcs
  if (func.name === '__brick_init') continue;
  
  let retC = func.retType === 'none' ? 'void' : cType(func.retType);
  let paramStr = func.params.length === 0 ? 'void' :
    func.params.map(p => cType(p.type) + ' ' + p.name).join(', ');
  em(retC + ' ' + func.name + '(' + paramStr + ') {');

  // Emit local declarations (skip internal temps)
  let realLocals = func.locals.filter(l => !l.name.startsWith('_'));
  for (let l of realLocals) em('    ' + cType(l.type) + ' ' + l.name + ';');

  // Decompile body using stack simulation
  let body = func.body;
  let stack = [];
  let indent = 1;
  let skipEnds = 0;
  let pad = () => '    '.repeat(indent);

  // Tokenize body: split multi-op lines like "get i push 1 add set i"
  let ops = [];
  let argOps = new Set(['push','pushf','pushd','get','set','tee','call','jump','branch','global_get','global_set','param','local']);
  for (let line of body) {
    let tokens = line.trim().split(/\s+/);
    let ti = 0;
    while (ti < tokens.length) {
      if (tokens[ti].startsWith('//')) break; // skip comments
      if (argOps.has(tokens[ti]) && ti + 1 < tokens.length) {
        ops.push(tokens[ti] + ' ' + tokens[ti + 1]);
        ti += 2;
      } else {
        ops.push(tokens[ti]);
        ti++;
      }
    }
  }

  for (let i = 0; i < ops.length; i++) {
    let t = ops[i];
    let p = t.split(/\s+/);
    let op = p[0];

    // Stack operations
    if (op === 'push') {
      let v = p[1];
      let gn = addrToGlobal[parseInt(v)];
      let bn = baseToArray[parseInt(v)];
      if (gn) stack.push({ type: 'global_addr', name: gn });
      else if (bn) stack.push({ type: 'array_base', name: bn });
      else stack.push({ type: 'const', value: v });
    }
    else if (op === 'pushf') stack.push({ type: 'constf', value: p[1] + 'f' });
    else if (op === 'get') stack.push({ type: 'var', name: p[1] });
    else if (op === 'set') {
      let val = stack.pop() || { type: 'const', value: '0' };
      let varName = p[1];
      if (varName.startsWith('_')) {
        // Look ahead for global store pattern: set _val / push ADDR / get _val / store
        if (varName === '_val' && i + 3 < ops.length) {
          let n1 = ops[i+1].split(/\s+/), n2 = ops[i+2].split(/\s+/), n3 = ops[i+3];
          if (n1[0] === 'push' && n2[0] === 'get' && n2[1] === '_val' && n3 === 'store') {
            let gn = addrToGlobal[parseInt(n1[1])];
            if (gn) { em(pad() + gn + ' = ' + expr(val) + ';'); i += 3; continue; }
          }
        }
        // Compound assign: set _addr / get _addr / load / [expr] / [op] / set _val / get _addr / get _val / store
        if (varName === '_addr' && i + 2 < ops.length) {
          let n1 = ops[i+1].split(/\s+/), n2 = ops[i+2];
          if (n1[0] === 'get' && n1[1] === '_addr' && (n2 === 'load' || n2 === 'fload')) {
            // Scan ahead for set _val / get _addr / get _val / store
            let compoundEnd = -1;
            for (let j = i + 3; j < Math.min(i + 12, ops.length); j++) {
              let jt = ops[j].split(/\s+/);
              if (jt[0] === 'set' && jt[1] === '_val' && j + 3 < ops.length) {
                let k1 = ops[j+1].split(/\s+/), k2 = ops[j+2].split(/\s+/), k3 = ops[j+3];
                if (k1[0] === 'get' && k1[1] === '_addr' && k2[0] === 'get' && k2[1] === '_val' && (k3 === 'store' || k3 === 'fstore')) {
                  compoundEnd = j + 3;
                  // The ops between i+3 and j are: [value expr] [operator]
                  // The operator is the last op before set _val
                  let compOp = ops[j-1]; // add, sub, mul, etc
                  let opMap = { 'add': '+=', 'sub': '-=', 'mul': '*=', 'div': '/=', 'fadd': '+=', 'fsub': '-=', 'fmul': '*=', 'fdiv': '/=', 'or': '|=', 'and': '&=', 'xor': '^=', 'shl': '<<=', 'shr': '>>=' };
                  let cOp = opMap[compOp] || ('+= /* ' + compOp + ' */');
                  // Evaluate the value expression (between i+3 and j-1)
                  // For simple cases it's just one get or push
                  let valOps = ops.slice(i + 3, j - 1);
                  let valStr = '?';
                  if (valOps.length === 1) {
                    let vp = valOps[0].split(/\s+/);
                    if (vp[0] === 'get') valStr = vp[1];
                    else if (vp[0] === 'push') valStr = vp[1];
                    else if (vp[0] === 'pushf') valStr = vp[1] + 'f';
                  } else valStr = '/* complex */';
                  // If val is a bare array_access (no field), add first field for offset 0
                  let lhs = val;
                  if (lhs.type === 'array_access') {
                    let arrInfo = emittedArrays[lhs.name]; let sn = arrInfo ? structBySize(arrInfo.elemSize) : null;
                    let f0 = sn ? fieldByOffset(sn, 0) : null;
                    if (f0) lhs = { type: 'field_access', base: lhs, field: f0.name };
                  }
                  em(pad() + expr(lhs) + ' ' + cOp + ' ' + valStr + ';');
                  i = compoundEnd;
                  break;
                }
              }
            }
            if (compoundEnd >= 0) continue;
            // Fallback: not a compound pattern
            stack.push({ type: 'compound_addr', addr: val });
            i++; i++; // skip get _addr and load
            stack.push({ type: 'compound_load', addr: val });
            continue;
          }
        }
        stack.push({ type: 'temp', name: varName, val });
        continue;
      }
      em(pad() + varName + ' = ' + expr(val) + ';');
    }
    else if (op === 'add') { let b = stack.pop(), a = stack.pop(); stack.push(foldAdd(a, b)); }
    else if (op === 'sub') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '-', a, b }); }
    else if (op === 'mul') { let b = stack.pop(), a = stack.pop(); stack.push(foldMul(a, b)); }
    else if (op === 'div') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '/', a, b }); }
    else if (op === 'mod') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '%', a, b }); }
    else if (op === 'and') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '&', a, b }); }
    else if (op === 'or') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '|', a, b }); }
    else if (op === 'xor') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '^', a, b }); }
    else if (op === 'shl') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '<<', a, b }); }
    else if (op === 'shr') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '>>', a, b }); }
    else if (op === 'eq') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '==', a, b }); }
    else if (op === 'ne') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '!=', a, b }); }
    else if (op === 'lt') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '<', a, b }); }
    else if (op === 'gt') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '>', a, b }); }
    else if (op === 'le') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '<=', a, b }); }
    else if (op === 'ge') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '>=', a, b }); }
    else if (op === 'eqz') { let a = stack.pop(); stack.push({ type: 'unop', op: '!', a }); }
    else if (op === 'fadd') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '+', a, b }); }
    else if (op === 'fsub') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '-', a, b }); }
    else if (op === 'fmul') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '*', a, b }); }
    else if (op === 'fdiv') { let b = stack.pop(), a = stack.pop(); stack.push({ type: 'binop', op: '/', a, b }); }
    else if (op === 'fneg') { let a = stack.pop(); stack.push({ type: 'unop', op: '-', a }); }
    else if (op === 'i2f') { let a = stack.pop(); stack.push({ type: 'cast', to: 'float', a }); }
    else if (op === 'f2i') { let a = stack.pop(); stack.push({ type: 'cast', to: 'int', a }); }
    else if (op === 'load') {
      let addr = stack.pop();
      stack.push(foldLoad(addr));
    }
    else if (op === 'fload') {
      let addr = stack.pop();
      stack.push(foldLoad(addr, 'f32'));
    }
    else if (op === 'store') {
      let val = stack.pop(), addr = stack.pop();
      em(pad() + foldStore(addr, val) + ';');
    }
    else if (op === 'fstore') {
      let val = stack.pop(), addr = stack.pop();
      em(pad() + foldStore(addr, val) + ';');
    }
    else if (op === 'call') {
      // Count args from type info (we don't have it, guess from stack)
      let fname = p[1];
      stack.push({ type: 'call', name: fname, note: 'args_unknown' });
    }
    else if (op === 'return') {
      let val = stack.length > 0 && func.retType !== 'none' ? stack.pop() : null;
      em(pad() + 'return' + (val ? ' ' + expr(val) : '') + ';');
    }
    else if (op === 'if') {
      let cond = stack.pop() || { type: 'const', value: '1' };
      em(pad() + 'if (' + expr(cond) + ') {');
      indent++;
    }
    else if (op === 'else') { indent--; em(pad() + '} else {'); indent++; }
    else if (op === 'end') { if (skipEnds > 0) { skipEnds--; } else { indent--; em(pad() + '}'); } }
    else if (op === 'block') {
      // Detect for/while pattern: block / loop / [cond] / eqz / branch 1
      if (i + 1 < ops.length && ops[i+1] === 'loop') {
        // Scan for the eqz / branch 1 to extract condition
        // and jump 0 before end/end to extract increment
        let condParts = [], bodyStart = -1;
        for (let j = i + 2; j < ops.length; j++) {
          if (ops[j] === 'eqz' && j + 1 < ops.length && ops[j+1] === 'branch 1') {
            bodyStart = j + 2;
            break;
          }
          condParts.push(ops[j]);
        }
        if (bodyStart > 0) {
          // Evaluate condition on a temp stack
          let condStack = [];
          for (let cp of condParts) {
            let cpp = cp.split(/\s+/);
            if (cpp[0] === 'get') condStack.push({ type: 'var', name: cpp[1] });
            else if (cpp[0] === 'push') {
              let gn = addrToGlobal[parseInt(cpp[1])]; let bn = baseToArray[parseInt(cpp[1])];
              condStack.push(gn ? { type: 'global_load', name: gn } : { type: 'const', value: cpp[1] });
            }
            else if (cpp[0] === 'load') { let a = condStack.pop(); condStack.push(foldLoad(a)); }
            else if (['lt','gt','le','ge','eq','ne'].includes(cpp[0])) {
              let b = condStack.pop(), a = condStack.pop();
              let opMap = { lt:'<', gt:'>', le:'<=', ge:'>=', eq:'==', ne:'!=' };
              condStack.push({ type: 'binop', op: opMap[cpp[0]], a, b });
            }
          }
          let condExpr = condStack.length > 0 ? expr(condStack[0]) : 'true';
          em(pad() + 'while (' + condExpr + ') {');
          indent++;
          skipEnds++; i = bodyStart - 1; // -1 because for loop will i++
          continue;
        }
      }
      em(pad() + '{ /* block */');
      indent++;
    }
    else if (op === 'loop') { em(pad() + 'while (1) {'); indent++; }
    else if (op === 'jump') {
      // jump 0 right before end/end is just the natural loop continue - suppress it
      if (p[1] === '0' && i + 1 < ops.length && ops[i+1] === 'end') { continue; }
      em(pad() + (p[1] === '0' ? 'continue;' : 'break;'));
    }
    else if (op === 'branch') em(pad() + 'if (' + expr(stack.pop() || {type:'const',value:'1'}) + ') break;');
    else if (op === 'eqz') { let a = stack.pop(); stack.push({ type: 'unop', op: '!', a }); }
    else if (op === 'drop') stack.pop();
    else { em(pad() + '// ' + t); }
  }

  em('}');
  em('');
}

// Expression to string
function expr(node) {
  if (!node) return '???';
  if (node.type === 'const') return '' + node.value;
  if (node.type === 'constf') return '' + node.value;
  if (node.type === 'var') return node.name;
  if (node.type === 'temp') return expr(node.val);
  if (node.type === 'global_addr') return '&' + node.name;
  if (node.type === 'global_load') return node.name;
  if (node.type === 'array_base') return node.name;
  if (node.type === 'array_access') return node.name + '[' + expr(node.index) + ']';
  if (node.type === 'field_access') return expr(node.base) + '.' + node.field;
  if (node.type === 'deref') return '*(' + expr(node.addr) + ')';
  if (node.type === 'binop') {
    let a = expr(node.a), b = expr(node.b);
    return '(' + a + ' ' + node.op + ' ' + b + ')';
  }
  if (node.type === 'unop') return node.op + '(' + expr(node.a) + ')';
  if (node.type === 'cast') return '(' + node.to + ')' + expr(node.a);
  if (node.type === 'call') return node.name + '(/*args*/)';
  return '/* ? ' + JSON.stringify(node) + ' */';
}

// Fold array[i] pattern: base + index * elemSize → array[index]
function foldAdd(a, b) {
  // array_base + (index * size) → array_access
  if (a && a.type === 'array_base' && b && b.type === 'binop' && b.op === '*') {
    return { type: 'array_access', name: a.name, index: b.a };
  }
  // array_access + field_offset → field_access
  if (a && a.type === 'array_access' && b && b.type === 'const') {
    let off = parseInt(b.value);
    let arrInfo = emittedArrays[a.name];
    let sn = arrInfo ? structBySize(arrInfo.elemSize) : null;
    let field = sn ? fieldByOffset(sn, off) : null;
    if (field) return { type: 'field_access', base: a, field: field.name };
    if (off === 0) return a;
  }
  return { type: 'binop', op: '+', a, b };
}

function foldMul(a, b) {
  return { type: 'binop', op: '*', a, b };
}

function foldLoad(addr, loadType) {
  // global_addr → global name
  if (addr && addr.type === 'global_addr') return { type: 'global_load', name: addr.name };
  // array_access (no field) → arr[i] dereference
  if (addr && addr.type === 'array_access') { let arrInfo = emittedArrays[addr.name]; let sn = arrInfo ? structBySize(arrInfo.elemSize) : null; let f0 = sn ? fieldByOffset(sn, 0) : null; return f0 ? { type: 'field_access', base: addr, field: f0.name } : addr; }
  // field_access → direct read
  if (addr && addr.type === 'field_access') return addr;
  return { type: 'deref', addr };
}

function foldStore(addr, val) {
  // global_addr → global = val
  if (addr && addr.type === 'global_addr') return addr.name + ' = ' + expr(val);
  if (addr && addr.type === 'temp' && addr.val && addr.val.type === 'global_addr') return addr.val.name + ' = ' + expr(val);
  // field_access → struct.field = val
  if (addr && addr.type === 'field_access') return expr(addr) + ' = ' + expr(val);
  // array_access → arr[i] = val
  if (addr && addr.type === 'array_access') { let arrInfo = emittedArrays[addr.name]; let sn = arrInfo ? structBySize(arrInfo.elemSize) : null; let f0 = sn ? fieldByOffset(sn, 0) : null; return (f0 ? expr(addr) + '.' + f0.name : expr(addr)) + ' = ' + expr(val); }
  // temp holding addr
  if (addr && addr.type === 'temp') return expr(addr) + ' = ' + expr(val);
  if (addr && addr.type === 'var') return '*' + addr.name + ' = ' + expr(val);
  return '*(' + expr(addr) + ') = ' + expr(val);
}

process.stdout.write(out);
