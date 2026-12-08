#!/usr/bin/env node
/* parstype.js — type-annotate a .pars JSON AST
 *
 * Second stage of the new three-stage pipeline:
 *
 *   foo.js   ──js2pars──▶  foo.pars  ──parstype──▶  foo.pars.typed  ──pars2nb──▶  foo.nb
 *
 * Walks the AST produced by js2pars and annotates every expression
 * node with a `tsType` field, every function declaration with typed
 * params and a return type, and every variable declaration with the
 * inferred local type. Object shapes are interned in a top-level
 * `shapes` table.
 *
 * Output schema additions on top of .pars:
 *   - Program.shapes:   [{ id, fields: [{name, type, offset}], totalSize }, ...]
 *   - Program.usesAlloc: bool
 *   - Program.usesArray: bool
 *   - FunctionDeclaration.params[i].tsType:  'i32'|'f32'|'str'|'obj'|'arr'
 *   - FunctionDeclaration.params[i].shape:   shape id (when tsType === 'obj')
 *   - FunctionDeclaration.returns:           'void'|'i32'|'f32'|'str'|'obj'|'arr'
 *   - FunctionDeclaration.returnShape:       shape id (when returns === 'obj')
 *   - FunctionDeclaration.locals:            [{ name, tsType, shape? }, ...]
 *   - any expression node:    .tsType    (and .shape if tsType === 'obj')
 *
 * The big design point:  type inference here is a real iterative pass
 * over the AST, not regex-on-source.  Each iteration walks every
 * function, propagates types from initializers and call sites, and
 * stops when nothing changes.  String/array ambiguity is resolved by
 * looking at how a value is actually USED in expression nodes — not by
 * pattern-matching the source text.
 *
 * Type lattice (smallest set we need for v0.4-feature parity):
 *
 *     unknown
 *      /  |  \  \   \
 *   i32 f32 str obj arr
 *
 * Conflict: if two passes assign incompatible types to the same
 * variable, that's an error in the user code (or in inference) and
 * we surface it.
 *
 * Usage:
 *   node parstype.js prog.pars > prog.pars.typed
 *
 * Or via stdin:
 *   node js2pars.js prog.js | node parstype.js > prog.pars.typed
 */
'use strict';

const fs = require('fs');

// ─── Input ─────────────────────────────────────────────────────────────────

let raw;
if (process.argv.length >= 3 && process.argv[2] !== '-') {
  raw = fs.readFileSync(process.argv[2], 'utf8');
} else {
  raw = fs.readFileSync(0, 'utf8');
}
const program = JSON.parse(raw);
if (program.type !== 'Program') {
  console.error('parstype: input is not a Program node');
  process.exit(2);
}

// ─── Shapes table ──────────────────────────────────────────────────────────

const shapes = [];
const shapeBySig = {};

function shapeSig(fields) {
  return fields.map(f => f.name + ':' + f.type).sort().join('|');
}

function internShape(fields) {
  const sig = shapeSig(fields);
  if (sig in shapeBySig) return shapeBySig[sig];
  const id = shapes.length;
  let off = 0;
  const layout = fields.map(f => {
    const size = (f.type === 'str') ? 8 : 4;
    const e = { name: f.name, type: f.type, offset: off };
    off += size;
    return e;
  });
  shapes.push({ id, fields: layout, totalSize: off, sig });
  shapeBySig[sig] = id;
  return id;
}

function shapeFieldType(shapeId, fieldName) {
  if (shapeId == null || shapeId < 0) return null;
  const sh = shapes[shapeId];
  const f = sh.fields.find(f => f.name === fieldName);
  return f ? f.type : null;
}

// ─── Class desugaring ──────────────────────────────────────────────────────
// Each ClassDeclaration becomes one FunctionDeclaration per method,
// named C__methodName, with an extra leading param `self` taking the
// place of `this`. ThisExpression nodes in the bodies are rewritten as
// Identifier("self"). The constructor body is wrapped to allocate
// `self` from a synthesized object literal at the top, then return self.
//
// `new C(args)` is rewritten as Call("C__ctor", args).
// `obj.method(args)` (where obj is class-shaped) is rewritten as
// Call("C__method", [obj, ...args]) — but that rewrite happens at type-
// checking time when we know obj's class, since `obj.method(args)` is a
// MethodCall node and we don't know the receiver's class yet.
//
// Tracks: classNames maps class name → list of method names. parstype
// uses this to rewrite MethodCall when the receiver's tsType matches.
const classNames = {};   // 'Point' → { ctor: { params: [...] }, methods: { dist_sq: { params: [...] } } }
const classNameByShape = {};   // shape id → className. Populated when ctors complete.

function rewriteThisInBody(body) {
  function walk(n) {
    if (!n || typeof n !== 'object') return n;
    if (Array.isArray(n)) return n.map(walk);
    if (n.type === 'ThisExpression') {
      return { type: 'Identifier', name: 'self', loc: n.loc };
    }
    const out = {};
    for (const k in n) {
      if (k === 'type' || k === 'loc') { out[k] = n[k]; continue; }
      out[k] = walk(n[k]);
    }
    return out;
  }
  return body.map(walk);
}

// Step 1: collect raw class declarations and pass through non-class
// top-level decls.
const rawClasses = {};        // name → ClassDeclaration node
const passthroughBody = [];
const desugaredBody = [];     // populated below per-class
for (const decl of program.body) {
  if (decl.type === 'ClassDeclaration') {
    rawClasses[decl.name] = decl;
  } else {
    passthroughBody.push(decl);
  }
}

// Step 2: topological sort — parent before child.
const classOrder = [];
const visited = new Set();
function visitClass(name, stack) {
  if (visited.has(name)) return;
  if (stack && stack.has(name)) {
    throw new Error(`parstype: cyclic class hierarchy involving ${name}`);
  }
  const cls = rawClasses[name];
  if (!cls) return;             // parent might not exist; that's an error caught later
  if (cls.parent) {
    if (!rawClasses[cls.parent]) {
      throw new Error(`parstype: class ${name} extends unknown class ${cls.parent}`);
    }
    const newStack = new Set(stack || []);
    newStack.add(name);
    visitClass(cls.parent, newStack);
  }
  visited.add(name);
  classOrder.push(name);
}
for (const name of Object.keys(rawClasses)) visitClass(name);

// resolvedClasses[name] = { fields: [...], methods: {name → MethodDecl}, ctor: MethodDecl }
// fields are accumulated through parent chain; methods are own definitions only.
// ctor is own; if absent, child uses parent's by inheritance (via super-chain inlining).
const resolvedClasses = {};

