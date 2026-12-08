#!/usr/bin/env node
/* css2pars.js — CSS → .pars JSON AST.
 *
 * Reads CSS, parses with postcss (via css2json's tree shape), and emits
 * a .pars Program whose body is a sequence of FunctionDeclarations:
 *
 *   For each CSS rule `.foo { prop: val; ... }`:
 *     - One getter per declaration: `foo_<prop>() → i32`
 *     - One render function: `foo_render(x, y)`
 *
 * The .pars output flows through parstype → pars2nb exactly like JS or
 * Python. The resulting .nb declares its host_draw_* externs and loads
 * on NEos as a UI-theme module.
 *
 * v1.0 supports:
 *   - Class selectors (.foo) and ID selectors (#foo)
 *   - Properties: background, background-color, color, width, height,
 *     padding, margin, border-radius, font-size, font-weight, text-align
 *   - Color values: #rgb, #rrggbb, named colors (a small set)
 *   - Length values: px (interpreted as i32 pixel count)
 *
 * v1.0 does NOT support yet:
 *   - Multi-selector rules (`.foo, .bar`) — first selector wins for now
 *   - Descendant combinators (`.card h1`) — treated as one name
 *   - @media, @keyframes (ignored)
 *   - Pseudo-classes (:hover, :active)
 *   - Flex/grid layout
 *
 * Usage:
 *   node css2pars.js style.css > style.pars.json
 *   cat style.css | node css2pars.js > style.pars.json
 */
const fs = require('fs');
const postcss = require('postcss');

const src = process.argv[2] && !process.argv[2].startsWith('-')
  ? fs.readFileSync(process.argv[2], 'utf8')
  : fs.readFileSync(0, 'utf8');
const sourcePath = process.argv[2] || '<stdin>';

const root = postcss.parse(src);

/* ─── Helpers ──────────────────────────────────────────────────────── */

const NAMED_COLORS = {
  black:   0x000000, white:   0xffffff, red:     0xff0000,
  green:   0x008000, blue:    0x0000ff, yellow:  0xffff00,
  cyan:    0x00ffff, magenta: 0xff00ff, gray:    0x808080,
  silver:  0xc0c0c0, maroon:  0x800000, olive:   0x808000,
  lime:    0x00ff00, aqua:    0x00ffff, teal:    0x008080,
  navy:    0x000080, fuchsia: 0xff00ff, purple:  0x800080,
  orange:  0xffa500, transparent: 0,
};

function parseColor(s) {
  s = s.trim().toLowerCase();
  if (NAMED_COLORS.hasOwnProperty(s)) return NAMED_COLORS[s] | 0;
  /* #rgb shorthand */
  let m = /^#([0-9a-f])([0-9a-f])([0-9a-f])$/.exec(s);
  if (m) {
    const r = parseInt(m[1] + m[1], 16);
    const g = parseInt(m[2] + m[2], 16);
    const b = parseInt(m[3] + m[3], 16);
    return ((r << 16) | (g << 8) | b) | 0;
  }
  /* #rrggbb */
  m = /^#([0-9a-f]{2})([0-9a-f]{2})([0-9a-f]{2})$/.exec(s);
  if (m) {
    const r = parseInt(m[1], 16);
    const g = parseInt(m[2], 16);
    const b = parseInt(m[3], 16);
    return ((r << 16) | (g << 8) | b) | 0;
  }
  /* rgb(r,g,b) */
  m = /^rgb\s*\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)$/.exec(s);
  if (m) {
    return ((parseInt(m[1]) << 16) | (parseInt(m[2]) << 8) | parseInt(m[3])) | 0;
  }
  return null;
}

function parseLength(s) {
  s = s.trim();
  /* "16px" or "16" — return integer pixel count */
  let m = /^(-?\d+)(?:px)?$/.exec(s);
  if (m) return parseInt(m[1], 10);
  return null;
}

