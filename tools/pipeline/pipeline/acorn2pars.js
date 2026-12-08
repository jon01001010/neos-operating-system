#!/usr/bin/env node
/* acorn2pars.js — JavaScript → .pars JSON AST via acorn.
 *
 * Drop-in replacement for js2pars.js. Where js2pars was ~1500 lines of
 * hand-written tokenizer + parser, this is ~300 lines of tree-walker
 * that consumes acorn's ESTree output and emits our own .pars shape.
 *
 * Acorn handles full ES2022+. We don't yet lower every modern construct
 * in pars2nb (template literals, destructuring, spread, async, etc.)
 * but acorn will accept them — the lowering work is incremental and
 * separate from the parser work.
 *
 * Usage:
 *   node acorn2pars.js file.js > file.pars.json
 *   cat file.js | node acorn2pars.js > file.pars.json
 *
 * Architecture: ESTree is well-documented. Each ESTree node maps to one
 * of our .pars nodes. Cases below are roughly in alphabetical order of
 * ESTree type name. Source location is preserved as { line, col } so
 * Cas9 metadata in emitted .nb survives.
 *
 * Pars node types this walker emits:
 *   Program, FunctionDeclaration, ClassDeclaration, MethodDeclaration,
 *   VarDeclaration, ExpressionStatement, Block, If, For, While, Return,
 *   Break, Continue,
 *   NumberLiteral, StringLiteral, RegexLiteral, BoolLiteral, NullLiteral,
 *   Identifier, BinaryOp, LogicalOp, UnaryOp, Assignment, AssignmentExpr,
 *   Ternary, Call, MethodCall, NewExpression, MemberAccess, IndexAccess,
 *   ArrayLiteral, ObjectLiteral, ArrowFunction, ThisExpression,
 *   SuperCall, SuperMethodCall
 */
const fs = require('fs');
const acorn = require('acorn');

const src = process.argv[2]
  ? fs.readFileSync(process.argv[2], 'utf8')
  : fs.readFileSync(0, 'utf8');

const sourcePath = process.argv[2] || '<stdin>';

/* Collect block comments (specifically JSDoc-style ones). Acorn fires
 * onComment in source order; we record each by end-offset so we can
 * later attach the immediately-preceding /** ... *\/ block to a
 * FunctionDeclaration or ClassDeclaration. */
const comments = [];
const ast = acorn.parse(src, {
  ecmaVersion: 2022,
  sourceType: 'script',
  locations: true,
  allowReturnOutsideFunction: false,
  onComment: (block, text, start, end) => {
    if (block && text.startsWith('*')) {
      /* JSDoc — keep raw text (without surrounding /** *\/). */
      comments.push({ text: '/*' + text + '*/', start, end });
    }
  },
});

/* Given a node's start offset, find the JSDoc block whose end is just
 * before this node start (allowing only whitespace between). */
function findJSDocBefore(nodeStart) {
  let best = null;
  for (const c of comments) {
    if (c.end <= nodeStart) {
      const between = src.slice(c.end, nodeStart);
      if (/^\s*$/.test(between)) best = c;
    }
  }
  return best ? best.text : null;
}

function loc(n) {
  if (!n || !n.loc || !n.loc.start) return undefined;
  return { line: n.loc.start.line, col: n.loc.start.column + 1 };
}

