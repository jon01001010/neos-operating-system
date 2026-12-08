# NEos — bare-metal build for Raspberry Pi 3B / 3B+ (QEMU and real hardware)
#
# Builds the kernel, NB runtime, host services and shell against picolibc,
# links the AArch64 boot stub, and produces build/kernel8.img — the file
# the Pi firmware loads at 0x80000.
#
# Targets:
#   make           build build/kernel8.img (the kernel; it contains no modules)
#   make card      build build/card.img: an SD card image with the kernel and MODULES/
#   make run       boot the card image under QEMU raspi3b with UART -> stdio
#   make debug     boot under QEMU paused, waiting for GDB on :1234
#   make check     build and run the native host tests in tests/
#   make clean     remove build/

CROSS    := aarch64-linux-gnu-
CC       := $(CROSS)gcc
LD       := $(CROSS)gcc
OBJCOPY  := $(CROSS)objcopy
SIZE     := $(CROSS)size
PYTHON   := python3

PICOLIBC := /usr/lib/picolibc/aarch64-linux-gnu/picolibc.specs

BUILD    := build
ARCH     := arch/arm64

# Source directories. Every .c file in them is built, so adding a file
# needs no Makefile change. File names are unique across directories;
# objects are built flat into $(BUILD) and found through vpath.
SRC_DIRS := $(ARCH) init kernel host nb shell fs drivers/rpi drivers/usb lib net \
            third_party/bzt-raspi3

# The modules are separate from the kernel image: they are .nb files in
# the MODULES folder of the SD card, read and registered at boot. These
# directories are what goes into that folder (see `make card`).
# USB keyboard and mouse: CherryUSB (third_party/cherryusb, a host stack
# driving the DWC2 controller). It reads them on their interrupt
# endpoints. drivers/usb_cherry supplies CherryUSB's OS layer and glue
# (drivers/usb keeps the shared headers and the key map). The hub class
# is built inside the glue (it needs a function the hub file keeps
# static), so its directory is only searched for headers. LdB's older
# polled driver (the CHERRYUSB=0 build, kernel8-ldb.img) is in
# attic/ldb-usb since 2026-12-02.
CUSB     := third_party/cherryusb
SRC_DIRS += drivers/usb_cherry $(CUSB)/core $(CUSB)/class/hid $(CUSB)/port/dwc2
EXTRA_INCLUDES := -I$(CUSB)/common -I$(CUSB)/class/hub

MOD_DIRS := modules/shell modules/genesis modules/demo modules/examples

INCLUDES := $(addprefix -I,$(SRC_DIRS)) -I. $(EXTRA_INCLUDES) -Ithird_party/lwip/src/include -Ithird_party/lwip/port -Ithird_party/mbedtls -Ithird_party/mbedtls/include -DMBEDTLS_CONFIG_FILE='"neos_config.h"'
CFLAGS   := $(EXTRA_CFLAGS) -ffreestanding -nostdlib -O2 -Wall -Wextra \
            -fno-stack-protector --specs=$(PICOLIBC) $(INCLUDES) \
            -U__linux__ -U__unix__ \
            -ffunction-sections -fdata-sections
LDFLAGS  := -nostdlib --specs=$(PICOLIBC) -T $(ARCH)/link.ld \
            -Wl,--build-id=none -Wl,--gc-sections
LIBS     := -lc -lm -lgcc

vpath %.c $(SRC_DIRS)