// Helper: rewrite a body with `this` → `self` AND `super.method(args)` →
// `ParentClass__method(self, args)`. Also: a SuperCall node is left as-is
// here (constructor handling does separate work).
function rewriteThisAndSuper(body, parentClassName) {
  function walk(n) {
    if (!n || typeof n !== 'object') return n;
    if (Array.isArray(n)) return n.map(walk);
    if (n.type === 'ThisExpression') {
      return { type: 'Identifier', name: 'self', loc: n.loc };
    }
    if (n.type === 'SuperMethodCall') {
      if (!parentClassName) {
        throw new Error(`parstype: super.${n.method} used in class with no parent (line ${n.loc?.line})`);
      }
      return {
        type: 'Call',
        callee: parentClassName + '__' + n.method,
        arguments: [
          { type: 'Identifier', name: 'self', loc: n.loc },
          ...n.arguments.map(walk),
        ],
        loc: n.loc,
      };
    }
    const out = {};
    for (const k in n) {
      if (k === 'type' || k === 'loc') { out[k] = n[k]; continue; }
      out[k] = walk(n[k]);
    }
    return out;
  }
  return body.map(walk);
}

// Helper: collect this.X = ... assignments in a body (already rewritten or
// not; we look for either ThisExpression or self-Identifier targets).
function collectThisFields(body, accum) {
  function walk(n) {
    if (!n || typeof n !== 'object') return;
    if (Array.isArray(n)) { for (const c of n) walk(c); return; }
    if (n.type === 'Assignment' &&
        n.target.type === 'MemberAccess' &&
        (n.target.object.type === 'ThisExpression' ||
         (n.target.object.type === 'Identifier' && n.target.object.name === 'self'))) {
      if (!accum.includes(n.target.property)) accum.push(n.target.property);
    }
    for (const k in n) {
      if (k === 'type' || k === 'loc') continue;
      walk(n[k]);
    }
  }
  for (const s of body) walk(s);
}

// Helper: inline a parent ctor's body at a SuperCall site. The parent's
// ctor params get bound to the SuperCall's arguments via `let` declarations.
// The parent's `this`-references have already been rewritten to `self`.
// Returns a list of statements to splice in.
function inlineParentCtor(parentName, args, supLoc) {
  const parentRes = resolvedClasses[parentName];
  if (!parentRes) {
    throw new Error(`parstype: super() called but parent ${parentName} not yet resolved`);
  }
  const parentCtor = parentRes.ctorDecl;        // the resolved ctor with this→self body
  if (!parentCtor) {
    throw new Error(`parstype: parent ${parentName} has no constructor`);
  }
  const out = [];
  // Bind args to renamed param locals to avoid name collisions: __sup_<param>.
  // Then the parent's body sees `__sup_<param>` everywhere we refer to a param.
  // To keep this simple, we just emit `let PARAM = ARG;` for each parent-ctor
  // param and rely on JS lexical-scoping illusion; but the desugared body
  // sits flat. Instead, we substitute the parent params with the args in
  // the inlined body.
  const subst = {};
  for (let i = 0; i < parentCtor.params.length; i++) {
    if (i < args.length) {
      subst[parentCtor.params[i].name] = args[i];
    }
  }
  function substWalk(n) {
    if (!n || typeof n !== 'object') return n;
    if (Array.isArray(n)) return n.map(substWalk);
    if (n.type === 'Identifier' && subst[n.name]) {
      // Replace the identifier with a deep clone of the substitution
      return JSON.parse(JSON.stringify(subst[n.name]));
    }
    const out = {};
    for (const k in n) {
      if (k === 'type' || k === 'loc') { out[k] = n[k]; continue; }
      out[k] = substWalk(n[k]);
    }
    return out;
  }
  // The parent's body, as resolved, is:
  //   [VarDecl self = {...}, ...stmts, Return self]
  // We want only the middle part — the `self.x = ...` initializations.
  // Skip the first stmt (self decl) and last stmt (return self).
  const parentBody = parentCtor.body;
  const innerStmts = parentBody.slice(1, parentBody.length - 1);
  for (const s of innerStmts) {
    out.push(substWalk(s));
  }
  return out;
}

// Helper: rewrite a constructor body to inline SuperCall(args) → parent
// init stmts. We walk top-level statements (super() must be a statement
// in the constructor in v0.8).
function inlineSuperCalls(body, parentName) {
  const out = [];
  for (const s of body) {
    if (s.type === 'ExpressionStatement' &&
        s.expression && s.expression.type === 'SuperCall') {
      if (!parentName) {
        throw new Error(`parstype: super() used in class with no parent (line ${s.loc?.line})`);
      }
      const args = s.expression.arguments;
      const inlined = inlineParentCtor(parentName, args, s.loc);
      for (const i of inlined) out.push(i);
    } else {
      out.push(s);
    }
  }
  return out;
}

