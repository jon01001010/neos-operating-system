// wasm_wrap.js v2 — produce a wasm-form .nb file that preserves extern declarations

'use strict';
const fs = require('fs');

const MANIFEST_KEYS = new Set([
  'name', 'version', 'category', 'description',
  'public', 'requires', 'host', 'memory',
  'init', 'tick',
  'app-type', 'app-size', 'app-icon', 'app-shortcut',
  'cap',
  'theme-default',
  'set_pos', 'set_size',
]);

function extractManifestLines(nbSrc) {
  const lines = nbSrc.split('\n');
  const out = [];
  for (const line of lines) {
    const trim = line.trim();
    if (trim.startsWith('// ===')) break;
    if (trim !== '' && !trim.startsWith('//')) break;
    if (trim === '') continue;

    const externMatch = /^\/\/\s*(extern\s.+)$/.exec(trim);
    if (externMatch) {
      out.push({ kind: 'extern', text: externMatch[1] });
      continue;
    }
    const kvMatch = /^\/\/\s*([\w-]+)\s*:\s*(.*)$/.exec(trim);
    if (kvMatch) {
      const key = kvMatch[1];
      const value = kvMatch[2].trim();
      if (MANIFEST_KEYS.has(key)) {
        out.push({ kind: 'kv', key, value });
      }
    }
  }
  return out;
}

function hexEncode(bytes, perLine = 32) {
  const out = [];
  for (let i = 0; i < bytes.length; i += perLine) {
    const chunk = [];
    for (let j = i; j < Math.min(i + perLine, bytes.length); j++) {
      chunk.push(bytes[j].toString(16).padStart(2, '0'));
    }
    out.push(chunk.join(' '));
  }
  return out.join('\n');
}

function crc32(bytes) {
  let crc = 0xFFFFFFFF >>> 0;
  for (let i = 0; i < bytes.length; i++) {
    crc = (crc ^ bytes[i]) >>> 0;
    for (let j = 0; j < 8; j++) {
      crc = ((crc >>> 1) ^ (0xEDB88320 & -(crc & 1))) >>> 0;
    }
  }
  return (crc ^ 0xFFFFFFFF) >>> 0;
}

function wrapToNbWasm(nbSrc, wasmBytes) {
  const items = extractManifestLines(nbSrc);
  const filtered = items.filter(it => !(it.kind === 'kv' && it.key === 'code'));

  const out = [];
  let codeInserted = false;
  for (const it of filtered) {
    if (it.kind === 'kv') {
      out.push(it.value.length ? `// ${it.key}: ${it.value}` : `// ${it.key}:`);
      if (it.key === 'version' && !codeInserted) {
        out.push('// code: wasm');
        codeInserted = true;
      }
    } else if (it.kind === 'extern') {
      out.push(`// ${it.text}`);
    }
  }
  if (!codeInserted) {
    out.push('// code: wasm');
  }

  out.push('');
  out.push('// === code ===');
  out.push(hexEncode(wasmBytes));
  out.push('// === end ===');
  out.push('');
  out.push('// === cas10 ===');
  const crc = crc32(new Uint8Array(0));
  out.push(`// crc: ${crc.toString(16).padStart(8, '0')}`);
  return out.join('\n') + '\n';
}

if (require.main === module) {
  const argv = process.argv.slice(2);
  if (argv.length !== 3) {
    console.error('usage: wasm_wrap.js <input.nb> <input.wasm> <output.nb>');
    process.exit(1);
  }
  const [inNb, inWasm, outNb] = argv;
  const nbSrc = fs.readFileSync(inNb, 'utf8');
  const wasmBytes = fs.readFileSync(inWasm);
  const result = wrapToNbWasm(nbSrc, new Uint8Array(wasmBytes));
  fs.writeFileSync(outNb, result);
  console.log(`wrote ${outNb}: ${result.length} chars (wasm payload ${wasmBytes.length} bytes)`);
}

module.exports = { wrapToNbWasm, extractManifestLines, hexEncode, crc32 };