function parsePaddingOrMargin(s) {
  /* "16px" → [16,16,16,16]
   * "8px 16px" → [8,16,8,16]
   * "0 0 12px" → [0,0,12,0]
   * "1px 2px 3px 4px" → [1,2,3,4]   (top, right, bottom, left)
   */
  const parts = s.trim().split(/\s+/).map(parseLength);
  if (parts.some(p => p === null)) return null;
  if (parts.length === 1) return [parts[0], parts[0], parts[0], parts[0]];
  if (parts.length === 2) return [parts[0], parts[1], parts[0], parts[1]];
  if (parts.length === 3) return [parts[0], parts[1], parts[2], parts[1]];
  if (parts.length === 4) return parts;
  return null;
}

function selectorBase(sel) {
  /* Strip leading . or # and trailing combinator junk. For "foo h1" keep
   * just "foo". For ".card, .row" only first selector handled here
   * (caller pre-splits). */
  sel = sel.trim();
  if (sel.startsWith('.') || sel.startsWith('#')) sel = sel.slice(1);
  /* take just the first identifier component */
  const m = /^[A-Za-z_][A-Za-z0-9_-]*/.exec(sel);
  return m ? m[0].replace(/-/g, '_') : null;
}

function loc(node) {
  if (node && node.source && node.source.start) {
    return { line: node.source.start.line, col: node.source.start.column };
  }
  return undefined;
}

/* ─── Build .pars Program from postcss tree ───────────────────────── */

const body = [];
let usesDraw = false;

