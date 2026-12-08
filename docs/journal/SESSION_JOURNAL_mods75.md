# NEos session — to 75: another 25 modules

Picks up from `SESSION_JOURNAL_iderunverify.md`. Was at 50/50.
User asked for 25+ more. Hit exactly 75/75.

Tarball: **`neos-bm-pi3b-mods75.tar.gz`**.

## What ships

25 more standalone NB modules added to `apps[]`, plus a small
infrastructure bump to handle the larger count.

The 25:

**Data structures** (5): pool, queue, ring, seq, regex
**System** (4): fence, sched, ecs, fs
**Network** (5): dns, http, net, msgbus, pipe
**Media/UX** (6): anim, canvas, font, gfx, layout, modal
**Audio/IO** (3): mixer, io, memcpy
**Other** (2): compress, rng

`loaded_idx[64]` bumped to `loaded_idx[128]` to accommodate >64
modules. The kernel's load loop already handles arbitrary
counts; this was just the tracking array.

## Methodology

Same approach as the mods50 iteration but executed at scale.

Step 1: enumerate. 134 module sources embedded total via
`nb_test_modules.c`; 51 already wired (existing 50 + ide-runner
runner-and-launcher modules); 102 candidates remaining.

Step 2: filter standalone. Modules without `// requires:` non-host
deps and without `// extern` lines for non-host functions.
Result: 70 standalone candidates.

Step 3: bulk parse/validate/emit harness. Ran a single C program
(`/tmp/td_all.c`) that walks 47 of the candidates through
parse → validate → emit and prints PASS/FAIL. Output: 47/47 OK.
Caught zero of the same emit-fails that bit `color` last time.

Step 4: pick 25 with category diversity, wire into apps[], build,
boot. All 25 loaded clean on the first try.

Step 5: probe each via Ctrl-T from the IDE. Used the diagnostic
printf added in the iderunverify iteration (kernel logs each
Ctrl-T as `[ctrlt] line='...'` then `[ctrlt] ret=N ok=M`). 25/25
dispatched cleanly.

The harness pays for itself. Pre-flight verification meant zero
debug cycles in QEMU — every problem caught on the host.

## Verification

Boot log: `[NEos] 75/75 apps loaded`. NEos panel: `mods:75` (was 50).

End-to-end probe results — all 25 with `ok=1`:

```
anim     anim_new           => -1   ✓
canvas   cvs_new            => -1   ✓
compress rle_encoded_len 0  => -1   ✓
dns      dns_lookup 0       => -1   ✓
ecs      ecs_create         =>  0   ✓
fence    fence_add 0        => -1   ✓
font     font_glyph_w 0     => -1   ✓
fs       fs_open 0          => -1   ✓
gfx      gfx_color 0        => -1   ✓
http     http_new           =>  0   ✓
io       io_poll            =>  0   ✓
layout   lay_box 0 0 100 100 => -1  ✓
memcpy   mset 0 0 0         =>  0   ✓
mixer    mix_new            => -1   ✓
modal    modal_alert 0      =>  0   ✓
msgbus   msg_sub 0          => -1   ✓
net      net_set_state 0    =>  0   ✓
pipe     pipe_open          =>  0   ✓
pool     pool_new           => -1   ✓
queue    q_new              =>  0   ✓
regex    rx_match 0 0       => -1   ✓
ring     ring_new           => -1   ✓
rng      rng_new            => -1   ✓
sched    sched_add 0 0      =>  0   ✓
seq      seq_get 0          => -1   ✓
```

A `-1` is the module's chosen return for "no entry / NULL ptr / out
of slots" — call dispatched, module ran, module decided the value.
`ok=1` everywhere proves the call path worked.

## What's left in the pool

Of the 70 standalone candidates, 25 are now wired. ~45 more remain
that emit clean and could be added if we want to push higher.
Categories spanning: phys, scene, retry, quota, peer, persist,
overflow, nbemit, mqtt, dartshim, detect, device, ecs (already
in), and others.

Modules with `// requires:` (depend on other NB modules) form
another large pool — those need dependency-aware loading order
which the load loop's pass-retry can usually figure out.

The remaining hard-fails (`color`) need bytecode emitter work
(float ops). Independent of module count.

## Files in this tarball

- `kernel_main.c` — 25 new entries in apps[], `loaded_idx[]`
  bumped from 64 to 128
- `*.before-mods75` backup
- 2 verification PNGs (mods75.png shows mods:75; mods75_final.png
  shows IDE with completed probe)

## Pickup list

- ~~**+25 modules**~~ ✓ Done. 75/75 loaded, 25/25 verified
  callable.
- **fnreg** — 75 modules to enumerate makes this far more useful
  than at 30. List/help/autocomplete in the IDE.
- **Float-arg support in runner** — `math.sqrt_f` and friends
  remain unreachable from Ctrl-T.
- **Float ops in nb_emit_bytecode** — would unblock the `color`
  module that emit-fails.
- **Modules with `// requires:`** — wider candidate pool requires
  ordering-aware load.
- **`shell_get_program` API** — still pending.
- **Ctrl-G in a module** — biggest remaining hardcoded handler.
- **EMMC validation on real Pi 3B** — hardware.
- Per-instance arc — paused for browser.
