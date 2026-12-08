#!/bin/sh
# The UEFI probe (2026-12-05): build probe.c as an AArch64 UEFI app, put it
# on a FAT disk as EFI/BOOT/BOOTAA64.EFI, boot it in QEMU virt with AAVMF
# (edk2). It prints the screen (GOP framebuffer), the disks (Block I/O,
# sector 0 read) and waits for a key (ConIn, from a USB keyboard), and
# paints the screen. Serial: build/uefi/serial.log; monitor: build/uefi/mon.sock
# (screendump, sendkey). The route for the PineTab2, laptops and servers.
set -e
D=build/uefi; mkdir -p $D
clang --target=aarch64-unknown-windows -std=gnu17 -Wno-deprecated-non-prototype \
  -ffreestanding -fno-stack-protector -fshort-wchar -O1 -c tools/uefi/probe.c -o $D/probe.o
lld-link /subsystem:efi_application /entry:efi_main /nodefaultlib /out:$D/BOOTAA64.EFI $D/probe.o
rm -f $D/esp.img; dd if=/dev/zero of=$D/esp.img bs=1M count=64 status=none
mformat -i $D/esp.img -F ::; mmd -i $D/esp.img ::/EFI ::/EFI/BOOT
mcopy -i $D/esp.img $D/BOOTAA64.EFI ::/EFI/BOOT/
cp /usr/share/AAVMF/AAVMF_VARS.fd $D/vars.fd
# FW=uboot: U-Boot's UEFI (apt u-boot-qemu), the PineTab2's kind of firmware;
# else edk2. VIDEO picks the screen device (ramfb, bochs-display, virtio-gpu-pci).
if [ "$FW" = uboot ]; then FWARGS="-bios /usr/lib/u-boot/qemu_arm64/u-boot.bin"; VIDEO=${VIDEO:-bochs-display,romfile=}
else FWARGS="-drive if=pflash,format=raw,readonly=on,file=/usr/share/AAVMF/AAVMF_CODE.no-secboot.fd -drive if=pflash,format=raw,file=$D/vars.fd"; fi
rm -f $D/serial.log
exec qemu-system-aarch64 -M virt -cpu cortex-a72 -m 1G -display none $FWARGS \
  -device ${VIDEO:-ramfb} -device qemu-xhci -device usb-kbd \
  -drive if=none,id=d0,file=$D/esp.img,format=raw -device virtio-blk-pci,drive=d0 \
  -serial file:$D/serial.log -monitor unix:$D/mon.sock,server,nowait
