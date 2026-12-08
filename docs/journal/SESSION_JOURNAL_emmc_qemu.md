# NEos session addendum — EMMC testability in QEMU

Picks up from `SESSION_JOURNAL_emmc.md`. The driver shipped that session.
This addendum answers the question: "**how much of it can we actually
test in QEMU**?"

Tarball: **`neos-bm-pi3b-emmc-qemu.tar.gz`** (latest — incremental
over `emmc`).

## TL;DR

QEMU's `raspi3b` machine emulates an SDHCI controller at the EMMC base
address (`0x3F300000`), with a generic SD card on the bus when you pass
`-drive file=...,if=sd,format=raw`. **Most of the driver path runs
correctly in QEMU**, with one wall: CMD0 hangs waiting for CMD_DONE.

What does work in QEMU (verified by tracing register accesses):
- GPIO setup
- Controller reset (CONTROL1 SRST_HC self-clears as expected)
- Clock divider and stabilization (CLK_STABLE bit comes up)
- Clock enable (CLK_EN)
- Interrupt-mask config
- Argument register write (ARG1)
- Command register dispatch (CMDTM) — QEMU's trace says
  `sdhci_send_command CMD00 ARG[0x00000000]`, confirming the controller
  decodes the write correctly

What doesn't work:
- After CMD0 dispatches, CMD_DONE never fires in the INTERRUPT register
- Driver times out and bails

## How I figured this out

Couldn't have figured this out without QEMU's `-trace 'sdhci_*'` flag.
Saved trace to `qemu_sdhci_trace.log` (in the tarball). Excerpt:

```
sdhci_capareg base (MHz): 52
sdhci_capareg high speed: 1
sdhci_capareg 3.3v: 1
sdhci_set_inserted card state changed: insert
sdhci_access wr32: addr[0x002c] <- 0x01000000   ← my reset
sdhci_access rd32: addr[0x002c] -> 0x00000000   ← reset cleared
sdhci_access wr32: addr[0x002c] <- 0x000b4001   ← clock divider + INTLEN
sdhci_access rd32: addr[0x002c] -> 0x000b4003   ← CLK_STABLE bit set
sdhci_access wr32: addr[0x002c] <- 0x000b4007   ← CLK_EN
sdhci_access rd32: addr[0x0024] -> 0x01ff0000   ← STATUS — card present
sdhci_access wr32: addr[0x0030] <- 0xffffffff   ← clear INTERRUPT
sdhci_access wr32: addr[0x0008] <- 0x00000000   ← ARG1 = 0
sdhci_send_command CMD00 ARG[0x00000000]
sdhci_access wr32: addr[0x000c] <- 0x00000000   ← CMDTM
sdhci_access rd32: addr[0x0030] -> 0x00000000   ← INTERRUPT poll (forever)
... (200+ more polls all returning 0)
```

QEMU receives the command but never sets CMD_DONE in the INTERRUPT
register. Probable cause: with `CMD_RSPNS_NONE` (CMD0 has no response),
QEMU's SDHCI model may not consider the command "complete" and so
doesn't trigger the completion event. Real Arasan controllers fire
CMD_DONE for response-NONE commands; QEMU's generic model may be
stricter.

## QEMU's qtree shows two SD buses

Confirmed via `info qtree` from the QEMU monitor:

```
dev: bcm2835-sdhost, id ""           ← BCM legacy controller
    bus: sd-bus
      type bcm2835-sdhost-bus

dev: generic-sdhci, id ""            ← Arasan-compatible (where my driver lives)
    sd-spec-version = 3
    bus: sd-bus
      type sdhci-bus
      dev: sd-card, id ""
        drive = "sd0"                ← -drive if=sd lands HERE
```

So the `if=sd` drive auto-attaches to the SDHCI bus that my driver
talks to. Card is present, controller responds to all my register
reads/writes. The wall is purely the CMD_DONE behavior.

## Implication for "test in QEMU"

Two paths forward:

1. **Punt on QEMU verification of the SD command path.** The driver's
   register-level interaction is verified (trace shows it correct).
   The SD command state machine (CMD0/8/41/2/3/9/7) is well-known
   from the spec; it'll either work on hardware or it won't. Tomorrow
   tells us.

2. **Add a QEMU-friendly path.** Likely fix candidates, listed cheapest
   to most invasive:
   - Skip CMD0 entirely if STATUS already shows the card as ready.
     Real hardware ignores CMD0 from a card already in idle; QEMU
     should be the same.
   - Use a non-zero CMDTM bit pattern that QEMU prefers (e.g. include
     the response-type bits even though spec says NONE). Risk: makes
     the driver wrong on real hardware.
   - Bypass the per-command CMD_DONE wait for CMD0; drop straight
     into CMD8 dispatch. Simplest hack; could be conditional on a
     `#define EMMC_QEMU_QUIRK`.

Decision: defer fix until tomorrow. The Pi 3B test is the source of
truth; if real hardware works, great, the driver ships as-is. If
real hardware also exhibits something unexpected, we'll have a much
better debug environment with two reference points (real + QEMU
trace).

## Updated answer to "can we test all of this in QEMU"

Layered view of what each environment validates:

| Layer                                | QEMU verifies?           |
|--------------------------------------|--------------------------|
| Controller MMIO base address         | ✅ yes (register reads/writes succeed at 0x3F300000) |
| Reset sequence                       | ✅ yes (SRST_HC self-clears) |
| Clock divider math                   | ✅ yes (CLK_STABLE comes up) |
| Clock enable                         | ✅ yes |
| GPIO mux to ALT3                     | ⚠ partial (no real card on the bus depends on it) |
| Card-detect / STATUS read            | ✅ yes (0x01ff0000 = inserted, ready) |
| CMD register decode                  | ✅ yes (`sdhci_send_command` trace fires) |
| CMD0 completion                      | ❌ no (CMD_DONE not set) |
| CMD8 voltage match                   | ❌ blocked by CMD0       |
| ACMD41 OCR negotiation               | ❌ blocked               |
| CID/RCA/CSD read                     | ❌ blocked               |
| CMD17/CMD24 block transfer           | ❌ blocked               |

So the rough estimate: ~40% of the driver paths are verified in QEMU,
60% require hardware. Different from "totally untestable" (my earlier
framing — wrong) and from "fully testable" (also wrong).

## What changed in this iteration

This session was diagnostic, not code-change:
- No source files modified
- One new screenshot: `emmc_qemu_with_sd.png` (boot with `-drive` attached)
- One new artifact: `qemu_sdhci_trace.log` (43 KB of register-level activity)
- This journal

Tarball is incremental over `neos-bm-pi3b-emmc.tar.gz`; the only
additions are the two artifacts and this file.

## Pickup next session

Same as `SESSION_JOURNAL_emmc.md`'s pickup, with one addition:

- **EMMC validation on hardware** — tomorrow.
- If hardware works: ship the driver, move on to `host_persist` BLOCK
  backend.
- If hardware *also* fails: cross-reference QEMU trace with real-hardware
  UART log to localize the divergence. Most likely candidate is the
  CMD0/CMD_DONE issue from QEMU manifesting differently — some controllers
  do or don't fire CMD_DONE for response-NONE.
- **Optional small win**: add a `EMMC_QEMU_QUIRK` macro that lets us
  bypass the CMD0 wait for development workflow (don't gate the whole
  init on a command that may not produce visible side effects in the
  test environment). Defer until we know whether it's needed.