SRCS := $(foreach d,$(SRC_DIRS),$(wildcard $(d)/*.c))
# lwIP (third_party/lwip): built into its own folder, since some of its
# file names (mem.c, init.c) are NEos's too. net/ is the glue.
LWIP     := third_party/lwip
LWIP_SRCS := $(wildcard $(LWIP)/src/core/*.c $(LWIP)/src/core/ipv4/*.c) $(LWIP)/src/netif/ethernet.c
LWIP_OBJS := $(patsubst $(LWIP)/src/%.c,$(BUILD)/lwip/%.o,$(LWIP_SRCS))
LWIP_INC := -I$(LWIP)/src/include -I$(LWIP)/port
# Mbed TLS (third_party/mbedtls), its own folder too; neos_config.h is
# its configuration.
MBED     := third_party/mbedtls
MBED_SRCS := $(wildcard $(MBED)/library/*.c)
MBED_OBJS := $(patsubst $(MBED)/library/%.c,$(BUILD)/mbedtls/%.o,$(MBED_SRCS))
# boot.o must come first: it holds the .text.boot section.
OBJS := $(BUILD)/boot.o \
        $(addprefix $(BUILD)/,$(notdir $(SRCS:.c=.o))) \
        $(LWIP_OBJS) $(MBED_OBJS)
NB_SOURCES := $(wildcard $(addsuffix /*.nb,$(MOD_DIRS)))

.PHONY: all card run debug check check-native prove clean faces shipped
all: $(BUILD)/kernel8.img

$(BUILD):
	mkdir -p $@

$(OBJS): | $(BUILD)

$(BUILD)/boot.o: $(ARCH)/boot.S
	$(CC) $(CFLAGS) -c $< -o $@

# -MMD records which headers each object used, so changing a header
# rebuilds everything that includes it.
$(BUILD)/%.o: %.c
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/mbedtls/%.o: $(MBED)/library/%.c $(MBED)/neos_config.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(MBED)/library -w -c $< -o $@

$(BUILD)/lwip/%.o: $(LWIP)/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -w -c $< -o $@

-include $(wildcard $(BUILD)/*.d)

$(BUILD)/kernel8.elf: $(OBJS) $(ARCH)/link.ld
	$(LD) $(LDFLAGS) -o $@ $(OBJS) $(LIBS)
	@echo "--- size ---"
	@$(SIZE) $@

$(BUILD)/kernel8.img: $(BUILD)/kernel8.elf
	$(OBJCOPY) -O binary $< $@

# An SD card image for QEMU: partition table, FAT32, kernel8.img and the
# MODULES folder. This is the same layout as a real card.
card: $(BUILD)/card.img
$(BUILD)/card.img: $(BUILD)/kernel8.img $(NB_SOURCES) tools/qemu/mkcard.py
	$(PYTHON) tools/qemu/mkcard.py $@ 64 $(BUILD)/kernel8.img $(MOD_DIRS)

run: $(BUILD)/kernel8.img $(BUILD)/card.img
	qemu-system-aarch64 -M raspi3b -kernel $< \
	    -global bcm2835-fb.xres=800 -global bcm2835-fb.yres=480 \
	    -drive file=$(BUILD)/card.img,if=sd,format=raw \
	    -serial stdio -display none

debug: $(BUILD)/kernel8.img $(BUILD)/card.img
	qemu-system-aarch64 -M raspi3b -kernel $< \
	    -global bcm2835-fb.xres=800 -global bcm2835-fb.yres=480 \
	    -drive file=$(BUILD)/card.img,if=sd,format=raw \
	    -serial stdio -display none -s -S

# Native (host compiler) tests of the NB parser, validator and interpreter,
# and of the Opcode compiler module.
HOSTCC    := cc
HOSTFLAGS := -O0 -g -w -Inb
NB_CORE   := nb/nb_parse.c nb/nb_emit_bytecode.c nb/nb_interp.c
T := $(BUILD)/tests
# The PNG decoder (png.nb), the codec modules with their test modules, and
# the test pictures (tests/make_testpics.py writes the pictures; the PNG
# files of tests/png/ are tested by pngfiletest).
PNG_MODS  := modules/genesis/genesis_bitstream.nb modules/genesis/genesis_huffman.nb \
             modules/genesis/genesis_deflate.nb modules/genesis/genesis_zlib.nb \
             modules/shell/png.nb
PNG_TESTS := $(wildcard modules/tests/*_test.nb modules/tests/pic_*.nb)
PNG_PICS  := modules/demo/testpic.nb modules/demo/tinypic.nb modules/demo/angel.nb
# The pipeline translates C into NB (tools/pipeline/c2nb.sh: C -> clang
# wasm32 -> tools/pipeline/wasm2nb_neos.js -> a readable module carrying
# its C), run by the real parser, checker and interpreter against the same
# C compiled natively, and each module checked against its carried C
# (tools/pipeline/NEOS-STATUS.md). The 64-bit ones (p8, p23-p26) call
# i64.nb, the double ones (p10, p27-p31) f64.nb (and i64.nb where they
# also use long long), loaded beside them (piperun --with). Skipped
# without node, clang's wasm32 target or llvm-dwarfdump. Part 5 (p32-p37):
# function pointers through dispatch functions, big switches, C nested
# deeper than NB's 32 blocks (laid out as parts: tests/pipeline/parts.sh
# also runs hand-written WebAssembly that carries values across them).
# Part 6 (p38-p43): the C library (tools/pipeline/libc: musl's string,
# ctype, stdlib, stdio, picolibc's malloc, translated into each module
# that uses them) and libm.nb (musl's libm, translated, shared);
# tests/pipeline/libm.sh checks libm.nb bit for bit against the same musl
# C built natively.
# Part 7: cJSON 1.7.18 (third_party/cjson, unchanged) -> modules/shell/
# cjson.nb, and cJSON's own test suite (21 programs on Unity) translated
# and run against the same C built natively (tests/pipeline/cjson.sh).
# Part 8: setjmp/longjmp (p44_sjlj; cJSON's tests with Unity's setjmp on),
# and MuJS 1.3.7 (third_party/mujs, unchanged) -> modules/shell/js.nb, a
# JavaScript interpreter, run on JS programs against the same C built
# natively (tests/pipeline/js.sh).
PIPE_PASS := p1_add p2_sum p3_calls p4_str p5_counter p6_stack p7_switch p8_i64 p9_fptr p11_import \
             p12_bigswitch p13_structs p14_strings p15_recursion p16_switch200 p17_fptable \
             p18_tables p19_charshort p20_unsigned p21_loops p22_float \
             p23_i64math p24_i64data p25_i64hash p26_i64flow \
             p10_float p27_f64math p28_f64round p29_f64conv p30_f64sat p31_f64prog \
             p32_fptable120 p33_objects p34_switch500 p35_deepnest p36_vm p37_exprcalc \
             p38_libstring p39_printf p40_malloc p41_stdlib p42_libm p43_jsonfmt p44_sjlj p45_deeprec
# Modules translated from C: their carried C must still translate to them.
PIPE_MODS := modules/demo/cdemo.nb modules/demo/hash64.nb modules/demo/dstats.nb modules/demo/exprcalc.nb \
             modules/demo/jsonfmt.nb modules/shell/libm.nb modules/shell/cjson.nb modules/shell/js.nb \
             modules/shell/qr.nb
# Every module file, on the card or not: their footers are checked.
ALL_MODULES := $(wildcard modules/*/*.nb)
# Shipped compiled: the watch faces and the IDE's examples, each with the
# NB the Opcode compiler made from its block `source` (make shipped), so
# opening one needs no compiler (the watch has too little memory for it).
FACES := $(wildcard modules/shell/face_*.nb)
EXAMPLES := $(wildcard modules/examples/example_*.nb)
SHIPPED := $(FACES) $(EXAMPLES)
check:
	mkdir -p $(T)
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/membase tests/test_membase.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/wasmsem tests/test_wasm_semantics.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/modcheck tests/test_modules.c $(NB_CORE) nb/nb_validate.c -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/cas10check tests/test_cas10.c
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/opcodetest tests/test_opcode.c $(NB_CORE) nb/nb_validate.c -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/memgrow tests/test_memgrow.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/memlazy tests/test_memlazy.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/cryptotest tests/test_crypto.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/wpatest tests/test_wpa.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/apitest tests/test_claudeapi.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/browsertest tests/test_browser.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/sendtest tests/test_sendmod.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/sdinsptest tests/test_sdinspect.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/pastetest tests/test_paste.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/httptest tests/test_http.c $(NB_CORE) -lm
	$(HOSTCC) -O2 -w -Inb -o $(T)/i64test tests/test_i64.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/wraptest tests/test_wrap.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/doctest tests/test_doc.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/sheettest tests/test_sheet.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/timesynctest tests/test_timesync.c $(NB_CORE) -lm
	$(HOSTCC) -O2 -w -Inb -o $(T)/jpegtest tests/test_jpeg.c $(NB_CORE) -lm
	$(HOSTCC) -O2 -w -Inb -o $(T)/pngfiletest tests/test_pngfile.c $(NB_CORE) -lm
	$(HOSTCC) -O2 -w -Inb -o $(T)/f64test tests/test_f64.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/agentdotest tests/test_agentdo.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/panetest tests/test_pane.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/unitest tests/test_universal.c $(NB_CORE) -lm
	$(HOSTCC) $(HOSTFLAGS) -Ikernel -Ihost -Ilib -o $(T)/domaintest tests/test_domains.c kernel/kernel.c -lm
	$(HOSTCC) $(HOSTFLAGS) -Ikernel -Ihost -Ilib -o $(T)/ktables tests/test_ktables.c kernel/kernel.c -lm
	$(HOSTCC) -O2 -w -Inb -o $(T)/exportscan tests/test_exportscan.c nb/nb_parse.c -lm
	$(HOSTCC) -O1 -Wall -Ifs -Idrivers/rpi -o $(T)/fat tests/test_fat.c fs/fat.c
	$(HOSTCC) $(HOSTFLAGS) -ffunction-sections -fdata-sections -Wl,--gc-sections $(INCLUDES) \
	    -o $(T)/updatetest tests/test_update.c fs/fat.c
	$(HOSTCC) $(HOSTFLAGS) -Ikernel -Ihost -Ilib -Idrivers/rpi -o $(T)/pngtest tests/test_png.c \
	    $(NB_CORE) kernel/kernel.c host/host_draw.c -lm
	$(HOSTCC) -O1 -w -Ikernel -Ihost -Ilib -Inb -Idrivers/rpi -o $(T)/drawtest tests/test_draw.c \
	    kernel/kernel.c host/host_draw.c -lm
	sh tests/test_fat.sh $(T)
	$(T)/drawtest
	$(HOSTCC) -O2 -fno-builtin -Dmemcpy=k_memcpy -Dmemmove=k_memmove -Dmemset=k_memset -c -o $(T)/kmem.o lib/mem.c
	$(HOSTCC) -O2 -o $(T)/memtest tests/test_mem.c $(T)/kmem.o
	$(T)/memtest
	$(T)/membase
	$(T)/wasmsem
	$(T)/pngtest $(PNG_MODS) $(PNG_TESTS) $(PNG_PICS)
	$(T)/modcheck $(NB_SOURCES) $(PNG_TESTS)
	$(T)/cas10check modules/shell/cas10.nb $(ALL_MODULES)
	$(T)/updatetest $(ALL_MODULES)
	$(T)/opcodetest modules/genesis/genesis_opcode.nb $(EXAMPLES)
	$(T)/opcodetest --check modules/genesis/genesis_opcode.nb $(SHIPPED)
	$(T)/memgrow modules/tests/memgrow.nb
	$(T)/memlazy
	$(T)/cryptotest modules/shell/crypto.nb
	$(T)/wpatest modules/shell/crypto.nb modules/shell/cyw43.nb
	$(T)/sdinsptest modules/shell/sdinspect.nb
	$(T)/httptest modules/shell/http.nb
	$(T)/pastetest modules/shell/paste.nb modules/shell/http.nb
	$(T)/i64test modules/shell/i64.nb
	$(T)/wraptest modules/shell/filetypes.nb modules/shell/wrap.nb modules/shell/doc.nb
	$(T)/doctest modules/shell/doc.nb
	$(T)/sheettest modules/shell/sheet.nb modules/shell/field.nb modules/demo/exprcalc.nb
	$(T)/timesynctest modules/shell/timesync.nb
	$(T)/jpegtest modules/shell/jpeg.nb tests/jpeg
	$(T)/pngfiletest modules/shell/png.nb tests/png
	$(T)/f64test modules/shell/f64.nb
	$(T)/agentdotest modules/shell/agentdo.nb
	sh tests/pipeline/run.sh $(T)/pipeline neos $(PIPE_PASS)
	sh tests/pipeline/parts.sh $(T)/pipe-parts
	sh tests/pipeline/libm.sh $(T)/pipe-libm
	sh tests/pipeline/cjson.sh $(T)/pipe-cjson
	sh tests/pipeline/js.sh $(T)/pipe-js
	sh tests/pipeline/qr.sh $(T)/pipe-qr
	sh tools/pipeline/c2nb.sh --check $(PIPE_MODS)
	python3 tools/agent_notes.py --check
	$(T)/apitest modules/shell/terminal.nb modules/shell/claudeapi.nb modules/shell/agentinfo.nb modules/shell/agentdo.nb modules/shell/chat.nb \
	    modules/shell/http.nb modules/shell/cjson.nb modules/shell/f64.nb modules/shell/i64.nb
	$(T)/apitest modules/shell/terminal.nb modules/shell/claudeapi.nb modules/shell/agentinfo.nb modules/shell/agentdo.nb modules/shell/chat.nb \
	    modules/shell/http.nb
	$(T)/browsertest modules/shell/browser.nb modules/shell/http.nb
	for f in tests/pages/*.html; do $(T)/browsertest modules/shell/browser.nb modules/shell/http.nb --page $$f || exit 1; done
	$(T)/sendtest modules/shell/crypto.nb modules/shell/receive.nb modules/shell/send.nb \
	    modules/shell/todo.nb modules/shell/desktop.nb
	$(T)/panetest modules/shell/pane.nb modules/demo/pane_welcome.nb
	$(T)/unitest modules/shell
	$(T)/domaintest
	$(T)/ktables
	$(T)/exportscan $(wildcard modules/*/*.nb)
	python3 tools/check_opcode_hosts.py
	python3 tools/check_icons.py
	python3 tools/check_apps.py
	python3 tools/sdk.py --check