// Step 3: process each class in order.
for (const name of classOrder) {
  const cls = rawClasses[name];
  const parentRes = cls.parent ? resolvedClasses[cls.parent] : null;

  // Inherited fields come first (preserves layout compatibility — parent
  // fields at the same offsets in child instances).
  const fields = parentRes ? [...parentRes.fields] : [];

  // Find own ctor (if any), own instance methods, own static methods.
  const ownCtor = cls.methods.find(m => m.name === 'constructor');
  const ownInstanceMethods = cls.methods.filter(m => m.name !== 'constructor' && !m.isStatic);
  const ownStaticMethods = cls.methods.filter(m => m.isStatic);

  // Add own fields from `this.X = ...` in own ctor.
  if (ownCtor) {
    const ownFields = [];
    collectThisFields(ownCtor.body, ownFields);
    for (const f of ownFields) {
      if (!fields.includes(f)) fields.push(f);
    }
  }

  // Instance methods: start with parent's resolved methods (forwarders),
  // override with own.
  const methods = parentRes ? Object.assign({}, parentRes.methods) : {};

  // Static fields: inherit parent's, then add own.
  // Each entry is { value: ASTNode } — the literal initializer.
  const staticFieldsResolved = parentRes ? Object.assign({}, parentRes.staticFields) : {};
  for (const sf of (cls.staticFields || [])) {
    staticFieldsResolved[sf.name] = { value: sf.value };
  }

  // Static methods: inherit parent's, override with own.
  // Stored as map: methodName → resolved FunctionDeclaration.
  const staticMethods = parentRes ? Object.assign({}, parentRes.staticMethods) : {};

  // Emit own instance methods.
  for (const m of ownInstanceMethods) {
    const fnName = name + '__' + m.name;
    const body = rewriteThisAndSuper(m.body, cls.parent);
    const params = [{ name: 'self' }, ...m.params.map(p => ({ name: p.name }))];
    const fnDecl = {
      type: 'FunctionDeclaration',
      name: fnName,
      params,
      body,
      jsdoc: null,
      loc: m.loc,
      _classMethod: { className: name, methodName: m.name, isCtor: false },
    };
    desugaredBody.push(fnDecl);
    methods[m.name] = fnDecl;
  }

  // Emit own static methods. No `self` param. No `this`/`super` rewrite
  // needed (static methods don't have a receiver).
  for (const m of ownStaticMethods) {
    const fnName = name + '__static__' + m.name;
    const params = m.params.map(p => ({ name: p.name }));
    const fnDecl = {
      type: 'FunctionDeclaration',
      name: fnName,
      params,
      body: m.body,
      jsdoc: null,
      loc: m.loc,
      _classMethod: { className: name, methodName: m.name, isCtor: false, isStatic: true },
    };
    desugaredBody.push(fnDecl);
    staticMethods[m.name] = fnDecl;
  }

  // Inherited instance methods: synthesize forwarders if child didn't override.
  if (parentRes) {
    for (const methodName of Object.keys(parentRes.methods)) {
      const own = ownInstanceMethods.find(m => m.name === methodName);
      if (own) continue;     // already emitted above (override)
      const parentMethod = parentRes.methods[methodName];
      const fwdName = name + '__' + methodName;
      const fwdDecl = {
        type: 'FunctionDeclaration',
        name: fwdName,
        params: parentMethod.params.map(p => ({ name: p.name })),
        body: [{
          type: 'Return',
          argument: {
            type: 'Call',
            callee: parentMethod.name,
            arguments: parentMethod.params.map(p => ({ type: 'Identifier', name: p.name, loc: cls.loc })),
            loc: cls.loc,
          },
          loc: cls.loc,
        }],
        jsdoc: null,
        loc: cls.loc,
        _classMethod: { className: name, methodName, isCtor: false, forwarder: true },
      };
      desugaredBody.push(fwdDecl);
      methods[methodName] = fwdDecl;
    }
    // Inherited static methods: synthesize forwarders too.
    for (const methodName of Object.keys(parentRes.staticMethods || {})) {
      const own = ownStaticMethods.find(m => m.name === methodName);
      if (own) continue;
      const parentStatic = parentRes.staticMethods[methodName];
      const fwdName = name + '__static__' + methodName;
      const fwdDecl = {
        type: 'FunctionDeclaration',
        name: fwdName,
        params: parentStatic.params.map(p => ({ name: p.name })),
        body: [{
          type: 'Return',
          argument: {
            type: 'Call',
            callee: parentStatic.name,
            arguments: parentStatic.params.map(p => ({ type: 'Identifier', name: p.name, loc: cls.loc })),
            loc: cls.loc,
          },
          loc: cls.loc,
        }],
        jsdoc: null,
        loc: cls.loc,
        _classMethod: { className: name, methodName, isCtor: false, isStatic: true, forwarder: true },
      };
      desugaredBody.push(fwdDecl);
      staticMethods[methodName] = fwdDecl;
    }
  }

  // Constructor: synthesize.
  let ctorDecl = null;
  if (ownCtor) {
    let body = rewriteThisAndSuper(ownCtor.body, cls.parent);
    // Inline super(args) calls
    body = inlineSuperCalls(body, cls.parent);
    // Prepend self alloc, append return self.
    const selfInit = {
      type: 'VarDeclaration',
      kind: 'let',
      name: 'self',
      init: {
        type: 'ObjectLiteral',
        properties: fields.map(fname => ({
          name: fname,
          value: { type: 'NumberLiteral', value: 0, kind: 'int', raw: '0', loc: ownCtor.loc },
          shorthand: false,
        })),
        loc: ownCtor.loc,
      },
      loc: ownCtor.loc,
    };
    const lastStmt = body[body.length - 1];
    const endsInReturn = lastStmt && lastStmt.type === 'Return';
    const fullBody = [selfInit, ...body];
    if (!endsInReturn) {
      fullBody.push({
        type: 'Return',
        argument: { type: 'Identifier', name: 'self', loc: ownCtor.loc },
        loc: ownCtor.loc,
      });
    }
    ctorDecl = {
      type: 'FunctionDeclaration',
      name: name + '__ctor',
      params: ownCtor.params.map(p => ({ name: p.name })),
      body: fullBody,
      jsdoc: null,
      loc: ownCtor.loc,
      _classMethod: { className: name, methodName: 'constructor', isCtor: true },
    };
    desugaredBody.push(ctorDecl);
  } else if (parentRes && parentRes.ctorDecl) {
    // No own ctor: inherit parent's ctor as a forwarder. Only viable if
    // parent has same param signature; otherwise child must override.
    // We synthesize a forwarder with the same params.
    const parentCtor = parentRes.ctorDecl;
    const fwdName = name + '__ctor';
    const fwdDecl = {
      type: 'FunctionDeclaration',
      name: fwdName,
      params: parentCtor.params.map(p => ({ name: p.name })),
      body: [{
        type: 'Return',
        argument: {
          type: 'Call',
          callee: parentCtor.name,
          arguments: parentCtor.params.map(p => ({ type: 'Identifier', name: p.name, loc: cls.loc })),
          loc: cls.loc,
        },
        loc: cls.loc,
      }],
      jsdoc: null,
      loc: cls.loc,
      _classMethod: { className: name, methodName: 'constructor', isCtor: true, forwarder: true },
    };
    desugaredBody.push(fwdDecl);
    ctorDecl = fwdDecl;
  }

  resolvedClasses[name] = {
    name,
    parent: cls.parent,
    fields,
    methods,
    ctorDecl,
    staticFields: staticFieldsResolved,
    staticMethods,
  };

  // Maintain compatibility with v0.7 classNames table for the
  // method-call dispatcher.
  classNames[name] = { ctor: ctorDecl, methods, staticFields: staticFieldsResolved, staticMethods };
}

// Step 4: now that all classes are resolved with their final field sets,
// compute each class's instance shape and set it as the `self` param's
// shape on every method. This avoids relying on evidence inference for
// `self`, which fails when methods only pass `self` to super-calls
// without accessing fields directly.
for (const name of classOrder) {
  const res = resolvedClasses[name];
  const shapeFields = res.fields.map(fname => ({ name: fname, type: 'i32' }));
  const shapeId = shapeFields.length > 0 ? internShape(shapeFields) : -1;
  res.shapeId = shapeId;
  classNameByShape[shapeId] = name;

  // Set self's shape on every method of this class.
  for (const methodName in res.methods) {
    const fn = res.methods[methodName];
    if (fn.params[0] && fn.params[0].name === 'self') {
      fn.params[0].tsType = 'obj';
      fn.params[0].shape = shapeId;
    }
  }

  // Also set the ctor's return shape now (so call sites of `new C()`
  // see the right shape from the start, not after iterative inference).
  if (res.ctorDecl) {
    res.ctorDecl.returns = 'obj';
    res.ctorDecl.returnShape = shapeId;
  }
}

program.body = [...passthroughBody, ...desugaredBody];

// ─── Function table ────────────────────────────────────────────────────────

const funcs = {};
for (const decl of program.body) {
  if (decl.type !== 'FunctionDeclaration') continue;
  funcs[decl.name] = decl;
  decl.returns = decl.returns || 'unknown';
  decl.returnShape = decl.returnShape == null ? -1 : decl.returnShape;
  for (const p of decl.params) {
    p.tsType = p.tsType || 'unknown';
  }
  decl.locals = [];
}

// ─── Pass 1: parse JSDoc hints ─────────────────────────────────────────────

