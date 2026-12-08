#!/usr/bin/env node
/* json2css.js — JSON (our css shape) → CSS string.
 *
 * Round-trip companion to css2json.js.
 */
const fs = require('fs');

function indent(n) { return '  '.repeat(n); }

function emit(node, depth, out) {
  if (node.type === 'stylesheet') {
    for (const r of node.rules || []) emit(r, depth, out);
    return;
  }
  if (node.type === 'rule') {
    out.push(indent(depth) + node.selectors.join(', ') + ' {\n');
    for (const d of node.declarations || []) emit(d, depth + 1, out);
    for (const n of node.nested || []) emit(n, depth + 1, out);
    out.push(indent(depth) + '}\n');
    return;
  }
  if (node.type === 'atrule') {
    if (node.rules && node.rules.length > 0) {
      out.push(indent(depth) + '@' + node.name + ' ' + node.params + ' {\n');
      for (const r of node.rules) emit(r, depth + 1, out);
      out.push(indent(depth) + '}\n');
    } else {
      out.push(indent(depth) + '@' + node.name + ' ' + node.params + ';\n');
    }
    return;
  }
  if (node.type === 'declaration') {
    out.push(indent(depth) + node.prop + ': ' + node.value
            + (node.important ? ' !important' : '') + ';\n');
    return;
  }
  if (node.type === 'comment') {
    out.push(indent(depth) + '/*' + node.value + '*/\n');
    return;
  }
}

const src = process.argv[2]
  ? fs.readFileSync(process.argv[2], 'utf8')
  : fs.readFileSync(0, 'utf8');
const tree = JSON.parse(src);
const out = [];
emit(tree, 0, out);
process.stdout.write(out.join(''));
