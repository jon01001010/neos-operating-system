# Security tests (2026-11-29)

Four areas, each tested by running hostile inputs, not by reading alone.
Each folder's README has the build and the exact commands.

- nb/       the NB sandbox: parser, checker, emitter, interpreter, native
            compiler (fuzzing, hand-made programs, native vs interpreter)
- domains/  hostile FOREIGN and forge modules against the kernel's domains
- host/     host services with hostile arguments; module files, the update
            merge and FAT images, mutated
- net/      net/neos_net.c with lwIP and Mbed TLS: frames, handles, TLS

## Status (2026-11-29, after the fix batch)

Fixed and checked with each reproducer: 1, 2, 3, 4, 5, 6, 7; from 8:
FOREIGN `budget:`/`open:`/`unload: no` ignored, FOREIGN init held until
the first call, memory per non-system module (256 pages) and for all of
them together (1024), at most 512 functions per non-system module, the
drawing loops bounded (stroke width 64, far-off lines clipped, circles,
rounded rects and polygons walk only what can be seen), the FAT directory
loop; from 10: the header_value over-read. Also: interpreter add/sub/mul
wrap without C overflow (F3), and the shell runs the checker on every
module before loading it. Not fixed yet: 9 (the network handle issues:
owner, slot reuse, late DNS answer; the 64 KB drop is fixed), `*` as a module name,
the forge replacing another domain's FOREIGN module.
2026-11-29, decided: the forge's output is the system's again (only the
person and the agent reach the forge; see roadmap). In domains/ scenario
8 the forge texts now load into the system's domain, in MODULES/; a forge
text naming a system module (terminal) is still refused.

## Confirmed findings, worst first (as found)

1. nb/nb_interp.c:491  block stack bs[32] with no bound: 33+ nested
   block/loop/if write past it onto the C stack (20 bytes a level). Any
   module, fenced too: pure NB code. nb/crashes/blockstack_overflow.nb
2. nb/nb_interp.c:841,859  branch/jump labels checked only for >= bsp,
   never < 0: `jump -1000` reads far out of bounds and sets pc from it.
   Any module, fenced too. nb/crashes/branch_negative_label.nb
   (The native compiler guards both; the checker lets both through.)
3. kernel: no call depth limit across modules (each call runs a new
   interpreter on the same C stack): two modules calling each other run
   the stack down into .bss (QEMU: SP 1.3 MB into kernel data, black
   screen). host/crashes/recurse_mods/; also host_plan_run of itself.
4. nb/nb_interp.c:327  nb_program_mem_write: (size_t)addr + len wraps
   for a huge len, so a negative length from any host service passes the
   check (host_net_output: memcpy of ~2^64 bytes). Root cause for every
   such caller.
5. net/neos_net.c:387  host_tls_read with a negative max: mbedtls writes
   a whole record (up to 16 KB, the server's data) into a 4 KB stack
   buffer.
6. shell/shell_host.c:306  bridge `out` buffers are not cleared: a module
   can read bytes another module passed to the same callee (an API key
   in the test).
7. A fenced module can answer the system's calls by name when no system
   module has that name (kernel.c:1283, fn_visible), and an extern stays
   bound to it after the real provider returns (shell_host.c:346, only
   dropped on NO_SUCH_FN): it captured the agent's API key.
8. Denial of service: a FOREIGN module's own `// budget:` and `open: 1`
   freeze every boot (~85 s); its `unload: no` makes it permanent;
   mem_grow takes the heap (no per-domain cap); one file fills the
   function table (16384 total); drawing calls have no work limit (a
   wide stroke locks core 0); a FAT directory loop hangs the boot.
9. net/neos_net.c: handles have no owner (B reads A's connection);
   a slot is reused while its old owner holds the handle; a late DNS
   answer takes over the next connection in a closed slot; data past
   64 KB is ACKed and dropped (FIXED 2026-11-29: refused until there is
   room, the peer resends; scenarios rx: 80000 of 80000, the scenario
   now resends like real TCP and still fails on the old code); lwIP
   asserts print and carry on.
10. Smaller: shell_host.c:2248 header_value heap over-read for a key with
    a newline (host_cas9_get); module named `*` cannot be clamped; the
    forge may replace another domain's FOREIGN module.

## Held up (counts)

- ~800,000 mutated NB programs: no other memory bug in the NB pipeline;
  ~30,000 native vs interpreter runs: they agree on every trap.
- 2924 calls from fenced modules to all 1462 system functions: every one
  refused; no domain, folder, footer or data changed.
- ~218,000 hostile host-service calls, ~320,000 hostile network calls,
  ~320,000 mutated module files, ~64,000 mutated FAT images.
- ~4 million steps of hostile frames (Ethernet, ARP, IPv4, DHCP, DNS,
  TCP) through the real network path: 0 memory errors.

## Not tested yet

Hostile HTML to browser.nb, hostile replies to claudeapi.nb (prompt
injection end to end), WPA2/EAPOL frames, races on 4 cores.