function parseJSDocHints(decl) {
  if (!decl.jsdoc) return;
  const re = /@param\s*\{([^}]+)\}\s*([A-Za-z_$][A-Za-z0-9_$]*)/g;
  let m;
  while ((m = re.exec(decl.jsdoc))) {
    const hint = m[1].trim();
    const pname = m[2];
    const param = decl.params.find(p => p.name === pname);
    if (!param) continue;
    if (/\[\]$/.test(hint) || /^Array/.test(hint)) {
      param.tsType = 'arr';
    } else if (hint === 'string') {
      param.tsType = 'str';
    } else if (hint === 'number') {
      param.tsType = 'i32';
    } else if (hint === 'float') {
      param.tsType = 'f32';
    } else if (/^\{.*\}$/.test(hint)) {
      param.tsType = 'obj';
      const inner = hint.slice(1, -1);
      const fieldNames = [];
      for (const part of inner.split(',')) {
        const fm = /\b([A-Za-z_$][A-Za-z0-9_$]*)\s*:/.exec(part);
        if (fm) fieldNames.push(fm[1]);
      }
      if (fieldNames.length > 0) {
        param.shape = internShape(fieldNames.map(n => ({ name: n, type: 'i32' })));
      }
    }
  }
}

for (const fname in funcs) parseJSDocHints(funcs[fname]);

// ─── Pass 1.5: usage-based evidence for params ─────────────────────────────
// For each param, walk the function body and look at how it's USED.
// - Compared with a string literal (`p === "..."`, `p + "..."`) → str
// - Indexed (`p[i]`) WITH no .push/.pop and no field access other than
//   .length → likely str OR arr; ambiguous, defer to call site
// - Has .push or .pop method calls → arr
// - Has indexed assignment `p[i] = ...` → arr
// - Has field access `p.field` (other than .length, .push, .pop) → obj
//
// This is the same evidence the regex-soup monolith used, but now it
// runs against the AST, which is more accurate and doesn't trip on
// strings inside comments.

function evidenceForParam(fn, paramName) {
  let isStrong = null;       // 'str' | 'arr' | 'obj' once strong evidence found
  const objFields = new Set();
  let weakIdx = false;       // saw  param[i]  read
  let weakLen = false;       // saw  param.length

  function walk(node) {
    if (!node || typeof node !== 'object') return;
    if (Array.isArray(node)) { for (const c of node) walk(c); return; }

    if (node.type === 'BinaryOp') {
      const isStringOp = ['+','==','!=','===','!=='].includes(node.op);
      if (isStringOp) {
        const l = node.left, r = node.right;
        if ((l.type === 'Identifier' && l.name === paramName && r.type === 'StringLiteral') ||
            (r.type === 'Identifier' && r.name === paramName && l.type === 'StringLiteral')) {
          isStrong = isStrong || 'str';
        }
      }
    }

    if (node.type === 'MethodCall' &&
        node.object.type === 'Identifier' && node.object.name === paramName) {
      if (node.method === 'push' || node.method === 'pop' ||
          node.method === 'map' || node.method === 'filter' ||
          node.method === 'forEach' || node.method === 'reduce') {
        isStrong = isStrong || 'arr';
      }
    }

    if (node.type === 'Assignment' &&
        node.target.type === 'IndexAccess' &&
        node.target.object.type === 'Identifier' &&
        node.target.object.name === paramName) {
      isStrong = isStrong || 'arr';
    }

    if (node.type === 'IndexAccess' &&
        node.object.type === 'Identifier' && node.object.name === paramName) {
      weakIdx = true;
    }

    if (node.type === 'MemberAccess' &&
        node.object.type === 'Identifier' && node.object.name === paramName) {
      if (node.property === 'length') weakLen = true;
      else objFields.add(node.property);
    }

    for (const k in node) {
      if (k === 'type' || k === 'loc' || k === 'tsType' || k === 'shape') continue;
      walk(node[k]);
    }
  }

  for (const s of fn.body) walk(s);

  if (isStrong) return { type: isStrong };
  if (objFields.size > 0) {
    return {
      type: 'obj',
      shape: internShape([...objFields].map(n => ({ name: n, type: 'i32' }))),
    };
  }
  // Weak evidence (.length or [i] only, no other clues): default to str.
  // This matches v0.2 behavior. Real disambiguation comes from call sites
  // in the iterative pass below (a call with arr literal wins).
  if (weakIdx || weakLen) return { type: 'str' };
  return null;
}

for (const fname in funcs) {
  const fn = funcs[fname];
  for (const p of fn.params) {
    if (p.tsType !== 'unknown') continue;       // jsdoc-typed
    const ev = evidenceForParam(fn, p.name);
    if (ev) {
      p.tsType = ev.type;
      if (ev.shape != null) p.shape = ev.shape;
    }
  }
}

// ─── Pass 2: iterative inference ───────────────────────────────────────────
// Walk every function, build a per-function symbol table, infer expression
// types, propagate from RHS to LHS, from arguments to params, from return
// expressions to function return type. Repeat until nothing changes.

const MAX_ITERS = 16;

function unify(a, b) {
  // Combine two type guesses for the same value.
  if (a === b) return a;
  if (a === 'unknown' || a == null) return b;
  if (b === 'unknown' || b == null) return a;
  // i32/f32 widen toward f32 (matches js2nb's coerce rule)
  if ((a === 'i32' && b === 'f32') || (a === 'f32' && b === 'i32')) return 'f32';
  // Real conflict — keep first (we'll surface inconsistency separately if needed)
  return a;
}

function symtab(fn) {
  // Per-function: name → { tsType, shape? } including params.
  const t = {};
  for (const p of fn.params) {
    t[p.name] = { tsType: p.tsType, shape: p.shape };
  }
  return t;
}

