# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29 - Running DPDK in production. Static link against libdpdk.
#   make            build everything
#   make fuzz       only the sanitizer-built fuzz drivers
#   make EXTRA_CFLAGS="-O1 -Werror -fsanitize=address"   add flags (CI); do NOT
#                   pass CFLAGS=... on the command line: that would REPLACE the
#                   CFLAGS below and drop the pkg-config DPDK include paths.
PKGCONF ?= pkg-config
# plain '=' (not '?='): make's built-in default CC=cc would win over '?='
CC      = gcc
DPDK_CFLAGS := $(shell $(PKGCONF) --cflags libdpdk)
DPDK_LDLIBS := $(shell $(PKGCONF) --libs --static libdpdk)
CFLAGS  += -O2 -g -Wall $(DPDK_CFLAGS) $(EXTRA_CFLAGS)
LDLIBS  += $(DPDK_LDLIBS)
SAN     := -g -O1 -Wall -fsanitize=address,undefined -fno-omit-frame-pointer

APPS = hello_dpdk l3_lite l3_lite_bug mon_app
FUZZ = fuzz_replay fuzz_replay_bug fuzz_replay_odd

all: $(APPS) $(FUZZ)
fuzz: $(FUZZ)

hello_dpdk: hello_dpdk.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)
l3_lite: l3_lite.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)
l3_lite_bug: l3_lite.c
	$(CC) $(CFLAGS) -DBUG=1 $< -o $@ $(LDLIBS)
mon_app: mon_app.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

# gcc ASan + UBSan; replay_main.c drives LLVMFuzzerTestOneInput()
fuzz_replay: fuzz_parse.c replay_main.c fuzz_parse.h
	$(CC) $(SAN) $(DPDK_CFLAGS) fuzz_parse.c replay_main.c -o $@ $(LDLIBS)
fuzz_replay_bug: fuzz_parse.c replay_main.c fuzz_parse.h
	$(CC) $(SAN) -DBUG=1 $(DPDK_CFLAGS) fuzz_parse.c replay_main.c -o $@ $(LDLIBS)
fuzz_replay_odd: fuzz_parse.c replay_main.c fuzz_parse.h
	$(CC) $(SAN) -DODD_SPLIT=1 $(DPDK_CFLAGS) fuzz_parse.c replay_main.c -o $@ $(LDLIBS)

# what you would run with a full clang install (fails here: no runtime)
libfuzzer: fuzz_parse.c
	clang -g -O1 -fsanitize=fuzzer,address,undefined $(DPDK_CFLAGS) fuzz_parse.c \
		-o fuzz_libfuzzer $(LDLIBS)

clean:
	$(RM) $(APPS) $(FUZZ) fuzz_libfuzzer crash.bin *.o

.PHONY: all fuzz libfuzzer clean
