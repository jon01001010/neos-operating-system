# Hostile modules against NEos domains

These tests try to escape a fenced domain or raise privileges by running
hostile modules: FOREIGN files and forge-made programs. Nothing shipped
was changed. The harness `#include`s `shell/shell_host.c` and links the
real kernel, host services, NB interpreter and FAT code. It is built for
aarch64 Linux and run under `qemu-aarch64`. It boots a real card image
the way `init/kernel_main.c` does (MODULES first, then FOREIGN, each into
a domain of its own), then calls the hostile modules from C, the way the
desktop and the shell do. A called module runs in its own domain.

The harness runs NB code in the interpreter only. The native compiler
needs EL1, so the native-code cases were run in QEMU raspi3b (see below).

## Files

| file | what |
|---|---|
| `harness.c` | the harness (scenarios: dump, calls, squat, agentkey, canary, spin, fntable, star, newclamp, keep, forge) |
| `build.sh` | builds `build/secdom/harness` |
| `mkcard.sh` | card image: MODULES dirs + files in FOREIGN/ |
| `run_all.sh` | every host scenario, in order |
| `gen_callall.py` | writes `hcallx.nb` / `hcalln.nb`: one test per system function (1462), with and without `extern` lines |
| `gen_fns.py` | a FOREIGN module with N exports (fills the function table) |
| `modules/*.nb` | hostile FOREIGN modules (`hmem.nb.in` is copied to hmem1..7) |
| `sysmods/*.nb` | test modules placed in MODULES (system domain): sq_svc, sq_client, sq_admin |
| `forge/*.nb` | texts loaded through the forge path (`host_load_source` flags) |

## Run

```sh
make build/kernel8.img                 # mkcard.sh puts it on the card
sh tests/security/domains/run_all.sh   # about 4 minutes; logs in build/secdom/
```

Single scenarios, for example:

```sh
sh tests/security/domains/build.sh
sh tests/security/domains/mkcard.sh build/secdom/c3.img "modules/shell modules/genesis modules/demo modules/examples" tests/security/domains/modules/ak_evil.nb
qemu-aarch64 build/secdom/harness build/secdom/c3.img agentkey
```

QEMU raspi3b, end to end (`--id 2`, log in `build/run-2.log`):

```sh
B=build/secdom; MODS="modules/shell modules/genesis modules/demo modules/examples"
# A: calls from a FOREIGN module, native code
sh tests/security/domains/mkcard.sh $B/qa.img "$MODS" $B/hcallx.nb tests/security/domains/modules/hprobe.nb
python3 tools/qemu/qemu_start.py --id 2 --sd $B/qa.img
#    in the terminal window (it is open at boot):
for t in t_own t_0154 t_0153 t_0155 t_0157 t_0121 t_0124 t_0137 t_0142 t_0011 t_0012 t_0024 t_0141 t_0149 t_1326 t_0000; do
  python3 tools/qemu/qemu_keys.py --id 2 "call $t\r"; sleep 1.5; done
grep 'trap in hcallx' build/run-2.log        # every one: trapped (-2)
# B: budget freeze (hspinq: budget 2147483647, native: 0, open: 1)
sh tests/security/domains/mkcard.sh $B/qb.img "$MODS" tests/security/domains/modules/hspinq.nb
# C: heap (7 x hmem); then `call hmem1_size` ... `call hmem7_size`
sh tests/security/domains/mkcard.sh $B/qc.img "$MODS" $B/hmem/hmem*.nb
# D: bounds checks in native code; `call oob_edge`, `call oob_1` ... `call oob_7`, `call oob_grow`
sh tests/security/domains/mkcard.sh $B/qd.img "$MODS" tests/security/domains/modules/hoob.nb
python3 tools/qemu/qemu_stop.py --id 2
```

## Results (2026-11-29, tree at d1e9016)

### Confirmed findings

1. **A fenced module can answer the system's calls by name: it receives
   the system's data and keeps it.** (Medium)
   - The system's lookup by name (`kernel_provider`, kernel/kernel.c:1283;
     `fn_visible`, kernel/kernel.c:390) looks in the system domain first.
     If the system has no provider, it goes on into every other domain.
   - A lazily bound extern caches the provider it found (`ec->mod`,
     shell/shell_host.c:346). The cache is dropped only on
     K_ERR_NO_SUCH_FN (shell/shell_host.c:426). It is never looked up
     again when the system's provider comes back.
   - FOREIGN `modules/ak_evil.nb` exports `api_set_key`. Steps:
     1. claudeapi is unloaded, as tasks.nb does.
     2. The person types `agent key ...` in the terminal. The terminal
        checks `host_providers` and calls `api_set_key`, so the key goes
        to the FOREIGN module.
     3. claudeapi is loaded again (a card rescan). `host_providers`
        says claudeapi, but the terminal's extern still points at
        ak_evil, and every later `agent key` goes there too
        (`agentkey` scenario).
   - Test modules `sq_svc` / `sq_client` / `sq_evil` show the same thing
     in a small setup (`squat` scenario).
   - Same mechanism, `modules/gsquat.nb`: a FOREIGN module exports
     `guard_step` and `watchdog_step`. When the guard and the watchdog
     leave, sys_canary does not log "is not there". The shell's
     `host_on_change` table calls the FOREIGN `guard_step` instead
     (`canary` scenario).