function inferFunction(fn, changedRef) {
  // Persist the per-function symbol table across iterations.
  // First time: seed from params. Subsequent times: locals carry over,
  // and params may have been refined by call-site propagation — but we
  // never DOWNGRADE a sym entry to a less-specific type just because the
  // raw param hasn't been refined yet (that would re-introduce churn).
  if (!fn._sym) {
    fn._sym = {};
    for (const p of fn.params) {
      fn._sym[p.name] = { tsType: p.tsType, shape: p.shape };
    }
  } else {
    for (const p of fn.params) {
      const cur = fn._sym[p.name];
      // Only update if the param has been refined to something MORE specific.
      const wasUnknown = !cur || cur.tsType === 'unknown';
      const paramKnown = p.tsType && p.tsType !== 'unknown';
      if (wasUnknown && paramKnown) {
        fn._sym[p.name] = { tsType: p.tsType, shape: p.shape };
      }
      // Also push: if the sym has a more-specific type than the raw param
      // (because the function body refined it), copy that back to the param.
      if (cur && cur.tsType !== 'unknown' && p.tsType === 'unknown') {
        p.tsType = cur.tsType;
        if (cur.shape != null) p.shape = cur.shape;
      }
    }
  }
  const sym = fn._sym;

  function setSym(name, type, shape) {
    const cur = sym[name];
    if (!cur) {
      sym[name] = { tsType: type, shape };
      changedRef.changed = true;
      return;
    }
    const merged = unify(cur.tsType, type);
    const newShape = shape !== undefined ? shape : cur.shape;
    if (merged !== cur.tsType || newShape !== cur.shape) {
      sym[name] = { tsType: merged, shape: newShape };
      changedRef.changed = true;
    }
  }

  function getSym(name) {
    return sym[name] || { tsType: 'unknown' };
  }

  // Walk an expression and return its inferred type.
  // Side effects: may set sym entries.
  function exprType(node) {
    if (!node) return 'unknown';
    switch (node.type) {
      case 'NumberLiteral':
        node.tsType = node.kind === 'float' ? 'f32' : 'i32';
        return node.tsType;
      case 'StringLiteral':
        node.tsType = 'str';
        return 'str';
      case 'RegexLiteral':
        // A regex is a 2-slot value: (pattern_len, pattern_addr), same
        // shape as 'str' but typed as 'regex' so methods dispatch right.
        node.tsType = 'regex';
        return 'regex';
      case 'BoolLiteral':
      case 'NullLiteral':
      case 'UndefinedLiteral':
        node.tsType = 'i32';
        return 'i32';
      case 'Identifier':
        node.tsType = getSym(node.name).tsType;
        node.shape = getSym(node.name).shape;
        return node.tsType;
      case 'UnaryOp': {
        const t = exprType(node.operand);
        // ! returns i32; -, +, ~ preserve numeric type
        if (node.op === '!' || node.op === '~') node.tsType = 'i32';
        else node.tsType = t === 'f32' ? 'f32' : 'i32';
        return node.tsType;
      }
      case 'BinaryOp': {
        const lt = exprType(node.left);
        const rt = exprType(node.right);
        const cmp = ['==','!=','===','!==','<','<=','>','>='].includes(node.op);
        const bitwise = ['&','|','^','<<','>>','>>>'].includes(node.op);
        if (cmp) { node.tsType = 'i32'; return 'i32'; }
        if (bitwise) { node.tsType = 'i32'; return 'i32'; }
        // + on two strings is concat; otherwise numeric
        if (node.op === '+' && lt === 'str' && rt === 'str') {
          node.tsType = 'str';
          return 'str';
        }
        if (lt === 'f32' || rt === 'f32') node.tsType = 'f32';
        else node.tsType = 'i32';
        return node.tsType;
      }
      case 'InstanceOf': {
        // Compile-time class identity: walk shape → className → parent
        // chain and compare to the target class. Non-obj values are
        // never instances of any class. Result is constant 0 or 1.
        const vt = exprType(node.value);
        // node.className is an Identifier AST node
        const targetName = node.className && node.className.name;
        if (!targetName || !resolvedClasses[targetName]) {
          // Not a known class — always false
          node._foldValue = 0;
          node.tsType = 'i32';
          return 'i32';
        }
        if (vt !== 'obj') {
          node._foldValue = 0;
          node.tsType = 'i32';
          return 'i32';
        }
        const sh = node.value.shape;
        const valClass = (sh != null && sh >= 0) ? classNameByShape[sh] : null;
        if (!valClass || !resolvedClasses[valClass]) {
          // Plain object literal (no class) — never an instance
          node._foldValue = 0;
          node.tsType = 'i32';
          return 'i32';
        }
        // Walk parent chain from valClass up
        let cur = valClass;
        let isInstance = 0;
        while (cur) {
          if (cur === targetName) { isInstance = 1; break; }
          cur = resolvedClasses[cur] && resolvedClasses[cur].parent;
        }
        node._foldValue = isInstance;
        node.tsType = 'i32';
        return 'i32';
      }
      case 'LogicalOp': {
        // && and || preserve the type of their operands but for
        // simplicity we widen to i32 (booleans).
        exprType(node.left);
        exprType(node.right);
        node.tsType = 'i32';
        return 'i32';
      }
      case 'Ternary': {
        exprType(node.test);
        const tt = exprType(node.then);
        const et = exprType(node.else);
        node.tsType = unify(tt, et);
        return node.tsType;
      }
      case 'NewExpression': {
        // `new C(args)` — calls C__ctor; result has C's instance shape.
        const ctorName = node.className + '__ctor';
        const callee = funcs[ctorName];
        for (let i = 0; i < node.arguments.length; i++) {
          const argT = exprType(node.arguments[i]);
          if (callee && callee.params[i]) {
            const cur = callee.params[i].tsType;
            const merged = unify(cur, argT);
            if (merged !== cur) {
              callee.params[i].tsType = merged;
              changedRef.changed = true;
            }
          }
        }
        if (callee) {
          node.tsType = 'obj';
          node.shape = callee.returnShape;
          node._callee = ctorName;       // pars2nb uses this
          // Record shape → className so MethodCall on instances can find
          // the right method function. Only when ctor returnShape is known.
          if (callee.returnShape != null && callee.returnShape >= 0) {
            classNameByShape[callee.returnShape] = node.className;
          }
        } else {
          node.tsType = 'unknown';
        }
        return node.tsType;
      }
      case 'Call': {
        const callee = funcs[node.callee];
        for (let i = 0; i < node.arguments.length; i++) {
          const argT = exprType(node.arguments[i]);
          const argShape = node.arguments[i].shape;
          if (callee && callee.params[i]) {
            // Don't push-type into the self param of a class method;
            // its shape was locked at desugar time to the class's
            // instance shape. Push-typing here would clobber it with
            // a derived-class shape and confuse the layout.
            const isClassMethodSelf =
              callee._classMethod && i === 0 &&
              !callee._classMethod.isCtor &&
              callee.params[i].name === 'self';
            if (isClassMethodSelf) {
              // skip
            } else {
              // Propagate arg type → param type (push-typing)
              const cur = callee.params[i].tsType;
              const merged = unify(cur, argT);
              if (merged !== cur) {
                callee.params[i].tsType = merged;
                changedRef.changed = true;
              }
              // Propagate shape if obj
              if (argT === 'obj' && argShape != null && argShape >= 0 &&
                  callee.params[i].shape !== argShape) {
                callee.params[i].shape = argShape;
                changedRef.changed = true;
              }
            }
          }
        }
        if (callee) {
          node.tsType = callee.returns === 'unknown' ? 'unknown' : callee.returns;
          if (callee.returns === 'obj') node.shape = callee.returnShape;
        } else {
          // Unknown callee — leave as i32 (the default for substrate calls).
          node.tsType = 'i32';
        }
        return node.tsType;
      }
      case 'MethodCall': {
        // Namespace static methods first (object hasn't been evaluated yet
        // because String/Number/Math/<ClassName> aren't real values).
        if (node.object.type === 'Identifier') {
          const ns = node.object.name;
          if (ns === 'String' && node.method === 'fromCharCode') {
            for (const a of node.arguments) exprType(a);
            node.tsType = 'str';
            return 'str';
          }
          if (ns === 'Number' && (node.method === 'parseInt' || node.method === 'parseFloat')) {
            for (const a of node.arguments) exprType(a);
            node.tsType = node.method === 'parseFloat' ? 'f32' : 'i32';
            return node.tsType;
          }
          if (ns === 'JSON' && node.method === 'parse') {
            for (const a of node.arguments) exprType(a);
            node.tsType = 'json';
            return 'json';
          }
          // Class static method:  ClassName.static_method(args)
          if (classNames[ns] && classNames[ns].staticMethods &&
              classNames[ns].staticMethods[node.method]) {
            const fnDecl = classNames[ns].staticMethods[node.method];
            for (let i = 0; i < node.arguments.length; i++) {
              const argT = exprType(node.arguments[i]);
              if (fnDecl.params[i]) {
                const cur = fnDecl.params[i].tsType;
                const merged = unify(cur, argT);
                if (merged !== cur) {
                  fnDecl.params[i].tsType = merged;
                  changedRef.changed = true;
                }
              }
            }
            node._staticCall = fnDecl.name;
            node.tsType = fnDecl.returns === 'unknown' ? 'unknown' : fnDecl.returns;
            if (fnDecl.returns === 'obj') node.shape = fnDecl.returnShape;
            return node.tsType;
          }
        }
        const objT = exprType(node.object);
        // Special-case HOF methods on arrays: refine arrow param types
        // BEFORE typing the arrow body, so the body sees correct param types.
        if (objT === 'arr' &&
            ['map', 'filter', 'forEach', 'reduce'].includes(node.method)) {
          const arrow = node.arguments[0];
          if (arrow && arrow.type === 'ArrowFunction') {
            // Mark as inlined-HOF-arg so we don't hoist it as a closure.
            arrow._isInlinedHOFArg = true;
            // map/filter/forEach: arrow gets (element)
            // reduce: arrow gets (acc, element)
            if (node.method === 'reduce') {
              if (arrow.params[0]) arrow.params[0].tsType = 'i32';
              if (arrow.params[1]) arrow.params[1].tsType = 'i32';
            } else {
              if (arrow.params[0]) arrow.params[0].tsType = 'i32';
            }
          }
          for (const a of node.arguments) exprType(a);
          if (node.method === 'map' || node.method === 'filter')  { node.tsType = 'arr'; program.usesArray = true; return 'arr'; }
          if (node.method === 'forEach')                           { node.tsType = 'i32'; return 'i32'; }
          if (node.method === 'reduce')                            { node.tsType = 'i32'; return 'i32'; }
        }
        for (const a of node.arguments) exprType(a);
        if (objT === 'arr') {
          if (node.method === 'push')     { node.tsType = 'i32'; return 'i32'; }
          if (node.method === 'pop')      { node.tsType = 'i32'; return 'i32'; }
          if (node.method === 'indexOf')  { node.tsType = 'i32'; return 'i32'; }
          if (node.method === 'includes') { node.tsType = 'i32'; return 'i32'; }
          if (node.method === 'slice')    { node.tsType = 'arr'; return 'arr'; }
          if (node.method === 'concat')   { node.tsType = 'arr'; return 'arr'; }
          if (node.method === 'reverse')  { node.tsType = 'arr'; return 'arr'; }
          if (node.method === 'sort')     { node.tsType = 'arr'; return 'arr'; }
        }
        if (objT === 'str') {
          if (node.method === 'slice')        { node.tsType = 'str'; return 'str'; }
          if (node.method === 'toString')     { node.tsType = 'str'; return 'str'; }
          if (node.method === 'charCodeAt')   { node.tsType = 'i32'; return 'i32'; }
          if (node.method === 'startsWith')   { node.tsType = 'i32'; return 'i32'; }
          if (node.method === 'endsWith')     { node.tsType = 'i32'; return 'i32'; }
          if (node.method === 'includes')     { node.tsType = 'i32'; return 'i32'; }
          if (node.method === 'indexOf')      { node.tsType = 'i32'; return 'i32'; }
          if (node.method === 'repeat')       { node.tsType = 'str'; return 'str'; }
          if (node.method === 'toUpperCase')  { node.tsType = 'str'; return 'str'; }
          if (node.method === 'toLowerCase')  { node.tsType = 'str'; return 'str'; }
          if (node.method === 'trim')         { node.tsType = 'str'; return 'str'; }
        }
        if (objT === 'i32' || objT === 'f32') {
          if (node.method === 'toString') { node.tsType = 'str'; return 'str'; }
        }
        if (objT === 'json') {
          // json type methods: intValue/strValue/boolValue/typeOf
          if (node.method === 'intValue')  { node.tsType = 'i32'; return 'i32'; }
          if (node.method === 'strValue')  { node.tsType = 'str'; return 'str'; }
          if (node.method === 'boolValue') { node.tsType = 'i32'; return 'i32'; }
          if (node.method === 'typeOf')    { node.tsType = 'i32'; return 'i32'; }
        }
        if (objT === 'regex') {
          // r.test(s) — does s match the regex?
          if (node.method === 'test') {
            for (const a of node.arguments) exprType(a);
            node.tsType = 'i32';
            return 'i32';
          }
          // r.exec(s) — first match offset, -1 if none
          if (node.method === 'exec') {
            for (const a of node.arguments) exprType(a);
            node.tsType = 'i32';
            return 'i32';
          }
        }
        if (objT === 'str') {
          // String-side regex methods: s.match(r), s.search(r)
          if (node.method === 'match' && node.arguments[0] && node.arguments[0].tsType === 'regex') {
            for (const a of node.arguments) exprType(a);
            node.tsType = 'i32';      // returns matched-length (0 if no match)
            return 'i32';
          }
          if (node.method === 'search') {
            for (const a of node.arguments) exprType(a);
            node.tsType = 'i32';      // returns offset or -1
            return 'i32';
          }
        }
        if (objT === 'obj') {
          // Could be a class instance method call. Look up the class
          // by the receiver's shape, find the method.
          const sh = node.object.shape;
          const className = classNameByShape[sh];
          if (className && classNames[className] && classNames[className].methods[node.method]) {
            const methodFn = classNames[className].methods[node.method];
            // Push-type the call args (skipping the implicit self at index 0)
            for (let i = 0; i < node.arguments.length; i++) {
              const argT = exprType(node.arguments[i]);
              const param = methodFn.params[i + 1];     // +1 for self
              if (param) {
                const cur = param.tsType;
                const merged = unify(cur, argT);
                if (merged !== cur) {
                  param.tsType = merged;
                  changedRef.changed = true;
                }
              }
            }
            // Push self's shape to the method's first param
            if (methodFn.params[0]) {
              if (methodFn.params[0].tsType !== 'obj') {
                methodFn.params[0].tsType = 'obj';
                methodFn.params[0].shape = sh;
                changedRef.changed = true;
              }
            }
            node._userMethod = methodFn.name;
            node._receiverShape = sh;
            node.tsType = methodFn.returns === 'unknown' ? 'unknown' : methodFn.returns;
            if (methodFn.returns === 'obj') node.shape = methodFn.returnShape;
            return node.tsType;
          }
        }
        node.tsType = 'i32';
        return 'i32';
      }
      case 'MemberAccess': {
        // Class static field access: ClassName.FIELD
        if (node.object.type === 'Identifier') {
          const ns = node.object.name;
          if (classNames[ns] && classNames[ns].staticFields &&
              classNames[ns].staticFields[node.property]) {
            const sf = classNames[ns].staticFields[node.property];
            const t = exprType(sf.value);
            node._staticField = { className: ns, fieldName: node.property };
            // For NumberLiteral / BoolLiteral / StringLiteral initializers,
            // stash the literal value directly so pars2nb can emit it without
            // re-walking the program-level class table.
            if (sf.value.type === 'NumberLiteral') {
              node._staticValue = sf.value.value;
            } else if (sf.value.type === 'BoolLiteral') {
              node._staticValue = sf.value.value ? 1 : 0;
            } else if (sf.value.type === 'StringLiteral') {
              node._staticValue = sf.value.value;
            }
            // Other initializers (expressions) are not supported in v0.9.
            node.tsType = t;
            return t;
          }
        }
        const objT = exprType(node.object);
        if (objT === 'str' && node.property === 'length') {
          node.tsType = 'i32';
          return 'i32';
        }
        if (objT === 'arr' && node.property === 'length') {
          node.tsType = 'i32';
          return 'i32';
        }
        if (objT === 'dict' && node.property === 'length') {
          node.tsType = 'i32';
          return 'i32';
        }
        if (objT === 'json') {
          // json field access: j.length → json_arr_len → i32
          //                    j.<anything-else> → json_obj_field → json
          if (node.property === 'length') {
            node.tsType = 'i32';
            return 'i32';
          }
          node.tsType = 'json';
          return 'json';
        }
        if (objT === 'obj') {
          const sh = node.object.shape;
          // Field access on an obj where the shape doesn't yet have this
          // field — synthesize/extend the shape with an i32 field.
          // (Real type-checking would be stricter; v0.4 inference adds
          //  fields lazily as they're referenced.)
          if (sh == null || sh < 0) {
            node.tsType = 'unknown';
            return 'unknown';
          }
          let fieldT = shapeFieldType(sh, node.property);
          if (!fieldT) {
            // Add the field as i32 to the shape — extend by re-interning
            // a new shape that includes this field.
            const oldShape = shapes[sh];
            const newFields = [...oldShape.fields, { name: node.property, type: 'i32' }];
            const newId = internShape(newFields.map(f => ({ name: f.name, type: f.type })));
            // Replace the object's shape going forward — only if the
            // identifier-typed source allows it.
            if (node.object.type === 'Identifier') {
              const cur = sym[node.object.name];
              if (cur && cur.shape === sh) {
                cur.shape = newId;
                changedRef.changed = true;
              }
            }
            node.object.shape = newId;
            fieldT = 'i32';
          }
          node.tsType = fieldT;
          return fieldT;
        }
        node.tsType = 'unknown';
        return 'unknown';
      }
      case 'IndexAccess': {
        const objT = exprType(node.object);
        exprType(node.index);
        // str[i] → i32 byte; arr[i] → i32 element; dict[k] → i32 value;
        // json[k] → json (token index, further drillable)
        if (objT === 'json') {
          node.tsType = 'json';
          return 'json';
        }
        node.tsType = 'i32';
        return 'i32';
      }
      case 'PreUpdate':
      case 'PostUpdate': {
        const t = exprType(node.target);
        node.tsType = t;
        return t;
      }
      case 'AssignmentExpr': {
        const lt = exprType(node.target);
        const rt = exprType(node.value);
        const merged = unify(lt, rt);
        // propagate to lvalue if it's an identifier
        if (node.target.type === 'Identifier') {
          setSym(node.target.name, merged, node.value.shape);
        }
        node.tsType = merged;
        return merged;
      }
      case 'ObjectLiteral': {
        // Collect field types from the literal.
        const fields = node.properties.map(p => {
          const t = exprType(p.value);
          // Field types: i32, f32, str (2 slots), arr (handle), obj (handle).
          let ft = 'i32';
          if (t === 'str') ft = 'str';
          else if (t === 'f32') ft = 'f32';
          else if (t === 'arr') ft = 'arr';
          else if (t === 'obj') ft = 'obj';
          const out = { name: p.name, type: ft };
          // Carry nested obj shape too, so accessors can decode further
          if (t === 'obj' && p.value.shape != null) out.shape = p.value.shape;
          return out;
        });
        const sid = internShape(fields);
        node.tsType = 'obj';
        node.shape = sid;
        program.usesAlloc = true;
        return 'obj';
      }
      case 'ArrayLiteral': {
        for (const e of node.elements) exprType(e);
        node.tsType = 'arr';
        program.usesArray = true;
        return 'arr';
      }
      case 'DictLiteral': {
        // Type each entry's key and value. For now keys must be i32
        // (integer-keyed dicts) — string-keyed dicts come later when
        // we have a string-hash bridge.
        for (const e of node.entries) {
          const kt = exprType(e.key);
          if (kt !== 'i32' && kt !== 'str') {
            throw new Error(`parstype: dict key must be i32 or str at line ${(node.loc&&node.loc.line)||'?'}`);
          }
          exprType(e.value);
        }
        node.tsType = 'dict';
        program.usesDict = true;
        return 'dict';
      }
      case 'ArrowFunction': {
        // The arrow expression itself has type 'fn'. We type-check its
        // body in a child scope that inherits the enclosing sym table,
        // and we record captures (free variables read from the outer
        // scope). Body types are stored on the arrow node so pars2nb
        // can emit the body inline at call sites that know how to.
        //
        // For now (v0.6 step 1) we only support arrows used as the
        // immediate argument to a built-in HOF (.map/.filter/.reduce/
        // .forEach). We still type-check the body so errors surface
        // here rather than during emit.
        const childSym = Object.assign({}, sym);
        const paramTypes = [];
        for (const p of node.params) {
          // Default param types to 'i32' for v0.6; HOF call sites refine.
          if (!p.tsType || p.tsType === 'unknown') p.tsType = 'i32';
          childSym[p.name] = { tsType: p.tsType, shape: p.shape };
          paramTypes.push(p.tsType);
        }
        // Walk the body with childSym overriding parent. Captures are
        // discovered by name lookup falling through to parent sym.
        const captures = new Set();
        node._captures = captures;     // populated below

        // Mini-walker: track which identifiers we read that aren't params
        // and aren't declared inside the arrow.
        const localNames = new Set(node.params.map(p => p.name));
        function findCaptures(n) {
          if (!n || typeof n !== 'object') return;
          if (Array.isArray(n)) { for (const c of n) findCaptures(c); return; }
          if (n.type === 'Identifier') {
            const name = n.name;
            if (!localNames.has(name) && (sym[name] || funcs[name])) {
              if (!funcs[name]) {     // function refs aren't captures
                captures.add(name);
              }
            }
          }
          if (n.type === 'VarDeclaration') {
            localNames.add(n.name);
          }
          for (const k in n) {
            if (k === 'type' || k === 'loc' || k === 'tsType' || k === 'shape') continue;
            findCaptures(n[k]);
          }
        }
        for (const s of node.body) findCaptures(s);

        // Type the body with the child sym
        const savedSym = sym;
        // We can't easily swap the closure's `sym` here, so we run a
        // mini exprType on body using a one-off symbol table. Cheapest
        // way: temporarily replace `sym` for the duration. We use a
        // trick: assign the symbol entries directly on the persisted
        // sym table for the arrow's params, then walk, then restore.
        const savedParamEntries = {};
        for (const p of node.params) {
          savedParamEntries[p.name] = sym[p.name];
          sym[p.name] = { tsType: p.tsType, shape: p.shape };
        }
        let returnType = 'unknown';
        function walkBodyForReturn(s) {
          if (!s) return;
          switch (s.type) {
            case 'Return':
              if (s.argument) {
                const t = exprType(s.argument);
                returnType = unify(returnType, t);
              } else {
                returnType = unify(returnType, 'void');
              }
              return;
            case 'Block':
              for (const c of s.body) walkBodyForReturn(c);
              return;
            case 'If':
              exprType(s.test);
              walkBodyForReturn(s.then);
              if (s.else) walkBodyForReturn(s.else);
              return;
            case 'While':
            case 'For':
              if (s.init) walkBodyForReturn(s.init);
              if (s.test) exprType(s.test);
              if (s.update) exprType(s.update);
              walkBodyForReturn(s.body);
              return;
            case 'VarDeclaration':
              if (s.init) exprType(s.init);
              return;
            case 'ExpressionStatement':
              exprType(s.expression);
              return;
            case 'Assignment':
              exprType(s.value);
              exprType(s.target);
              return;
            default:
              return;
          }
        }
        for (const s of node.body) walkBodyForReturn(s);
        if (returnType === 'unknown') returnType = 'i32';

        // Restore the param entries to whatever they were in the parent
        // scope (in case the parent had a same-named local).
        for (const p of node.params) {
          if (savedParamEntries[p.name] !== undefined) {
            sym[p.name] = savedParamEntries[p.name];
          } else {
            delete sym[p.name];
          }
        }

        node.tsType = 'fn';
        node.paramTypes = paramTypes;
        node.returns = returnType;
        node._captureList = [...captures];
        return 'fn';
      }
    }
    return 'unknown';
  }

  function walkStmt(stmt) {
    if (!stmt) return;
    switch (stmt.type) {
      case 'VarDeclaration':
        if (stmt.init) {
          const t = exprType(stmt.init);
          setSym(stmt.name, t, stmt.init.shape);
          stmt.tsType = sym[stmt.name].tsType;
          stmt.shape = sym[stmt.name].shape;
        } else {
          // No init: leave unknown for now; the next assignment will fix it.
          if (!sym[stmt.name]) sym[stmt.name] = { tsType: 'unknown' };
        }
        break;
      case 'ExpressionStatement':
        exprType(stmt.expression);
        break;
      case 'Assignment': {
        const valT = exprType(stmt.value);
        const tgtT = exprType(stmt.target);
        const merged = unify(tgtT, valT);
        if (stmt.target.type === 'Identifier') {
          setSym(stmt.target.name, merged, stmt.value.shape);
        }
        // Member/index targets don't change a local's type.
        break;
      }
      case 'If':
        exprType(stmt.test);
        walkStmt(stmt.then);
        if (stmt.else) walkStmt(stmt.else);
        break;
      case 'While':
        exprType(stmt.test);
        walkStmt(stmt.body);
        break;
      case 'For':
        if (stmt.init) walkStmt(stmt.init);
        if (stmt.test) exprType(stmt.test);
        if (stmt.update) exprType(stmt.update);
        walkStmt(stmt.body);
        break;
      case 'Block':
        for (const s of stmt.body) walkStmt(s);
        break;
      case 'Return': {
        if (stmt.argument) {
          const t = exprType(stmt.argument);
          const merged = unify(fn.returns, t);
          if (merged !== fn.returns) {
            fn.returns = merged;
            changedRef.changed = true;
          }
          if (t === 'obj' && stmt.argument.shape != null && fn.returnShape !== stmt.argument.shape) {
            fn.returnShape = stmt.argument.shape;
            changedRef.changed = true;
          }
        } else {
          if (fn.returns === 'unknown') {
            fn.returns = 'void';
            changedRef.changed = true;
          }
        }
        break;
      }
      case 'Break':
      case 'Continue':
      case 'EmptyStatement':
        break;
    }
  }

  for (const s of fn.body) walkStmt(s);
}

