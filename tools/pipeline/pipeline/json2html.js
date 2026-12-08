#!/usr/bin/env node
/* json2html.js — JSON (our html shape) → HTML string.
 *
 * Round-trip companion to html2json.js. The output should re-parse to
 * the same JSON tree, modulo whitespace normalization that parse5
 * applies.
 *
 * Self-closing tags emit as `<tag />` to keep them tag-soup-safe but
 * also valid in both HTML and XHTML readers. Void elements (img, br,
 * input, etc) emit unclosed.
 */
const fs = require('fs');

const VOID_ELEMENTS = new Set([
  'area','base','br','col','embed','hr','img','input','link','meta',
  'param','source','track','wbr',
]);

function escapeText(s) {
  return String(s)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;');
}

function escapeAttr(s) {
  return String(s)
    .replace(/&/g, '&amp;')
    .replace(/"/g, '&quot;');
}

function emit(node, out) {
  if (node.type === 'document') {
    for (const c of node.children || []) emit(c, out);
    return;
  }
  if (node.type === 'text') {
    out.push(escapeText(node.value));
    return;
  }
  if (node.type === 'comment') {
    out.push('<!--' + node.value + '-->');
    return;
  }
  if (node.type === 'doctype') {
    out.push('<!DOCTYPE ' + node.name + '>');
    return;
  }
  if (node.type === 'element') {
    out.push('<' + node.tag);
    for (const k of Object.keys(node.attrs || {})) {
      const v = node.attrs[k];
      if (v === '' || v === true) out.push(' ' + k);
      else out.push(' ' + k + '="' + escapeAttr(v) + '"');
    }
    if (VOID_ELEMENTS.has(node.tag.toLowerCase())) {
      out.push('>');
      return;
    }
    out.push('>');
    for (const c of node.children || []) emit(c, out);
    out.push('</' + node.tag + '>');
    return;
  }
}

const src = process.argv[2]
  ? fs.readFileSync(process.argv[2], 'utf8')
  : fs.readFileSync(0, 'utf8');
const tree = JSON.parse(src);
const out = [];
emit(tree, out);
process.stdout.write(out.join(''));
