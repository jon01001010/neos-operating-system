#!/usr/bin/env python3
"""mkmodule.py — turn NB code from the pipeline into a module this kernel loads.

    tools/mkmodule.py NAME CODE.nb [-o OUT.nb] [--category C] [--description TEXT]

The converters in tools/pipeline (js2nb, py2nb, c2nb, ...) produce NB code.
A module is that code with a Cas9 header in front and a Cas10 footer
behind. This adds both: the name, the exported functions as the public
list, the memory the code declares, any extern lines it carries, and a
footer with the shared parameters (their defaults; tools/cas10_align.py). Code that already has
a header or footer keeps it.
"""
import argparse, re, sys

ap = argparse.ArgumentParser()
ap.add_argument("name")
ap.add_argument("code")
ap.add_argument("-o", "--out")
ap.add_argument("--category", default="lib")
ap.add_argument("--description")
a = ap.parse_args()

if not re.fullmatch(r"[a-z][a-z0-9_]{0,23}", a.name):
    sys.exit("name: lower-case letters, digits and _ only, at most 24 characters")

src = open(a.code, encoding="utf-8").read().replace("\r\n", "\n")
lines = src.split("\n")

lang = "another language"
m = re.search(r"(?m)^// @(?:source-lang|lang) (\S+)", src) or \
    re.search(r"(?m)^// translated from (\S+)", src)
if m:
    lang = m.group(1)

public = re.findall(r"(?m)^\s*export\s+func\s+([A-Za-z_][A-Za-z0-9_]*)", src)
externs = [l.strip() for l in lines if re.match(r"\s*// extern ", l)]
mem = re.search(r"(?m)^// memory:\s*(\d+)", src)
init = re.search(r"(?m)^// init:\s*(\S+)", src)

out = []
if not re.search(r"(?m)^// cas9:", src):
    out += [
        "// cas9: 1",
        f"// name: {a.name}",
        "// version: 1",
        f"// category: {a.category}",
        f"// description: {a.description or 'translated from ' + lang}",
        "// format: nb",
        "// decoder: kernel",
        f"// memory: {mem.group(1) if mem else 1}",
        ("// init: " + init.group(1)) if init else "// init:",
        ("// public: " + " ".join(public)).rstrip(),
    ] + externs + [""]
    # the header now carries these; drop the originals so nothing is said twice
    lines = [l for l in lines
             if not re.match(r"\s*// (extern |memory:|init:)", l)]

body = "\n".join(lines).rstrip("\n")
out.append(body)
if not re.search(r"(?m)^// cas10:", body):
    out += ["", "// cas10: 1"]

text = "\n".join(out) + "\n"
# the footer carries the full set of shared parameters (tools/cas10_align.py)
import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cas10_align
text = cas10_align.align_text(text)
if a.out:
    open(a.out, "w", encoding="utf-8").write(text)
else:
    sys.stdout.write(text)
