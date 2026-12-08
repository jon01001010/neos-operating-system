# Multi-instance QEMU tooling

Each tool takes an optional `--id N` argument. Default `--id 0` is
backwards-compatible with the original single-instance scripts.

## Per-instance state

| File / port            | inst 0                  | inst N (N≥1)             |
|------------------------|-------------------------|--------------------------|
| Pipe in                | /tmp/neos-pipe.in       | /tmp/neos-pipe-N.in      |
| Pipe out               | /tmp/neos-pipe.out      | /tmp/neos-pipe-N.out     |
| Log                    | build/run.log           | build/run-N.log          |
| QEMU pidfile           | /tmp/neos-qemu.pid      | /tmp/neos-qemu-N.pid     |
| Cat pidfile            | /tmp/neos-log.pid       | /tmp/neos-log-N.pid      |
| Screendump PPM         | /tmp/neos-screen.ppm    | /tmp/neos-screen-N.ppm   |
| QEMU monitor TCP       | :4445                   | :4445+N                  |

## Tools

Run from the repository root. The default kernel is `build/kernel8.img`
and the default card `build/card.img` (`make card`); the modules are on
the card, so without one there is nothing to show.

```
python3 tools/qemu/qemu_start.py [--id N] [--kernel /path/to/kernel8.img] [--sd card.img]
python3 tools/qemu/mkcard.py card.img [size_mb]         # SD image like a real card
python3 tools/qemu/qemu_type.py "keys" [--id N] [--delay 0.05]
python3 tools/qemu/qemu_type_fast.py "keys" [--id N]
python3 tools/qemu/qemu_snap.py [out.png] [--id N]              # destructive — kills qemu
python3 tools/qemu/qemu_snap_keep.py [out.png] [--id N]         # non-destructive — qemu keeps running
python3 tools/qemu/qemu_list.py                                 # show all running instances
```

## Resource budget

- One qemu instance: ~120 MB resident, ~28s to boot to `[boot] ready`.
- Multiple instances share CPU. With N concurrent, each runs at ~1/N
  speed. Boot to `[boot] ready` scales roughly linearly with N.
- Sandbox memory cap is ~4 GB, so up to 30+ instances would fit memory-wise.
- Practical sweet spot: 2-3 instances. Beyond that, each instance is
  too slow to be useful.

## Common patterns

### Different builds side by side
```
python3 tools/qemu/qemu_start.py --id 0 --kernel old/kernel8.img
python3 tools/qemu/qemu_start.py --id 1 --kernel new/kernel8.img
# wait for both `[boot] ready`
# type same test program to each
# snap and diff
```

### Long test in background while doing quick tests
```
python3 tools/qemu/qemu_start.py --id 0     # main test rig
python3 tools/qemu/qemu_start.py --id 1     # background scratch
# inst 0: type bouncing ball, leave running
# inst 1: quick smoke tests, restart freely
```

### Regression sweep across N programs
```
for i in 0 1 2 3; do
    python3 tools/qemu/qemu_start.py --id $i &
done
wait
# wait for all `[boot] ready`
# type test_$i to inst $i in parallel
# wait for all to finish
# snap each
```
