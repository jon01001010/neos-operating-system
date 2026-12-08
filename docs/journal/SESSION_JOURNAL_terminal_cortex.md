# NEos session journal — terminal cortex load milestone

This session built on `neos-bm-pi3b-multiqemu.tar.gz` and produced four
tarballs, each a working checkpoint:

1. `neos-bm-pi3b-terminal-kreg.tar.gz` — terminal `count`/`modules`
2. `neos-bm-pi3b-terminal-exports.tar.gz` — terminal `exports <mod>`
3. (no separate tarball) — wm callables in IDE
4. `neos-bm-pi3b-terminal-load.tar.gz` — terminal `load <name>`, cortex loadable

End state: **user can type `load detect` then `load cortex` in the
terminal, cortex registers with the kernel and is callable.** Original
"cortex is user-only, terminal-driven" goal achieved.

## Architectural clarification (key insight from end of session)

The "modules don't talk to modules" rule applies to **system modules**.
Cortex breaks this rule by design — it's a **planner**, its job is to
compose other modules (detect, wasmhdr, elfhdr, etc.). It's user-only
*because* it breaks the architectural rule. This quarantines the
exception from the OS itself.

Two trust categories implied:

- **System modules** (the 21 auto-loaded, plus future earned-promotions)
  — constrained to host externs only, no cross-module calls
- **User-loaded apps** (cortex, future user applications, IDE-compiled
  user code) — get latitude to call across modules because the user
  explicitly chose them

Maps cleanly to the security sketch's capability-manifest categories.

## Production model (also clarified at end of session)

Not all 134 genesis modules will load at boot. The `genesis_` prefix in
GMODS[] is a marker for "may not make the cut." Modules earn promotion
by proving valuable in dev/test, get renamed (drop prefix), get added
to the boot loader. Production Pi 3B might end up with ~30 loaded
modules total (21 + future graduates), not 134.

Modules **are independent islands** — no `requires:` between them.
Cortex is the unusual case (depends on detect). Other 127 are mostly
self-contained or only declare host externs.

`load <name>` was built thinking "package install on demand" but the
real production use is:
- Reload after editing a module's source
- Run user applications (cortex)
- Test genesis modules to see if they earn promotion

## The four pillars of security (filed for much later)

User uploaded `/mnt/user-data/uploads/neos_security_sketch.md`. Four
pillars: small frozen host, inert-by-default modules, user-carried
host hash, hash-bound storage encryption. Two cheap wins to land
before the rest:

1. **Capability manifests** on `host:` externs — default-deny per
   module category. Enforced in shell_host.c auto-binding loop.
2. **Strict `requires:`** resolution — externs only resolve against
   declared dependencies, not global table.

Both are no-friction (no password gate, no boot disruption). Storage
encryption is the password-required pillar; only flip when device has
data worth protecting.

User's note: "I don't want to have to put a password in just to test."
Storage encryption is terminal-state, not dev-state.

## host_kreg primitive (introspection)

New file `src/host_kreg.c` + `.h`. Four primitives:

- `host_kmod_count() -> i32`
- `host_kmod_name(idx, dst_addr, max_len) -> i32` returns bytes written
- `host_kfn_count(name_addr) -> i32`
- `host_kfn_name(name_addr, idx, dst_addr, max_len) -> i32`

Wraps existing `kernel_list_modules` / `kernel_list_functions`.
Uses `primary_mem_read` / `primary_mem_write` for cross-runtime memory
access. Registered in shell_host.c, added to build_host_bindings table.

## host_genesis primitive (loading from genesis pool)

New file `src/host_genesis.c` + `.h`. One primitive:

- `host_load_genesis(name_addr) -> i32`
  - Reads NUL-terminated module name from caller memory
  - Looks up `g_<name>` in GMODS[] from genesis_table.h
  - Calls `shell_load_nb_source(sh, short_name, src)`
  - Returns 0 on success, -1 not found, -2 mem unreadable, -3 load failed

Side effect: GMODS[] now references all 134 `genesis_*_nb_source`
strings, so they all get linked in. **Kernel grew from 251K to 743K.**
This is the right state for production (those bytes are needed at boot
on Pi anyway).

## Terminal commands working

The terminal in `src/shell_terminal.c` now has:

| Command         | Behavior                                                    |
|-----------------|-------------------------------------------------------------|
| `help`          | (existing) prints command list                              |
| `clear`         | (existing) wipes scrollback                                 |
| `ver`           | (existing) prints `v1`                                      |
| `count`         | NEW: prints number of registered modules                    |
| `modules`       | NEW: prints all module names, one per line                  |
| `exports <mod>` | NEW: prints module's public function names                  |
| `load <name>`   | NEW: loads from genesis pool, prints `ok` or `FAIL`         |
| `<other>`       | (existing) prints `?`                                       |

Helper functions added to terminal NB:
- `streq_prefix(s) -> i32` — returns matched length if EDIT_BUF starts
  with `s` followed by space, 0 otherwise
- `copy_arg1(start) -> i32` — copies argv[1] from EDIT_BUF[start..] to
  NAME_BUF, NUL-terminated, returns length
