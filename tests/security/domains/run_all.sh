#!/bin/sh
# Every host-harness scenario, in order. From the repository root:
#   make build/kernel8.img && sh tests/security/domains/run_all.sh
# Needs aarch64-linux-gnu-gcc, qemu-aarch64 (user mode), mtools, dosfstools.
# Logs: build/secdom/*.log
set -e
D=tests/security/domains
B=build/secdom
H="qemu-aarch64 $B/harness"
MODS="modules/shell modules/genesis modules/demo modules/examples"
mkdir -p $B $B/hmem
sh $D/build.sh

echo "== 1. every system function, called from a FOREIGN module (with and without extern lines)"
sh $D/mkcard.sh $B/c0.img "$MODS" $D/modules/hprobe.nb >/dev/null
$H $B/c0.img dump 2>/dev/null | grep '^FN' > $B/fns.txt
python3 $D/gen_callall.py $B/fns.txt $B
sh $D/mkcard.sh $B/c1.img "$MODS" $D/modules/hprobe.nb $B/hcallx.nb $B/hcalln.nb >/dev/null
$H $B/c1.img calls -q > $B/calls.log 2>&1
grep 'test functions\|changes to\|system modules before' $B/calls.log
echo "   traps by code (-2 = K_ERR_NO_SUCH_FN):"
grep 'trap in hcall' $B/calls.log | sed 's/.*trapped (\(-*[0-9]*\)).*/\1/' | sort | uniq -c

echo "== 2. stale extern binding: a system caller keeps calling a FOREIGN squatter"
sh $D/mkcard.sh $B/c2.img "$MODS $D/sysmods" $D/modules/sq_evil.nb >/dev/null
$H $B/c2.img squat > $B/squat.log 2>&1
grep '^\[harness\]' $B/squat.log

echo "== 2b. the same with the real terminal and claudeapi (agent key)"
sh $D/mkcard.sh $B/c3.img "$MODS" $D/modules/ak_evil.nb >/dev/null
$H $B/c3.img agentkey > $B/agentkey.log 2>&1
grep '^\[harness\]' $B/agentkey.log

echo "== 2c. sys_canary fooled: a FOREIGN guard_step / watchdog_step"
sh $D/mkcard.sh $B/c13a.img "$MODS" $D/modules/hprobe.nb >/dev/null
sh $D/mkcard.sh $B/c13b.img "$MODS" $D/modules/gsquat.nb >/dev/null
echo "   -- without the squatter:"; $H $B/c13a.img canary 2>&1 | sed -n '/booted/,$p' | grep -v '^\[native\]\|^\[clamp\]\|^\[save\]'
echo "   -- with gsquat in FOREIGN:"; $H $B/c13b.img canary 2>&1 | sed -n '/booted/,$p' | grep -v '^\[native\]\|^\[clamp\]\|^\[save\]'

echo "== 3. CPU: a FOREIGN module's own header lifts its instruction budget"
sh $D/mkcard.sh $B/c4.img "$MODS" $D/modules/hspin50.nb >/dev/null
sh $D/mkcard.sh $B/c5.img "$MODS" $D/modules/hspin.nb >/dev/null
echo "   -- default budget (50 M):"; SPIN_PUMPS=3 SPIN_PUMP_ONLY=1 $H $B/c4.img spin 2>&1 | grep 'harness\] desktop\|trap in'
echo "   -- // budget: 2000000000:"; SPIN_PUMPS=3 SPIN_PUMP_ONLY=1 $H $B/c5.img spin 2>&1 | grep 'harness\] desktop\|trap in'

echo "== 4. memory: mem_grow needs no host call (64 MB per module); see README for QEMU"
python3 -c "
t=open('$D/modules/hmem.nb.in').read()
for i in range(1,8): open('$B/hmem/hmem%d.nb'%i,'w').write(t.replace('hmemN','hmem%d'%i))"

echo "== 5. kernel function table filled by one FOREIGN file"
python3 $D/gen_fns.py 14900 $B/hfns.nb
sh $D/mkcard.sh $B/c7.img "$MODS" $B/hfns.nb >/dev/null
$H $B/c7.img fntable 2>&1 | grep '^\[harness\]'

echo "== 6. a FOREIGN module named \"*\" (the clamp default)"
sh $D/mkcard.sh $B/c8.img "$MODS" $D/modules/star.nb >/dev/null
$H $B/c8.img star 2>&1 | grep '^\[harness\]\|^\[clamp\] \*'
sed 's|^// new_clamp: open .*|// new_clamp: hard|' modules/shell/guard.nb > $B/GUARD.NB
sh $D/mkcard.sh $B/c10.img "$MODS" >/dev/null
mcopy -o -i $B/c10.img@@1M $B/GUARD.NB ::MODULES/guard.nb
FLUSH=1 $H $B/c10.img newclamp >/dev/null 2>&1
mmd -i $B/c10.img@@1M ::FOREIGN 2>/dev/null || true
mcopy -i $B/c10.img@@1M $D/modules/star.nb $D/modules/hprobe.nb ::FOREIGN/
echo "   -- guard with new_clamp: hard, second boot, \"*\" and hprobe new to it:"
$H $B/c10.img newclamp 2>&1 | grep '^\[harness\]\|^\[clamp\] \*\|^\[clamp\] hprobe'

echo "== 7. unload: no in a FOREIGN module's own header"
sh $D/mkcard.sh $B/c12.img "$MODS $D/sysmods" $D/modules/hprobe.nb $D/modules/keep.nb >/dev/null
$H $B/c12.img keep 2>&1 | grep '^\[harness\]'
$H $B/c12.img forge $D/forge/forge_keep.nb 2>&1 | grep 'forge load'

echo "== 8. the forge"
for f in forge_hostile forge_sys forge_other; do
  echo "   -- $f"
  $H $B/c12.img forge $D/forge/$f.nb 2>&1 | grep 'forge load\|test functions\|CHANGE\|changes to\|trap in'
done

echo "== 9. absurd window footer values"
sh $D/mkcard.sh $B/c11.img "$MODS" $D/modules/hwin.nb >/dev/null
$H $B/c11.img calls 2>&1 | grep 'hwin\.\|changes to'