/* Walk an ESTree node and return our .pars-shape JSON. */
function walk(node) {
  if (!node) return null;
  switch (node.type) {
    case 'Program':
      return {
        type: 'Program',
        source: sourcePath,
        body: node.body.map(walk),
      };

    case 'FunctionDeclaration': {
      return {
        type: 'FunctionDeclaration',
        name: node.id.name,
        params: node.params.map(p => ({
          name: p.name,
          tsType: undefined,
          shape: -1,
        })),
        body: walkFunctionBody(node.body),
        locals: [],
        returns: undefined,
        jsdoc: findJSDocBefore(node.start),
        loc: loc(node),
      };
    }

    case 'FunctionExpression': {
      /* Used inside class methods, see ClassDeclaration handling */
      return {
        type: 'FunctionExpression',
        params: node.params.map(p => ({ name: p.name, tsType: undefined, shape: -1 })),
        body: walkFunctionBody(node.body),
        loc: loc(node),
      };
    }

    case 'ClassDeclaration': {
      const methods = [];
      const staticFields = [];
      for (const m of node.body.body) {
        if (m.type === 'MethodDefinition') {
          methods.push({
            type: 'MethodDeclaration',
            name: m.key.name,
            isStatic: !!m.static,
            params: m.value.params.map(p => ({ name: p.name, tsType: undefined, shape: -1 })),
            body: walkFunctionBody(m.value.body),
            locals: [],
            returns: undefined,
            loc: loc(m),
          });
        } else if (m.type === 'PropertyDefinition' && m.static) {
          staticFields.push({
            name: m.key.name,
            value: m.value ? walk(m.value) : null,
            loc: loc(m),
          });
        }
      }
      return {
        type: 'ClassDeclaration',
        name: node.id.name,
        parent: node.superClass ? node.superClass.name : null,
        methods,
        staticFields,
        jsdoc: findJSDocBefore(node.start),
        loc: loc(node),
      };
    }

    case 'VariableDeclaration': {
      /* ESTree allows multiple declarators in one statement; we split. */
      const decls = node.declarations.map(d => ({
        type: 'VarDeclaration',
        kind: node.kind,
        name: d.id.name,
        init: d.init ? walk(d.init) : null,
        loc: loc(d),
      }));
      if (decls.length === 1) return decls[0];
      return { type: 'Block', body: decls, loc: loc(node) };
    }

    case 'ExpressionStatement': {
      /* Special case: assignment expressions become Assignment statements,
       * matching our hand-rolled parser's shape. */
      if (node.expression.type === 'AssignmentExpression') {
        return {
          type: 'Assignment',
          target: walk(node.expression.left),
          op: node.expression.operator,
          value: walk(node.expression.right),
          loc: loc(node),
        };
      }
      return {
        type: 'ExpressionStatement',
        expression: walk(node.expression),
        loc: loc(node),
      };
    }

    case 'BlockStatement': {
      return { type: 'Block', body: node.body.map(walk), loc: loc(node) };
    }

    case 'IfStatement': {
      return {
        type: 'If',
        test: walk(node.test),
        then: walk(node.consequent),
        else: node.alternate ? walk(node.alternate) : null,
        loc: loc(node),
      };
    }

    case 'ForStatement': {
      return {
        type: 'For',
        init: node.init ? walk(node.init) : null,
        test: node.test ? walk(node.test) : null,
        update: node.update ? walk(node.update) : null,
        body: walk(node.body),
        loc: loc(node),
      };
    }

    case 'ForOfStatement': {
      /* Desugar `for (let x of seq) BODY` → counted loop.
       * Same shape that js2pars.js produces. */
      const ln = (node.loc && node.loc.start.line) || 0;
      const idxName = '__forof_i_' + ln;
      const seqName = '__forof_seq_' + ln;
      const startLoc = loc(node);
      const declarator = node.left.declarations[0];
      const elemName = declarator.id.name;
      const kw = node.left.kind;
      const seq = walk(node.right);
      const bodyWalked = walk(node.body);
      const seqDecl = {
        type: 'VarDeclaration', kind: 'let', name: seqName, init: seq, loc: startLoc,
      };
      const idxInit = {
        type: 'VarDeclaration', kind: 'let', name: idxName,
        init: { type: 'NumberLiteral', value: 0, kind: 'int', raw: '0', loc: startLoc },
        loc: startLoc,
      };
      const idxId = { type: 'Identifier', name: idxName, loc: startLoc };
      const seqId = { type: 'Identifier', name: seqName, loc: startLoc };
      const test = {
        type: 'BinaryOp', op: '<', left: idxId,
        right: { type: 'MemberAccess', object: seqId, property: 'length', loc: startLoc },
        loc: startLoc,
      };
      const update = {
        type: 'AssignmentExpr', target: idxId, op: '+=',
        value: { type: 'NumberLiteral', value: 1, kind: 'int', raw: '1', loc: startLoc },
        loc: startLoc,
      };
      const elemDecl = {
        type: 'VarDeclaration', kind: kw, name: elemName,
        init: { type: 'IndexAccess', object: seqId, index: idxId, loc: startLoc },
        loc: startLoc,
      };
      let bodyStmts;
      if (bodyWalked.type === 'Block') bodyStmts = [elemDecl, ...bodyWalked.body];
      else bodyStmts = [elemDecl, bodyWalked];
      const newBody = { type: 'Block', body: bodyStmts, loc: startLoc };
      const forNode = {
        type: 'For', init: idxInit, test, update, body: newBody, loc: startLoc,
      };
      return { type: 'Block', body: [seqDecl, forNode], loc: startLoc };
    }

    case 'WhileStatement': {
      return {
        type: 'While',
        test: walk(node.test),
        body: walk(node.body),
        loc: loc(node),
      };
    }

    case 'ReturnStatement': {
      return {
        type: 'Return',
        argument: node.argument ? walk(node.argument) : null,
        loc: loc(node),
      };
    }

    case 'BreakStatement':
      return { type: 'Break', loc: loc(node) };

    case 'ContinueStatement':
      return { type: 'Continue', loc: loc(node) };

    case 'Literal': {
      if (node.value === null) return { type: 'NullLiteral', loc: loc(node) };
      if (typeof node.value === 'boolean') {
        return { type: 'BoolLiteral', value: node.value, loc: loc(node) };
      }
      if (typeof node.value === 'number') {
        const isFloat = node.raw.includes('.') || /[eE]/.test(node.raw);
        return {
          type: 'NumberLiteral',
          value: node.value,
          kind: isFloat ? 'float' : 'int',
          raw: node.raw,
          loc: loc(node),
        };
      }
      if (typeof node.value === 'string') {
        return { type: 'StringLiteral', value: node.value, loc: loc(node) };
      }
      if (node.regex) {
        return {
          type: 'RegexLiteral',
          pattern: node.regex.pattern,
          flags: node.regex.flags,
          loc: loc(node),
        };
      }
      throw new Error('acorn2pars: unhandled Literal: ' + JSON.stringify(node));
    }

    case 'Identifier':
      return { type: 'Identifier', name: node.name, loc: loc(node) };

    case 'ThisExpression':
      return { type: 'ThisExpression', loc: loc(node) };

    case 'Super':
      return { type: 'Super', loc: loc(node) };

    case 'BinaryExpression': {
      if (node.operator === 'instanceof') {
        return {
          type: 'InstanceOf',
          value: walk(node.left),
          className: walk(node.right),
          loc: loc(node),
        };
      }
      return {
        type: 'BinaryOp',
        op: node.operator,
        left: walk(node.left),
        right: walk(node.right),
        loc: loc(node),
      };
    }

    case 'LogicalExpression': {
      return {
        type: 'LogicalOp',
        op: node.operator,        /* && || ?? */
        left: walk(node.left),
        right: walk(node.right),
        loc: loc(node),
      };
    }

    case 'UnaryExpression': {
      return {
        type: 'UnaryOp',
        op: node.operator,
        operand: walk(node.argument),
        prefix: node.prefix,
        loc: loc(node),
      };
    }

    case 'UpdateExpression': {
      /* ++x, x++. Treated as a BinaryOp with += to match js2pars. */
      return {
        type: 'AssignmentExpr',
        target: walk(node.argument),
        op: node.operator === '++' ? '+=' : '-=',
        value: { type: 'NumberLiteral', value: 1, kind: 'int', raw: '1', loc: loc(node) },
        loc: loc(node),
      };
    }

    case 'AssignmentExpression': {
      return {
        type: 'AssignmentExpr',
        target: walk(node.left),
        op: node.operator,
        value: walk(node.right),
        loc: loc(node),
      };
    }

    case 'ConditionalExpression': {
      return {
        type: 'Ternary',
        test: walk(node.test),
        then: walk(node.consequent),
        else: walk(node.alternate),
        loc: loc(node),
      };
    }

    case 'CallExpression': {
      /* Distinguish bare call from method call by callee shape. */
      if (node.callee.type === 'MemberExpression') {
        const obj = walk(node.callee.object);
        const method = node.callee.property.name;
        if (node.callee.object.type === 'Super') {
          return {
            type: 'SuperMethodCall',
            method,
            arguments: node.arguments.map(walk),
            loc: loc(node),
          };
        }
        return {
          type: 'MethodCall',
          object: obj,
          method,
          arguments: node.arguments.map(walk),
          loc: loc(node),
        };
      }
      if (node.callee.type === 'Super') {
        return {
          type: 'SuperCall',
          arguments: node.arguments.map(walk),
          loc: loc(node),
        };
      }
      return {
        type: 'Call',
        callee: node.callee.name,
        arguments: node.arguments.map(walk),
        loc: loc(node),
      };
    }

    case 'NewExpression': {
      return {
        type: 'NewExpression',
        className: node.callee.name,
        arguments: node.arguments.map(walk),
        loc: loc(node),
      };
    }

    case 'MemberExpression': {
      if (node.computed) {
        return {
          type: 'IndexAccess',
          object: walk(node.object),
          index: walk(node.property),
          loc: loc(node),
        };
      }
      return {
        type: 'MemberAccess',
        object: walk(node.object),
        property: node.property.name,
        loc: loc(node),
      };
    }

    case 'ArrayExpression': {
      return {
        type: 'ArrayLiteral',
        elements: node.elements.map(walk),
        loc: loc(node),
      };
    }

    case 'ObjectExpression': {
      const properties = [];
      for (const p of node.properties) {
        properties.push({
          name: p.key.name || p.key.value,
          value: walk(p.value),
          shorthand: p.shorthand || false,
        });
      }
      return {
        type: 'ObjectLiteral',
        properties,
        loc: loc(node),
      };
    }

    case 'ArrowFunctionExpression': {
      /* ESTree's body is either an Expression (for `(x) => x+1`) or a
       * BlockStatement (for `(x) => { return x+1; }`). Our pars shape
       * expects body to be an array of statements. */
      const params = node.params.map(p => ({
        name: p.name,
        tsType: undefined,
        shape: -1,
      }));
      let body;
      if (node.body.type === 'BlockStatement') {
        body = walkFunctionBody(node.body);
      } else {
        /* Implicit return — wrap the expression in a Return. */
        body = [{
          type: 'Return',
          argument: walk(node.body),
          loc: loc(node.body),
        }];
      }
      return {
        type: 'ArrowFunction',
        params,
        body,
        loc: loc(node),
      };
    }

    case 'TemplateLiteral': {
      /* For now lower template literals to string concatenations:
       *   `hello ${name}` → "hello " + name
       * Works for simple cases; tagged templates not supported. */
      const parts = [];
      for (let i = 0; i < node.quasis.length; i++) {
        const q = node.quasis[i];
        if (q.value.cooked) {
          parts.push({ type: 'StringLiteral', value: q.value.cooked, loc: loc(q) });
        }
        if (i < node.expressions.length) {
          parts.push(walk(node.expressions[i]));
        }
      }
      /* Fold to a + chain. */
      if (parts.length === 0) {
        return { type: 'StringLiteral', value: '', loc: loc(node) };
      }
      let acc = parts[0];
      for (let i = 1; i < parts.length; i++) {
        acc = { type: 'BinaryOp', op: '+', left: acc, right: parts[i], loc: loc(node) };
      }
      return acc;
    }

    default:
      throw new Error('acorn2pars: unhandled ESTree node: ' + node.type);
  }
}

/* Walk a BlockStatement's body and return its statement array — used
 * by FunctionDeclaration/ArrowFunction/MethodDeclaration where the
 * outer 'Block' wrapper isn't wanted in our shape. */
function walkFunctionBody(blockNode) {
  return blockNode.body.map(walk);
}

const out = walk(ast);
process.stdout.write(JSON.stringify(out, null, 2) + '\n');