# The faces' and examples' code, compiled again from their block `source`
# by the Opcode compiler module (opcodetest --emit), after a source changed.
shipped:
	mkdir -p $(T)
	$(HOSTCC) $(HOSTFLAGS) -o $(T)/opcodetest tests/test_opcode.c $(NB_CORE) nb/nb_validate.c -lm
	$(T)/opcodetest --emit modules/genesis/genesis_opcode.nb $(SHIPPED)
	python3 tools/cas10_align.py $(SHIPPED)
faces: shipped

# The native compiler (nb/nb_native.c) makes AArch64 code, so its tests
# run on an AArch64 core: QEMU's virt machine (Cortex-A53), bare metal,
# with picolibc's semihosting for files and output. The host tests above
# run again with every program compiled to native code (NB_NATIVE_AT_LINK),
# and nativediff runs every module and example both ways and compares.
PICOLIB_DIR := $(dir $(PICOLIBC))lib
VIRT_CFLAGS := --specs=$(PICOLIBC) --oslib=semihost -mcpu=cortex-a53 -O2 -w \
               -Inb -Ikernel -Ihost -Ilib -Idrivers/rpi -DNB_NATIVE_AT_LINK -Dmain=test_main
VIRT_LDFLAGS := -T $(PICOLIB_DIR)/picolibc.ld -Wl,--defsym=__flash=0x40000000 \
               -Wl,--defsym=__flash_size=0x2000000 -Wl,--defsym=__ram=0x42000000 \
               -Wl,--defsym=__ram_size=0x3e000000 -Wl,--defsym=__stack_size=0x400000
