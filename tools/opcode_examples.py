#!/usr/bin/env python3
"""Make modules/examples/*.nb from Opcode example programs.

Each example is a module of category example whose program is the data
block `source`. The IDE lists every module of category example in its
examples tab and loads the one chosen. Its code is what the Opcode
compiler makes from the source: run `make shipped` after this script
(opening an example then needs no compiler).

Usage: opcode_examples.py OUTDIR FILE.oc...

The modules in modules/examples were made this way once and then brought
up to date by hand where the old code did not fit NEos (asteroids,
nbody, calculator); edit those modules, do not make them again.
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cas10_align          # the full Cas10 footer, as every module file has

out = sys.argv[1]
for path in sys.argv[2:]:
    base = os.path.splitext(os.path.basename(path))[0]
    src = open(path, encoding="utf-8").read()
    src = "".join(c if ord(c) < 128 else "-" for c in src).replace("\t", "  ")
    lines = src.rstrip("\n").split("\n")
    title = lines[0].lstrip("/ ").strip() if lines and lines[0].startswith("//") else base
    body = [f"// name: {base}"] + lines
    text = f"""// cas9: 1
// name: example_{base}
// version: 1
// category: example
// description: {title}
// format: nb
// decoder: kernel
// init: example_{base}__globals_init
// host:
//
// An Opcode example from the Opcode IDE. Its program is the data block
// `source`: the IDE's examples tab puts it in the editor, where RUN of
// the text as it is opens this module, and RUN of edited text compiles
// it as a module named {base}.
//
// The code below is what NEos's Opcode compiler made from the source,
// once, here: opening the example (its icon, the examples folder) runs
// it without the compiler (the watch has too little memory to wake the
// compiler for it). After changing the source: `make shipped`; `make
// check` fails while the code is not what the source compiles to.

// ==== made by the Opcode compiler from the block `source`: make shipped ====

// data source
""" + "".join(f"//| {l}\n" for l in body) + """// end source

// cas10: 1
// data: source
// interval: 33
// w: 480
// h: 360
"""
    open(os.path.join(out, f"example_{base}.nb"), "w").write(cas10_align.align_text(text))
    print("example_" + base)
