#!/bin/sh
# campaign.sh [SEEDS] [STEPS]: the bounded fuzz campaign; logs in build/secnet/campaign
# Prints one line per run; a run that stops with a sanitizer report says FAIL.
seeds=${1:-40}; steps=${2:-50000}
d=build/secnet/campaign; mkdir -p $d
fail=0; asserts=0
for s in $(seq 1 $seeds); do
    for mode in static dhcp; do
        arg=; [ $mode = dhcp ] && arg=dhcp
        log=$d/seed$s-$mode.log
        ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1 \
            timeout 600 build/secnet/fuzz $s $steps $arg > $log 2>&1
        rc=$?
        a=$(grep -c '\[lwip\] assert' $log); asserts=$((asserts + a))
        bad=$(grep -c 'ERROR: AddressSanitizer\|runtime error' $log)
        if [ $rc -ne 0 ] || [ $bad -ne 0 ]; then fail=$((fail + 1)); echo "FAIL seed $s $mode (rc $rc): $log"; fi
    done
done
echo "campaign: $seeds seeds x 2 modes x $steps steps, $fail failing runs, $asserts lwIP assert lines"
grep -h '\[lwip\] assert' $d/*.log | sort | uniq -c | sort -rn | head