VIRT_CORE := $(NB_CORE) nb/nb_native.c tests/native/virt_main.c
VT := $(BUILD)/vtests
VRUN := $(PYTHON) tools/qemu/virt_run.py
check-native:
	mkdir -p $(VT)
	$(CC) $(VIRT_CFLAGS) $(VIRT_LDFLAGS) -o $(VT)/membase tests/test_membase.c $(VIRT_CORE) -lm
	$(CC) $(VIRT_CFLAGS) $(VIRT_LDFLAGS) -o $(VT)/wasmsem tests/test_wasm_semantics.c $(VIRT_CORE) -lm
	$(CC) $(VIRT_CFLAGS) $(VIRT_LDFLAGS) -o $(VT)/opcodetest tests/test_opcode.c $(VIRT_CORE) nb/nb_validate.c -lm
	$(CC) $(VIRT_CFLAGS) $(VIRT_LDFLAGS) -o $(VT)/memgrow tests/test_memgrow.c $(VIRT_CORE) -lm
	$(CC) $(VIRT_CFLAGS) $(VIRT_LDFLAGS) -o $(VT)/memlazy tests/test_memlazy.c $(VIRT_CORE) -lm
	$(CC) $(VIRT_CFLAGS) $(VIRT_LDFLAGS) -o $(VT)/i64test tests/test_i64.c $(VIRT_CORE) -lm
	$(CC) $(VIRT_CFLAGS) $(VIRT_LDFLAGS) -o $(VT)/pngtest tests/test_png.c \
	    $(VIRT_CORE) kernel/kernel.c host/host_draw.c -lm
	$(CC) $(VIRT_CFLAGS) $(VIRT_LDFLAGS) -UNB_NATIVE_AT_LINK -DF64_NATIVE -o $(VT)/f64test tests/test_f64.c $(VIRT_CORE) -lm
	$(CC) $(VIRT_CFLAGS) $(VIRT_LDFLAGS) -UNB_NATIVE_AT_LINK -o $(VT)/nativediff \
	    tests/test_native.c $(VIRT_CORE) -lm
	$(VRUN) $(VT)/membase
	$(VRUN) $(VT)/wasmsem
	$(VRUN) $(VT)/memgrow modules/tests/memgrow.nb
	$(VRUN) $(VT)/memlazy
	$(VRUN) $(VT)/i64test modules/shell/i64.nb
	$(VRUN) $(VT)/opcodetest modules/genesis/genesis_opcode.nb
	$(VRUN) $(VT)/pngtest $(PNG_MODS) $(PNG_TESTS) $(PNG_PICS)
	$(VRUN) $(VT)/f64test modules/shell/f64.nb 5000
	$(CC) $(VIRT_CFLAGS) $(VIRT_LDFLAGS) -UNB_NATIVE_AT_LINK -DNB_NATIVE_STRESS \
	    -o $(VT)/nativestress tests/test_native.c $(VIRT_CORE) -lm
	$(shell mkdir -p $(VT))$(file >$(VT)/modules.txt,$(ALL_MODULES))
	$(VRUN) $(VT)/nativediff shell/shell_host.c $(wildcard host/*.c) modules/genesis/genesis_opcode.nb \
	    @$(VT)/modules.txt
	$(VRUN) $(VT)/nativestress shell/shell_host.c $(wildcard host/*.c) modules/genesis/genesis_opcode.nb \
	    @$(VT)/modules.txt
	# the pipeline's modules as AArch64 code, against C's answers
	sh tests/pipeline/run.sh $(T)/pipeline neos $(PIPE_PASS)
	$(CC) $(VIRT_CFLAGS) $(VIRT_LDFLAGS) -DPIPE_VIRT -o $(VT)/pipevirt tests/pipeline/pipeline_run.c \
	    $(VIRT_CORE) nb/nb_validate.c -lm
	if [ -f $(T)/pipeline/p1_add.want ]; then for p in $(PIPE_PASS); do \
	    w=$$(sh tools/pipeline/c2nb.sh --with-mods $(T)/pipeline/$$p.nb); \
	    $(VRUN) $(VT)/pipevirt $$w $(T)/pipeline/$$p.nb $(T)/pipeline/$$p.want >$(T)/pipeline/$$p.virt 2>&1; \
	    echo "$$p as AArch64 code: $$(grep -E '^(native|calls):' $(T)/pipeline/$$p.virt | tr '\n' ' ')"; \
	    grep -q '^PASSED' $(T)/pipeline/$$p.virt || exit 1; done; fi
	# libm.nb as AArch64 code, against musl's answers (tests/pipeline/libm.sh)
	sh tests/pipeline/libm.sh $(T)/pipe-libm
	sh tests/pipeline/cjson.sh $(T)/pipe-cjson
	if [ -f $(T)/pipe-libm/libm.want ]; then \
	    $(VRUN) $(VT)/pipevirt --with modules/shell/i64.nb --with modules/shell/f64.nb modules/shell/libm.nb \
	        $(T)/pipe-libm/libm.want >$(T)/pipe-libm/libm.virt 2>&1; \
	    echo "libm as AArch64 code: $$(grep -E '^(native|calls):' $(T)/pipe-libm/libm.virt | tr '\n' ' ')"; \
	    grep -q '^PASSED' $(T)/pipe-libm/libm.virt || exit 1; fi
	# cJSON's own test suite and cjson.nb as AArch64 code, against the
	# native C's output (tests/pipeline/cjson.sh; the tests' input files
	# read through semihosting from third_party/cjson/tests)
	if [ -f $(T)/pipe-cjson/cjson.want ]; then for p in $$(ls $(T)/pipe-cjson/*.want | sed 's|.*/||; s|\.want$$||'); do \
	    nb=$(T)/pipe-cjson/$$p.nb; [ $$p = cjson ] && nb=modules/shell/cjson.nb; \
	    w=$$(sh tools/pipeline/c2nb.sh --with-mods $$nb); \
	    ( cd third_party/cjson/tests && $(PYTHON) $(CURDIR)/tools/qemu/virt_run.py $(CURDIR)/$(VT)/pipevirt --files . \
	        $$w $(CURDIR)/$$nb $(CURDIR)/$(T)/pipe-cjson/$$p.want ) >$(T)/pipe-cjson/$$p.virt 2>&1; \
	    echo "$$p as AArch64 code: $$(grep -E '^(native|calls):' $(T)/pipe-cjson/$$p.virt | tr '\n' ' ')"; \
	    grep -q '^PASSED' $(T)/pipe-cjson/$$p.virt || exit 1; done; fi
	# js.nb (MuJS) as AArch64 code, against the native C's output (tests/pipeline/js.sh)
	sh tests/pipeline/js.sh $(T)/pipe-js
	if [ -f $(T)/pipe-js/js.want ]; then \
	    w=$$(sh tools/pipeline/c2nb.sh --with-mods modules/shell/js.nb); \
	    $(VRUN) $(VT)/pipevirt $$w modules/shell/js.nb $(T)/pipe-js/js.want >$(T)/pipe-js/js.virt 2>&1; \
	    echo "js.nb as AArch64 code: $$(grep -E '^(native|calls):' $(T)/pipe-js/js.virt | tr '\n' ' ')"; \
	    grep -q '^PASSED' $(T)/pipe-js/js.virt || exit 1; fi

clean:
	rm -rf build

# make prove: CBMC checks the rules of the small C every protection rests
# on, every path within the sizes the harness gives (tests/cbmc/*.c).
# Minutes, not seconds: run before each zip and when a checked file
# changes (the To Do list's `prove` keeps it on repeat). Needs cbmc
# (apt install cbmc).
CBMC_FLAGS := --bounds-check --pointer-check --unwind 10 --unwinding-assertions
prove:
	@for f in tests/cbmc/*.c; do \
	  echo "cbmc $$f"; \
	  cbmc $$f $(CBMC_FLAGS) > build/cbmc.log 2>&1; rc=$$?; \
	  grep -E "FAILURE|VERIFICATION" build/cbmc.log; \
	  [ $$rc -eq 0 ] || { echo "prove: $$f FAILED (build/cbmc.log)"; exit 1; }; \
	done