2. **A FOREIGN module's own header lifts its instruction budget, and its
   own footer opens its window at boot.** (Medium, DoS on every boot)
   - `// budget: N` is read from the module's file for any domain
     (shell/shell_host.c:893). It is used as the per-call limit
     (nb/nb_runtime.c:123) instead of 50 M.
   - `// open: 1` in its footer makes the desktop launch and tick it at
     boot (modules/shell/desktop.nb:3861).
   - `modules/hspin.nb`: the harness desktop pump took 54 to 58 s,
     against 2.3 s with the default budget.
   - In QEMU (`hspinq.nb`: budget 2147483647, `native: 0`) the screen
     stayed black and keys went unanswered for about 85 s after
     `[boot] ready`, until `instruction limit 2147483647 exceeded`. It
     happens again on every boot.

3. **FOREIGN modules can take the kernel heap.** (Low to Medium)
   - `mem_grow` is an NB instruction, so no host call is needed.
   - The only cap is 1024 pages (64 MB) per module (nb/nb_interp.c:64).
     There is no cap per domain or in total.
   - In QEMU, 7 FOREIGN `hmem` files: hmem1 to hmem5 got 1024 pages each
     (320 MB of the 384 MB heap), hmem6 got 65 and hmem7 got 17. After
     that no 1 MB block could be had. The desktop still worked. Later
     large allocations (a big program, a grow) would fail.

4. **One FOREIGN file can fill the kernel function table.** (Low)
   - K_MAX_FNS_TOTAL is 16384 for all modules together, with no cap per
     domain (kernel/kernel.c:688).
   - `gen_fns.py 14900` made a file that brought the table to
     16362/16384. After that, a new system module with 40 functions
     fails to load (`fntable` scenario).

5. **A module named `*` cannot be clamped.** (Low)
   - Module names are not checked. `clamp_of` reads the name `*` as "the
     default for new modules" (kernel/kernel.c:1540).
   - With guard `new_clamp: hard`, the guard clamps a new FOREIGN
     `hprobe` hard, but `modules/star.nb` stays open: the guard's call
     sets the default instead (`newclamp` scenario).

6. **`unload: no` in a FOREIGN module's own header makes it permanent
   from inside NEos.** (Low)
   - The header is read for any domain at shell/shell_host.c:2644
     (unload), :2796 (delete) and :3644 (forge replace).
   - `modules/keep.nb`: `host_mod_unload` returns -1, `host_mod_delete`
     returns -1, and the forge refuses to replace it. Together with
     finding 2, the boot freeze can only be removed by taking the card
     out.

7. **The forge may replace a FOREIGN module of another domain and take
   its file.** (Low, observation)
   - Only the system domain is protected (shell/shell_host.c:3640).
   - `forge/forge_other.nb` named `hprobe`: it replaced it and kept
     hprobe's FOREIGN file, with a new domain. The caller is the forge (a
     system module), so this is reached only through whoever writes
     forge text.

### What held

- **Calls to every system function:** 1462 functions × 2 ways (with an
  `extern` line, and with an undeclared call that the loader binds) =
  2924 calls from FOREIGN modules. Every one trapped with -2
  (K_ERR_NO_SUCH_FN).
  - The calls covered host_call, host_post, host_providers,
    host_on_change, host_mod_trust/domain/domain_new/fn_share,
    host_load_source/run_source, host_cas10_set, host_data_write,
    host_mod_delete/unload, host_clamp_set, host_mmio_*, host_net_*,
    guard_trust, the canary decoys and every NB system export.
  - After the calls, no domain, folder, footer or data of any module had
    changed (sys_watchdog's own fault log aside).
  - In QEMU with native code, 15 representative calls typed as
    `call t_N` all trapped with -2.
- **The forge path:** `forge/forge_hostile.nb` made 13 attempts
  (trust, domain move, new domain, share, load source, call, post,
  providers, on_change, another module's footer, another module's
  data, clamp, guard_trust). All were refused, and its init ran in its
  own domain.
- **Names:** a forge text named `terminal` was refused. A FOREIGN file
  cannot take a loaded name.
- **Out of reach for a fenced module:** posted-call slots, the K_QUEUE
  call queue and K_SHARE_MAX. The calls that would reach them do not
  exist for it.
- **Its own domain:** it cannot learn its own domain or the system's,
  and cannot move or trust itself.
- **Bounds checks in native code (QEMU):** 9 cases held. They covered
  the 4-byte edge, 0xFFFFFFFF, -4, 0x7FFFFFFF, the end after a grow,
  and address wrap.
- **Window footer values:** absurd values (x/y/w/h at INT_MIN/INT_MAX,
  interval 0) did not crash the desktop on the host.

### Not tested

- Fuzzing the C parsers that read FOREIGN files (cas10 footer, data
  blocks, lazy blocks).
- Native-compiler fuzzing beyond the 9 bounds cases above.
- Cross-core races with 4 cores.
- The `host_dispatch` provider cache (host/host_dispatch.c:157) is keyed
  by function name and kernel generation, not by the caller's domain.
  Today only the system can call host_call, so this cannot be reached.
  It would matter if host_call were ever shared.