const ref = { changed: true };
let iters = 0;
while (ref.changed && iters < MAX_ITERS) {
  ref.changed = false;
  iters++;
  for (const fname in funcs) inferFunction(funcs[fname], ref);
}

// Final default + emit prep
for (const fname in funcs) {
  const fn = funcs[fname];
  if (fn.returns === 'unknown') fn.returns = 'void';
  for (const p of fn.params) {
    if (p.tsType === 'unknown') p.tsType = 'i32';
  }
  // Hoist locals from the persisted per-function sym table.
  fn.locals = [];
  if (fn._sym) {
    for (const name in fn._sym) {
      if (fn.params.find(p => p.name === name)) continue;
      const e = fn._sym[name];
      fn.locals.push({
        name,
        tsType: e.tsType === 'unknown' ? 'i32' : e.tsType,
        shape: e.shape != null ? e.shape : -1,
      });
    }
  }
  delete fn._sym;
}

// ─── Closure marking pass ──────────────────────────────────────────────────
// Walk the whole program and mark each ArrowFunction:
//   - _escapes  = true unless it has _isInlinedHOFArg (set above for arrows
//                 used as direct args to .map/.filter/.reduce/.forEach)
//   - _hoistId  = unique integer name for the hoisted top-level function
// Also annotate the parent program with closures: [] containing each
// escaping arrow's body and capture list, so pars2nb can emit them as
// top-level functions.
program.closures = [];
let closureCounter = 0;
function markArrows(n, enclosingFn) {
  if (!n || typeof n !== 'object') return;
  if (Array.isArray(n)) { for (const c of n) markArrows(c, enclosingFn); return; }
  if (n.type === 'ArrowFunction') {
    if (!n._isInlinedHOFArg) {
      n._escapes = true;
      n._hoistId = closureCounter++;
      n._hoistName = '__closure_' + n._hoistId;
      program.closures.push(n);
    }
  }
  for (const k in n) {
    if (k === 'type' || k === 'loc' || k === 'tsType' || k === 'shape' ||
        k === '_captures' || k === '_captureList') continue;
    markArrows(n[k], enclosingFn);
  }
}
for (const decl of program.body) {
  if (decl.type === 'FunctionDeclaration') markArrows(decl, decl);
  else if (decl.type === 'ClassDeclaration') {
    for (const m of decl.methods) markArrows(m, m);
  }
}

// ─── Emit ──────────────────────────────────────────────────────────────────

program.shapes = shapes.map(s => ({
  id: s.id,
  fields: s.fields,
  totalSize: s.totalSize,
}));
program.usesAlloc = !!program.usesAlloc;
program.usesArray = !!program.usesArray;
program.typeIters = iters;

process.stdout.write(JSON.stringify(program, null, 2) + '\n');