for (const rule of root.nodes) {
  if (rule.type !== 'rule') continue;          /* skip atrules/comments for now */

  /* Pick the first selector and derive a base name */
  const firstSel = rule.selector.split(',')[0].trim();
  const base = selectorBase(firstSel);
  if (!base) continue;

  /* Collect declarations into a property bag, parsing each value */
  const props = {};
  for (const d of rule.nodes) {
    if (d.type !== 'decl') continue;
    const k = d.prop.toLowerCase();
    const v = d.value.trim();
    props[k] = v;
  }

  /* Emit a getter function for each well-known property. Values are
   * resolved to integers at compile time so the .nb is pure data. */
  function emitGetter(funcName, value) {
    body.push({
      type: 'FunctionDeclaration',
      name: funcName,
      params: [],
      body: [{
        type: 'Return',
        argument: {
          type: 'NumberLiteral',
          value: value,
          kind: 'int',
          raw: String(value),
          loc: loc(rule),
        },
        loc: loc(rule),
      }],
      locals: [],
      returns: undefined,
      jsdoc: null,
      loc: loc(rule),
    });
  }

  /* width / height */
  if (props.width  !== undefined) {
    const v = parseLength(props.width);
    if (v !== null) emitGetter(base + '_width', v);
  }
  if (props.height !== undefined) {
    const v = parseLength(props.height);
    if (v !== null) emitGetter(base + '_height', v);
  }

  /* Colors */
  const bgCandidate = props['background-color'] || props.background;
  if (bgCandidate !== undefined) {
    const v = parseColor(bgCandidate);
    if (v !== null) emitGetter(base + '_bg', v);
  }
  if (props.color !== undefined) {
    const v = parseColor(props.color);
    if (v !== null) emitGetter(base + '_color', v);
  }
  if (props['border-color'] !== undefined) {
    const v = parseColor(props['border-color']);
    if (v !== null) emitGetter(base + '_border_color', v);
  }

  /* Border */
  if (props['border-width'] !== undefined) {
    const v = parseLength(props['border-width']);
    if (v !== null) emitGetter(base + '_border_width', v);
  }
  if (props['border-radius'] !== undefined) {
    const v = parseLength(props['border-radius']);
    if (v !== null) emitGetter(base + '_radius', v);
  }

  /* Padding & margin */
  if (props.padding !== undefined) {
    const p = parsePaddingOrMargin(props.padding);
    if (p) {
      emitGetter(base + '_padding_top', p[0]);
      emitGetter(base + '_padding_right', p[1]);
      emitGetter(base + '_padding_bottom', p[2]);
      emitGetter(base + '_padding_left', p[3]);
    }
  }
  if (props.margin !== undefined) {
    const p = parsePaddingOrMargin(props.margin);
    if (p) {
      emitGetter(base + '_margin_top', p[0]);
      emitGetter(base + '_margin_right', p[1]);
      emitGetter(base + '_margin_bottom', p[2]);
      emitGetter(base + '_margin_left', p[3]);
    }
  }

  /* Font */
  if (props['font-size'] !== undefined) {
    const v = parseLength(props['font-size']);
    if (v !== null) emitGetter(base + '_font_size', v);
  }
  if (props['font-weight'] !== undefined) {
    const v = parseInt(props['font-weight'], 10);
    if (!isNaN(v)) emitGetter(base + '_font_weight', v);
  }

  /* Render function — emits the draw calls for this rule at (x, y).
   * For v1.0: clears fill to bg color, draws a rect at (x, y, w, h).
   * If width/height aren't set, the caller supplies them. */
  const hasW = props.width !== undefined;
  const hasH = props.height !== undefined;
  const hasBg = bgCandidate !== undefined && parseColor(bgCandidate) !== null;
  if (hasBg) {
    usesDraw = true;
    const bgVal = parseColor(bgCandidate);
    const r = (bgVal >> 16) & 0xff;
    const g = (bgVal >> 8) & 0xff;
    const b = bgVal & 0xff;
    const wVal = hasW ? parseLength(props.width)  : null;
    const hVal = hasH ? parseLength(props.height) : null;

    /* render fn: takes (x, y[, w, h] if not set in CSS) */
    const params = [
      { name: 'x', tsType: 'i32', shape: -1 },
      { name: 'y', tsType: 'i32', shape: -1 },
    ];
    if (!hasW) params.push({ name: 'w', tsType: 'i32', shape: -1 });
    if (!hasH) params.push({ name: 'h', tsType: 'i32', shape: -1 });

    const stmts = [];

    /* host_draw_fill(r, g, b) */
    stmts.push({
      type: 'ExpressionStatement',
      expression: {
        type: 'Call', callee: 'host_draw_fill',
        arguments: [
          { type: 'NumberLiteral', value: r, kind: 'int', raw: String(r), loc: loc(rule) },
          { type: 'NumberLiteral', value: g, kind: 'int', raw: String(g), loc: loc(rule) },
          { type: 'NumberLiteral', value: b, kind: 'int', raw: String(b), loc: loc(rule) },
        ],
        loc: loc(rule),
      },
      loc: loc(rule),
    });

    /* host_draw_rect(x, y, w, h) */
    const wExpr = hasW
      ? { type: 'NumberLiteral', value: wVal, kind: 'int', raw: String(wVal), loc: loc(rule) }
      : { type: 'Identifier', name: 'w', loc: loc(rule) };
    const hExpr = hasH
      ? { type: 'NumberLiteral', value: hVal, kind: 'int', raw: String(hVal), loc: loc(rule) }
      : { type: 'Identifier', name: 'h', loc: loc(rule) };
    stmts.push({
      type: 'ExpressionStatement',
      expression: {
        type: 'Call', callee: 'host_draw_rect',
        arguments: [
          { type: 'Identifier', name: 'x', loc: loc(rule) },
          { type: 'Identifier', name: 'y', loc: loc(rule) },
          wExpr, hExpr,
        ],
        loc: loc(rule),
      },
      loc: loc(rule),
    });

    body.push({
      type: 'FunctionDeclaration',
      name: base + '_render',
      params,
      body: stmts,
      locals: [],
      returns: 'void',
      jsdoc: null,
      loc: loc(rule),
    });
  }
}

const program = {
  type: 'Program',
  source: sourcePath,
  body,
};

process.stdout.write(JSON.stringify(program, null, 2) + '\n');
