# Security tests on the host (ASan/UBSan)

Harnesses that run NEos's C code on the build machine under
AddressSanitizer and UndefinedBehaviorSanitizer, the way a module or a
card file would reach it. Nothing here is part of `make check`, and no
shipped file is changed: each harness `#include`s the C file it tests.

All commands run from the repository root.

## Build

    sh tests/security/host/build.sh       # hostfuzz, filefuzz, fatfuzz, targeted
    sh tests/security/host/build_net.sh   # netfuzz (lwIP + Mbed TLS, ~1 min the first time)

`build.sh` makes a host copy of host/host_time.c (the ARM timer read
becomes `clock()`); the hardware the host has none of (mailbox, USB,
SDHOST, watchdog, restart, the native compiler) is stubbed in each
harness.

Use `ASAN_OPTIONS=detect_leaks=0` (the shell never frees some tables).

## The harnesses

| file | what it does |
|------|--------------|
| hostfuzz.c | every C function registered with the kernel (155: host_sys, host_draw, host_kreg, host_persist, host_clip, host_dispatch, host_cortex, host_log, host_mem, host_audio, host_input, host_genesis, ...) called through `kernel_call` as the running module `fz`, with hostile arguments: 0, -1, INT_MIN/MAX, sizes around 4096/65536, addresses at and past the end of memory, strings that run to the end of memory unterminated, names of other / missing modules, keys with newlines, `%n`... |
| run_hostfuzz.sh | runs hostfuzz over seeds; a function that hangs (>5 s inside C) is logged to crashes/hangs.txt and skipped |
| filefuzz.c | mutation fuzzer for module files: Cas9 header, Cas10 footer (`changed:` included), data blocks (in memory and lazy, read back from a FAT image with `FATIMG=`), the NB parser/emitter/runtime load (`shell_load_nb_source`), save (`compose_file`) and the update merge (`merge_update`, both ways) |
| fatfuzz.c | mutation fuzzer for fs/fat.c on FAT16/FAT32 images (boot sector, FSInfo, FAT, directory entries, sizes, cluster links): mount, list, read, read_at, exists, write, delete; hangs >5 s reported |
| netfuzz.c | net/neos_net.c (host_net_*, host_tcp_*, host_tls_*) with hostile lengths, real lwIP and Mbed TLS |
| targeted.c | one reproducer per finding (cases below) |
| craft_fat_cycle.py | makes a FAT32 image whose MODULES directory loops |
| campaign.sh | the bounded campaign (about 15 min, 4 cores) |

## Reproducers of the findings

    export ASAN_OPTIONS=detect_leaks=0
    B=tests/security/host/bin

    # 1. host_tls_read(h, buf, -1): Mbed TLS copies a whole record into a 4 KB stack buffer
    $B/netfuzz tlsread          # ASan: stack-buffer-overflow, WRITE of size 16000, hs_read

    # 2. host_net_output(buf, -1): length (size_t)-1 passes nb_program_mem_write's check
    $B/netfuzz output           # ASan: negative-size-param memcpy in nb_program_mem_write

    # 3. Two modules calling each other through the kernel: unbounded C recursion
    $B/targeted recurse         # ASan: stack-overflow
    $B/targeted planloop        # same, from one host_plan_run plan that runs itself
    #    on QEMU: a card with tests/security/host/crashes/recurse_mods/ra.nb and rb.nb
    python3 tools/qemu/mkcard.py tests/security/host/crashes/card-recurse.img 64 build/kernel8.img \
        modules/shell modules/genesis modules/demo tests/security/host/crashes/recurse_mods
    python3 tools/qemu/qemu_start.py --id 3 --sd tests/security/host/crashes/card-recurse.img
    #    boot stops after "[modules] 231 loaded from the card"; the monitor's
    #    `info registers` shows SP=0x10eeb0, inside .bss (0x1044d0-0x24d5d0),
    #    below core 0's stack (__stack_bottom 0x24d5d0); PC in the vectors.
    #    crashes/qemu-recurse-serial.log, crashes/qemu-recurse.png
    python3 tools/qemu/qemu_stop.py --id 3

    # 4. An `out` buffer is never cleared: a module reads what another passed in
    $B/targeted bridgeleak      # prints the other module's "secret"

    # 5. host_cas9_get with a key holding a newline: heap over-read into the caller
    $B/targeted cas9key         # ASan: heap-buffer-overflow READ of size 95, header_value

    # 6. Drawing that never returns (core 0, the desktop's core, stuck)
    $B/targeted drawhang        # host_draw_stroke(100000) + a 2-pixel line: >20 s
    $B/targeted drawline        # a line across 2^32 pixels: ~29 s

    # 7. A FAT directory whose cluster chain loops: fat_list never ends (boot hangs)
    python3 tests/security/host/craft_fat_cycle.py tests/security/host/corpus/fat32.img \
        tests/security/host/crashes/fat32-dircycle.img
    timeout 20 $B/fatfuzz -r tests/security/host/crashes/fat32-dircycle.img   # HANG in fat_list

## Running the fuzzers

    tests/security/host/campaign.sh                 # everything, bounded
    SKIP=host_draw_line,... tests/security/host/run_hostfuzz.sh 1 4 150
    FATIMG=img $B/filefuzz SEED ITERS modules/shell/*.nb ...
    $B/filefuzz -r INPUT [OLDFILE]                  # replay (bin/filefuzz.SEED.cur*)
    $B/fatfuzz SEED ITERS tests/security/host/corpus/fat16.img
    $B/fatfuzz -r IMAGE [PATCH]                     # replay (bin/fatfuzz.SEED.cur.patch)
    $B/netfuzz sweep

crashes/ubsan-only-*.log are hostfuzz runs whose only reports are signed
integer overflows in host/host_draw.c coordinate arithmetic (no memory
error followed: every pixel write is clipped after the arithmetic).
