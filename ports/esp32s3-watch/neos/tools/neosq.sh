#!/bin/bash
# NEos on the watch in Espressif's QEMU, with its screen and a serial
# line to type touches into (no window needed).
#   tools/neosq.sh start BUILD_DIR OUT_DIR   boot it (log: OUT_DIR/serial.log)
#     (SD=card.img tools/neosq.sh start ...: with that image as the TF card)
#     (NET=1 tools/neosq.sh start ...: QEMU's open_eth on its user network,
#     the watch at 10.0.2.15, and the receive window's port 7457 forwarded
#     from this computer: tools/sendmod.py ... 127.0.0.1; NET=PORT for
#     another port here; the paste window's port 80 is this computer's 8080)
#     (KEEP=1 tools/neosq.sh start ...: the flash as the last run left it,
#     not made again from the build: what was saved is still there)
#   tools/neosq.sh touch OUT_DIR "d 100 200" "m 120 200" "u"   touch lines
#     (GAP=0.05 tools/neosq.sh touch ... for a quick swipe; 0.4 s apart by
#     default, which the desktop takes as a hold)
#   tools/neosq.sh snap OUT_DIR NAME.png      screenshot
#   tools/neosq.sh stop OUT_DIR
# Needs ESP-IDF's environment (. $IDF_PATH/export.sh).
set -e
O=${3:-$2}
case "$1" in
start)
    B=$2; O=$3; mkdir -p "$O"
    rm -f "$O/mon.sock" "$O/ser.in" "$O/ser.out" "$O/serial.log"
    mkfifo "$O/ser.in" "$O/ser.out"
    [ -n "$KEEP" ] && [ -f "$B/qemu_flash.bin" ] || \
    (cd "$B" && python -m esptool --chip esp32s3 merge_bin --fill-flash-size 16MB \
        -o qemu_flash.bin @flash_args >/dev/null)
    [ -f "$B/qemu_efuse.bin" ] || head -c 1024 /dev/zero > "$B/qemu_efuse.bin"
    SDL_VIDEODRIVER=offscreen SDL_AUDIODRIVER=dummy nohup qemu-system-xtensa \
        -M esp32s3 -m 8M \
        -drive file="$B/qemu_flash.bin",if=mtd,format=raw \
        ${SD:+-drive file=$SD,if=sd,format=raw} \
        ${NET:+-nic user,model=open_eth,hostfwd=tcp:127.0.0.1:$([ "$NET" = 1 ] && echo 7457 || echo "$NET")-:7457,hostfwd=tcp:127.0.0.1:8080-:80} \
        -drive file="$B/qemu_efuse.bin",if=none,format=raw,id=efuse \
        -global driver=nvram.esp32s3.efuse,property=drive,value=efuse \
        -global driver=timer.esp32s3.timg,property=wdt_disable,value=true \
        -global driver=ssi_psram,property=is_octal,value=true \
        -display sdl -monitor unix:"$O/mon.sock",server,nowait \
        -chardev pipe,id=ser,path="$O/ser" -serial chardev:ser \
        > "$O/qemu.out" 2>&1 &
    echo $! > "$O/qemu.pid"
    nohup sh -c "cat '$O/ser.out' > '$O/serial.log'" >/dev/null 2>&1 &
    echo $! > "$O/cat.pid"
    exec 3>"$O/ser.in"; echo $$ >/dev/null
    for i in $(seq 120); do grep -q "\[boot\] ready\|abort\|Guru" "$O/serial.log" 2>/dev/null && break; sleep 1; done
    grep "neos:\|disk:\|sdcard\|input\|screen:\|abort\|Guru\|refused\|error" "$O/serial.log" | head -30 ;;
touch)
    O=$2; shift 2
    for l in "$@"; do printf '%s\r\n' "$l" > "$O/ser.in"; sleep "${GAP:-0.4}"; done ;;
snap)
    O=$2; python3 - "$O/mon.sock" "$O/snap.ppm" <<'PY'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); time.sleep(.3); s.recv(4096)
s.send(b"screendump " + sys.argv[2].encode() + b"\n"); time.sleep(1.5)
PY
    for py in /usr/local/bin/python3 /usr/bin/python3 python3; do
        $py -c "from PIL import Image; Image.open('$O/snap.ppm').save('$O/$3')" 2>/dev/null && { echo "$O/$3"; exit 0; }
    done; echo "$O/snap.ppm" ;;
stop)
    O=$2; kill "$(cat "$O/qemu.pid")" "$(cat "$O/cat.pid")" 2>/dev/null || true ;;
esac