- `write_int_to_edit(val)` — writes decimal of val into EDIT_BUF
  (used by `count`; replaced cross-module fmt_int because BRIDGE_TABLE
  doesn't support caller←callee back-copy)

New string constants:
- `STR_MODULES` 18320, `STR_EXPORTS` 18328, `STR_COUNT` 18336
- `STR_LOAD` 18344, `STR_LOAD_OK` 18352, `STR_LOAD_FAIL` 18360
- `NAME_BUF` 18400 (64 bytes scratch for name copies)

term_dispatch locals hoisted to top: `local i / local n / local k / local wrote`

## Critical kernel fix: UART → term_dispatch

Discovered that `term_dispatch` was **never being triggered from QEMU**.
The terminal polls hardware `key_down(13|10)` for Enter detection,
which doesn't fire from UART input. Added kernel-side hook in
`kernel_main.c`: when terminal is focused and Enter byte arrives via
UART, call `term_dispatch` directly.

Also removed the `neos> ` prompt seed (was breaking command matching by
polluting the start of EDIT_BUF).

## wm callables added to IDE

`src/opcode.c` CALLABLES table extended with:
- `wm_open(x, y, w, h) -> i32`
- `wm_close(id)`
- `wm_focus(id)`
- `wm_count() -> i32`
- `wm_get_focused() -> i32`

Verified live: typed `slot = wm_open(50 50 200 100)` in IDE, got `9`
back. Then `wm_count` returned 10 (was 9). Photo `wm_user_open.png`.

Also added host_kreg callables to IDE: `host_kmod_count`, etc.
Verified: `host_printnum host_kmod_count` printed 41 (or 40 fresh)
from user code.

## Verified live this session (bare-metal Pi 3B in QEMU)

Photos in `/home/claude/neos-bm/`:

- `kreg_count_test.png` — IDE user code calling `host_kmod_count`
- `term_count_clear.png` — terminal `count` → 40
- `term_modules.png` — terminal `modules` listing
- `wm_user_open.png` — wm_open from user code returned slot 9
- `wm_baseline.png` / `wm_term_closed.png` / `wm_term_reopened.png` —
  windows can close and reopen via Ctrl-D + c/o
- `exports_with_probe.png` — terminal `exports wm` listing wm functions
- `term_load_cap.png` — `load cap` → ok
- `term_load_detect_cortex.png` — `load detect` ok, then `load cortex` ok
- `term_count_44.png` — `count` → 43 after both loads (40 base +
  host_genesis = 41, +detect=42, +cortex=43)
- `term_exports_cortex.png` — `exports cortex` → cortex_status etc.

## Multi-qemu observations (recap)

3 qemus running concurrently is technically fine (~120 MB each, well
under 4 GB sandbox cap), but each runs at ~1/N speed due to CPU sharing.
Sweet spot is 2 instances. Useful for: A/B build comparison, fire-and-
forget regression sweeps. Not useful for iterate-fast work.

## Tools shipped (multi-qemu)

In `/home/claude/neos-bm/`:
- `qemu_start.py [--id N] [--kernel /path]`
- `qemu_type.py "keys" [--id N] [--delay 0.05]`
- `qemu_type_fast.py [--id N]` (40ms drip)
- `qemu_snap.py [--id N] out.png` (destructive)
- `qemu_snap_keep.py [--id N] out.png` (non-destructive — preferred)
- `qemu_list.py` (show all running)
- `MULTI_QEMU.md` (documentation)

## Tarballs shipped this session

In `/mnt/user-data/outputs/`:

1. `neos-bm-pi3b-terminal-kreg.tar.gz` (772 KB) — count + modules
2. `neos-bm-pi3b-terminal-exports.tar.gz` (820 KB) — exports <mod>
3. `neos-bm-pi3b-terminal-load.tar.gz` (853 KB) — **LATEST**, load <name>,
   cortex loadable

## Pickup next session

1. **Build `call <mod> <fn> [args...]`** — the third terminal command.
   Needs argv tokenization for multiple words. Limit to 4 i32 args for
   v1. Use existing `host_call_by_name` from `host_dispatch`.
2. **Test `call cortex cortex_init`** — fully exercise cortex through
   the terminal.
3. **Test `call cortex cortex_status`** — should return cortex's
   internal state.
4. **Then memory work** — once cortex is running, watch what breaks.
   Probably `host_mem_free` (no dealloc currently), maybe
   `host_mem_grow`, then wire `alloc.nb` properly.
5. **Eventually**: capability manifests on `host:` externs (the easy
   security win). Strict `requires:` resolution. Both no-friction.

## Open questions / decisions to make

- **Production boot model**: keep loading 21 at boot, or load 30+ as
  modules earn promotion? `genesis_` prefix as marker for "may not
  make the cut" — so promotion = remove prefix + add to apps[] in
  kernel_main.c.
- **Cortex's user-only status** — confirmed correct architectural call.
  Cortex breaks "modules don't talk to modules" by design (it's a
  planner). Quarantining it as user-only preserves the rule for
  system modules.
- **Three 32 GB SD cards** available for production Pi. Strategy
  discussed: card A stable, card B development, card C persistence
  target (later). Or partitioned: small FAT boot + large NEos-owned
  data partition.
- **EMMC driver** is a stub. Future epic.

## Files changed past last shipped tarball (terminal-load)

None uncommitted. State is clean.

## Backup files in tree

- `src/shell_terminal.c.toy` (3-command original)
- `src/shell_terminal.c.kreg` (after count + modules)
- `src/shell_terminal.c.exports` (after exports)
- `src/shell_terminal.c.load` (current: after load)
- `src/shell_host.c.modulecalls`, `.genesis`
- `src/opcode.c.modulecalls`, `.genesis`, `.wm`
- Several kernel_main_*.c.bak files

## Status of the 8 weeks

End-of-session vibe: this is genuinely a working microkernel-style
operating system. Boot, GUI, terminal with introspection, IDE that
compiles user code, user-loadable applications including a planner
(cortex). All on bare-metal Pi 3B (in QEMU as dev target; same image
runs on real hardware). User commented "best 8 weeks ever." Cortex
loading via terminal was the original goal that triggered the recent
arc; achieved.
