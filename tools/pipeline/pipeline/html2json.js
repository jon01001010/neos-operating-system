#!/usr/bin/env node
/* html2json.js — HTML → JSON via parse5.
 *
 * Reads HTML from stdin or a file argument, parses with parse5 (the
 * reference HTML5 parser used by jsdom and most JS tooling), and emits
 * a clean JSON tree of our shape:
 *
 *   element:  { type: "element", tag, attrs: {k:v}, children: [...], _meta: {line, lang} }
 *   text:     { type: "text", value }
 *   comment:  { type: "comment", value }
 *   doctype:  { type: "doctype", name }
 *
 * parse5 emits a richer tree with circular parentNode refs, namespace
 * info, source locations, and so on. We strip all of that and keep the
 * minimum the rest of the pipeline cares about. Result is round-trip-
 * able with json2html.js.
 *
 * Usage:
 *   node html2json.js < page.html > page.json
 *   node html2json.js page.html > page.json
 */
const fs = require('fs');
const parse5 = require('parse5');

const src = process.argv[2]
  ? fs.readFileSync(process.argv[2], 'utf8')
  : fs.readFileSync(0, 'utf8');

const isFragment = !/^\s*<!DOCTYPE/i.test(src) && !/^\s*<html/i.test(src);
const tree = isFragment
  ? parse5.parseFragment(src, { sourceCodeLocationInfo: true })
  : parse5.parse(src, { sourceCodeLocationInfo: true });

function convert(node) {
  const loc = node.sourceCodeLocation;
  const meta = loc ? { line: loc.startLine, lang: 'html' } : { lang: 'html' };

  if (node.nodeName === '#document' || node.nodeName === '#document-fragment') {
    return {
      type: 'document',
      children: (node.childNodes || []).map(convert),
      _meta: meta,
    };
  }
  if (node.nodeName === '#text') {
    return { type: 'text', value: node.value, _meta: meta };
  }
  if (node.nodeName === '#comment') {
    return { type: 'comment', value: node.data, _meta: meta };
  }
  if (node.nodeName === '#documentType') {
    return { type: 'doctype', name: node.name, _meta: meta };
  }
  /* Element */
  const attrs = {};
  for (const a of node.attrs || []) {
    attrs[a.name] = a.value;
  }
  return {
    type: 'element',
    tag: node.tagName,
    attrs,
    children: (node.childNodes || []).map(convert),
    _meta: meta,
  };
}

const out = convert(tree);
process.stdout.write(JSON.stringify(out, null, 2) + '\n');
