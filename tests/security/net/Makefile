# tests/security/net: net/neos_net.c, lwIP and Mbed TLS on the host with
# ASan and UBSan. Run from the repository root:
#   make -f tests/security/net/Makefile          (builds into build/secnet)
#   make -f tests/security/net/Makefile run      (scenarios + a bounded fuzz run)
S      := tests/security/net
O      := build/secnet
CC     := gcc
SAN    := -fsanitize=address,undefined -fno-omit-frame-pointer
INC    := -I. -Ikernel -Inb -Ihost -Ilib \
          -Ithird_party/lwip/src/include -Ithird_party/lwip/port \
          -Ithird_party/mbedtls -Ithird_party/mbedtls/include -Ithird_party/mbedtls/library \
          -DMBEDTLS_CONFIG_FILE='"neos_config.h"'
CFLAGS := -O1 -g -w $(SAN) $(INC)
LWIP_SRCS := $(wildcard third_party/lwip/src/core/*.c third_party/lwip/src/core/ipv4/*.c) third_party/lwip/src/netif/ethernet.c
MBED_SRCS := $(wildcard third_party/mbedtls/library/*.c)
NB_SRCS   := nb/nb_parse.c nb/nb_emit_bytecode.c nb/nb_interp.c
LIB_OBJS  := $(patsubst %.c,$(O)/%.o,$(LWIP_SRCS) $(MBED_SRCS) $(NB_SRCS))
DEPS      := $(S)/glue.c $(S)/glue.h net/neos_net.c $(O)/libsec.a

all: $(O)/scenarios $(O)/fuzz $(O)/tlsread

$(O)/%.o: %.c
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) -c $< -o $@

$(O)/libsec.a: $(LIB_OBJS)
	@rm -f $@; ar rcs $@ $^

$(O)/%: $(S)/%.c $(DEPS)
	$(CC) $(CFLAGS) -o $@ $< $(S)/glue.c $(S)/glue_clock.c net/ca_roots.c $(O)/libsec.a -lm

run: all
	ASAN_OPTIONS=detect_leaks=0 $(O)/scenarios
	ASAN_OPTIONS=detect_leaks=0 $(O)/fuzz 1 20000
.PHONY: all run
