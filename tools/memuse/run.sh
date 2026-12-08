#!/bin/sh
# tools/memuse/run.sh: how much RAM each module costs (docs/MEMORY-USE.md).
#   tools/memuse/run.sh static           memstatic over every module file
#                                        -> build/mt/static.tsv
#   tools/memuse/run.sh pi [disk|ram]    the Pi in QEMU: a NEOS_MEM_TRACE
#                                        kernel, a card, boot, the tour (each
#                                        module that may have a window opened,
#                                        keys, closed), the report on serial
#                                        -> build/run-7.log (disk) or -8 (ram)
#   tools/memuse/run.sh report LOG [--set FILE] [--title T]
#                                        the table (Markdown) on stdout
# The watch (ESP-IDF's environment needed):
#   idf.py -B BUILD -D SDKCONFIG=... -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.qemu" \
#          -D NEOS_MEM_TRACE=1 build      (in ports/esp32s3-watch/neos)
#   tools/neosq.sh start BUILD OUT; the report is in OUT/serial.log about
#   six minutes after ready; then report.py with --set watch_modules.txt.
set -e
cd "$(dirname "$0")/../.."
case "$1" in
static)
    mkdir -p build/mt
    cc -O1 -c -o build/mt/mcount.o tools/memuse/mcount.c
    cc -O1 -w -Inb -include tools/memuse/mcount.h -o build/mt/memstatic tools/memuse/memstatic.c \
        nb/nb_parse.c nb/nb_emit_bytecode.c nb/nb_interp.c build/mt/mcount.o -lm
    ./build/mt/memstatic modules/shell/*.nb modules/genesis/*.nb modules/demo/*.nb \
        modules/examples/*.nb > build/mt/static.tsv
    echo "build/mt/static.tsv: $(($(wc -l < build/mt/static.tsv) - 1)) modules" ;;
pi)
    mkdir -p build build/mt
    make -s -j4 EXTRA_CFLAGS=-DNEOS_MEM_TRACE BUILD=build/mt build/mt/kernel8.img
    if [ "$2" = ram ]; then
        d=build/mt/ram; rm -rf $d; mkdir -p $d
        cp modules/shell/*.nb modules/genesis/*.nb modules/demo/*.nb modules/examples/*.nb $d/
        sed -i 's|^// disk: 1 |// disk: 0 |' $d/ramload.nb
        python3 tools/qemu/mkcard.py build/mt/card-ram.img 64 build/mt/kernel8.img $d
        python3 tools/qemu/qemu_start.py --id 8 --kernel build/mt/kernel8.img --sd build/mt/card-ram.img
        log=build/run-8.log
    else
        python3 tools/qemu/mkcard.py build/mt/card.img 64 build/mt/kernel8.img \
            modules/shell modules/genesis modules/demo modules/examples
        python3 tools/qemu/qemu_start.py --id 7 --kernel build/mt/kernel8.img --sd build/mt/card.img
        log=build/run-7.log
    fi
    echo "waiting for the tour's report in $log (about 15 minutes)"
    until grep -aq '\[mt\] end tour' $log; do sleep 10; done
    echo "done: tools/memuse/run.sh report $log" ;;
report)
    shift
    log=$1; shift
    python3 tools/memuse/report.py build/mt/static.tsv "$log" "$@" ;;
*)
    sed -n 2,16p "$0"; exit 1 ;;
esac
