# SPDX-License-Identifier: BSD-3-Clause
# Chapter 25 Makefile. Run "source <dpdk-env.sh>" first so that pkg-config
# finds libdpdk.pc. Every program links DPDK statically.
# -DALLOW_EXPERIMENTAL_API: the vector adapter, preschedule and the
# dispatcher are still experimental APIs in 26.11.

PKGCONF ?= pkg-config
CC      ?= gcc

ifneq ($(MAKECMDGOALS),clean)
ifeq ($(shell $(PKGCONF) --exists libdpdk && echo yes),)
$(error libdpdk not found by pkg-config: source the DPDK env script first)
endif
endif

CFLAGS  += -O2 -g -Wall -Wextra $(shell $(PKGCONF) --cflags libdpdk) -DALLOW_EXPERIMENTAL_API
LDLIBS  += $(shell $(PKGCONF) --libs --static libdpdk)

APPS = event_caps event_sw_atomic event_pipeline event_timer_demo \
       solutions/missing_release

all: $(APPS)

%: %.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

clean:
	$(RM) $(APPS)

.PHONY: all clean
