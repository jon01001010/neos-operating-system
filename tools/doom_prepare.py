#!/usr/bin/env python3
"""doom_prepare.py — make the pipeline's doom.nb a module of this desktop.

    tools/doom_prepare.py doom.nb modules/apps/doom.nb

The owner's doom.nb is not edited; this writes a new file from it:

  1. Its fixed globals/scratch area moves from 64 MB down to 32 MB
     (tools/nb_relocate.py), so it declares 520 pages instead of 1028.
  2. A Cas9 header and Cas10 footer, so the desktop loads it as an app
     (the self-drawn app convention: doom_set_pos, doom_set_size,
     doom_tick, doom_handle_key, doom_interval, doom_pref_w/h).
  3. DG_DrawFrame, which sent every pixel as its own rectangle, now
     turns the 320x200 screen into RGBA in a buffer; doom_tick puts that
     buffer on screen with one host_draw_pixels call, scaled to fit.
  4. key_down(code), which asked the browser whether a key is held, is
     answered by host_key_held (the USB keyboard's held keys) and, for
     keys from the serial line, from the presses the window receives: a
     key counts as held for a moment after each press.
  5. Its init runs on the first tick, so the desktop does not wait for it
     at boot. `// budget:` lets one call run long enough for it.
  6. `// load: heavy` tells the kernel it keeps a core busy, so it gets a
     core of its own from the start (when there is one to spare).

Memory above the game (page = 64 KB): 512-513 globals and scratch,
514-517 the RGBA frame, 518 state and key times, 519 strings and the
cross-module bridge.
"""
import os, re, subprocess, sys, tempfile

PAGE = 65536
BUF = 514 * PAGE
ST = 518 * PAGE                 # state
X, Y, W, H, INITED, FRAMES, TICKS, T0 = (ST + 4 * i for i in range(8))
KEYT = ST + 256                 # last press time per key code, 256 x 4 bytes

if len(sys.argv) != 3:
    sys.exit(__doc__)
src, dst = sys.argv[1], sys.argv[2]
here = os.path.dirname(os.path.abspath(__file__))

with tempfile.TemporaryDirectory() as tmp:
    moved = os.path.join(tmp, "moved.nb")
    subprocess.run([sys.executable, os.path.join(here, "nb_relocate.py"), src, moved,
                    "--from", "1024", "--to", "512", "--pages", "2", "--memory", "520"],
                   check=True)
    text = open(moved, encoding="utf-8").read()

# The old header and every old extern line go; the new header declares
# what this build provides.
lines = [l for l in text.split("\n")
         if not re.match(r"// (name|version|init|tick|memory|extern) ?:?", l)]
text = "\n".join(lines)

# 3. DG_DrawFrame: screen -> RGBA buffer
a = text.index("func DG_DrawFrame")
b = text.index("\nfunc ", a + 10)
text = text[:a] + f"""func DG_DrawFrame
local fb
local i
local c
local p
local out
push 351504
load
set fb
push 344448
get fb
store
push {BUF}
set out
block
loop
get i
push 64000
ge
branch 1
get fb
get i
add
load8
set c
push 344464
get c
push 3
mul
add
set p
get out
get p
load8
get p
push 1
add
load8
push 8
shl
or
get p
push 2
add
load8
push 16
shl
or
push -16777216
or
store
get out
push 4
add
set out
get i
push 1
add
set i
jump 0
end
end
push {FRAMES}
push {FRAMES}
load
push 1
add
store
end""" + text[b:]

header = f"""// cas9: 1
// name: doom
// version: 1
// category: app
// description: Doom, converted with the pipeline; prepared by tools/doom_prepare.py
// format: nb
// decoder: kernel
// memory: 520
// init:
// public: doom_set_pos doom_set_size doom_tick doom_handle_key doom_interval doom_pref_w doom_pref_h
// budget: 2000000000
// load: heavy
// extern void host_draw_pixels(i32, i32, i32, i32, i32, i32)
// extern i32 host_time_ms()
// extern i32 host_key_held(i32)
// extern void host_print_str(i32)
// extern void host_printnum(i32)
// extern void host_draw_fill(i32, i32, i32)
// extern void host_draw_rect(i32, i32, i32, i32)
//
// Keys: arrows move, f fires, space opens doors, r runs, Enter and Esc
// work the menus, y answers yes, 1-7 choose a weapon, Tab the map.

string S_FPS "[doom] frames in the last 5 s: "
string S_TICKS "[doom] ticks in the last 5 s: "

"""

shim = f"""

// ── Hosting on the desktop (added by tools/doom_prepare.py) ─────────

export func doom_set_pos
param x
param y
push {X}
get x
store
push {Y}
get y
store
end

export func doom_set_size
param w
param h
push {W}
get w
store
push {H}
get h
store
end

export func doom_interval -> i32
push 28
end

export func doom_pref_w -> i32
push 640
end

export func doom_pref_h -> i32
push 400
end

// Held, as the USB keyboard reports it; or, for keys from the serial
// line (which only sends presses), for a moment after each press.
func key_down -> i32
param code
local t
get code
push 0
lt
get code
push 255
gt
or
if
push 0
return
end
get code
call host_key_held
push 1
eq
if
push 1
return
end
push {KEYT}
get code
push 4
mul
add
load
set t
get t
eqz
if
push 0
return
end
call host_time_ms
get t
sub
push 220
lt
end

export func doom_handle_key -> i32
param ch
local code
get ch
set code
get ch
push 1
eq
if
push 38
set code
end
get ch
push 2
eq
if
push 40
set code
end
get ch
push 3
eq
if
push 39
set code
end
get ch
push 4
eq
if
push 37
set code
end
get ch
push 102
eq
if
push 17
set code
else
get ch
push 114
eq
if
push 16
set code
else
get ch
push 97
ge
get ch
push 122
le
and
if
get ch
push 32
sub
set code
end
end
end
get code
push 0
ge
get code
push 256
lt
and
if
push {KEYT}
get code
push 4
mul
add
call host_time_ms
store
end
push 1
end

export func doom_tick
local s
local sx
local sy
local now
push {INITED}
load
eqz
if
call __nb_init
push {INITED}
push 1
store
push {T0}
call host_time_ms
store
end
call w46_neos_tick
push {TICKS}
push {TICKS}
load
push 1
add
store
call host_time_ms
set now
get now
push {T0}
load
sub
push 5000
ge
if
push S_FPS
call host_print_str
push {FRAMES}
load
call host_printnum
push S_TICKS
call host_print_str
push {TICKS}
load
call host_printnum
push {FRAMES}
push 0
store
push {TICKS}
push 0
store
push {T0}
get now
store
end
push {W}
load
push 320
div
set sx
push {H}
load
push 200
div
set sy
get sy
get sx
lt
if
get sy
set sx
end
get sx
push 1
lt
if
push 1
set sx
end
push {BUF}
push 320
push 200
push {X}
load
push {W}
load
push 320
get sx
mul
sub
push 2
div
add
push {Y}
load
push {H}
load
push 200
get sx
mul
sub
push 2
div
add
get sx
call host_draw_pixels
end

// cas10: 1
// icon_show: 1
// x: 80
// y: 1
"""

# the full Cas10 footer, as every module file has (y 0 would be automatic)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cas10_align
open(dst, "w", encoding="utf-8").write(cas10_align.align_text(header + text.rstrip("\n") + shim))
print(f"wrote {dst}")
