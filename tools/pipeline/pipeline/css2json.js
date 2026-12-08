#!/usr/bin/env node
/* css2json.js — CSS → JSON via postcss.
 *
 * Reads CSS from stdin or a file argument, parses with postcss (the
 * tool the entire web build ecosystem uses), and emits a clean JSON
 * tree:
 *
 *   stylesheet: { type:"stylesheet", rules:[...], _meta:{lang:"css"} }
 *   rule:       { type:"rule", selectors:[...], declarations:[...], _meta:{line} }
 *   atrule:     { type:"atrule", name, params, rules:[...], _meta:{line} }
 *   decl:       { type:"declaration", prop, value, important, _meta:{line} }
 *   comment:    { type:"comment", value, _meta:{line} }
 *
 * Selectors are split on top-level commas (postcss keeps them in one
 * .selector string) so each is its own array entry.
 *
 * Usage:
 *   node css2json.js < style.css > style.json
 *   node css2json.js style.css > style.json
 */
const fs = require('fs');
const postcss = require('postcss');

const src = process.argv[2]
  ? fs.readFileSync(process.argv[2], 'utf8')
  : fs.readFileSync(0, 'utf8');

const root = postcss.parse(src);

function splitSelectors(s) {
  /* Split on commas not inside parens or brackets */
  const out = [];
  let depth = 0, buf = '';
  for (let i = 0; i < s.length; i++) {
    const c = s[i];
    if (c === '(' || c === '[') depth++;
    else if (c === ')' || c === ']') depth--;
    else if (c === ',' && depth === 0) { out.push(buf.trim()); buf = ''; continue; }
    buf += c;
  }
  if (buf.trim()) out.push(buf.trim());
  return out;
}

function convert(node) {
  const loc = node.source && node.source.start;
  const meta = loc ? { line: loc.line, lang: 'css' } : { lang: 'css' };
  if (node.type === 'root') {
    return {
      type: 'stylesheet',
      rules: (node.nodes || []).map(convert),
      _meta: meta,
    };
  }
  if (node.type === 'rule') {
    const decls = [];
    const nested = [];
    for (const child of node.nodes || []) {
      if (child.type === 'decl') decls.push(convert(child));
      else nested.push(convert(child));
    }
    return {
      type: 'rule',
      selectors: splitSelectors(node.selector),
      declarations: decls,
      nested,         // for nested rules / at-rules inside this rule
      _meta: meta,
    };
  }
  if (node.type === 'atrule') {
    return {
      type: 'atrule',
      name: node.name,
      params: node.params,
      rules: (node.nodes || []).map(convert),
      _meta: meta,
    };
  }
  if (node.type === 'decl') {
    return {
      type: 'declaration',
      prop: node.prop,
      value: node.value,
      important: !!node.important,
      _meta: meta,
    };
  }
  if (node.type === 'comment') {
    return { type: 'comment', value: node.text, _meta: meta };
  }
  return { type: 'unknown', raw: node.toString(), _meta: meta };
}

const out = convert(root);
process.stdout.write(JSON.stringify(out, null, 2) + '\n');
