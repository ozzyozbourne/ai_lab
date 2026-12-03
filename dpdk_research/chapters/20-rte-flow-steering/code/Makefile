# SPDX-License-Identifier: BSD-3-Clause
# Chapter 20 Makefile. Source the course env script first so that pkg-config
# finds libdpdk.pc. Every program links DPDK statically.
#
#   make          build all examples and the exercise solutions
#   make clean
#
# No -DALLOW_EXPERIMENTAL_API: the whole rte_flow API (including the
# template/async functions and rte_flow_conv) is stable in 26.11.

PKGCONF ?= pkg-config

ifneq ($(MAKECMDGOALS),clean)
ifneq ($(shell $(PKGCONF) --exists libdpdk && echo 0),0)
$(error "no installation of DPDK found (is PKG_CONFIG_PATH set?)")
endif
endif

CFLAGS += -O2 -g -Wall $(shell $(PKGCONF) --cflags libdpdk)
LDLIBS  = $(shell $(PKGCONF) --libs --static libdpdk)

APPS = flow_validate flow_steer_sw switch_probe flow_caps
SOLS = flow_steer_mark template_sketch tap_items

all: $(APPS) $(SOLS)

%: %.c flow_common.h
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

flow_steer_mark: solutions/flow_steer_mark.c flow_steer_sw.c flow_common.h
	$(CC) $(CFLAGS) -I. $< -o $@ $(LDLIBS)

tap_items: solutions/tap_items.c flow_common.h
	$(CC) $(CFLAGS) -I. $< -o $@ $(LDLIBS)

template_sketch: solutions/template_sketch.c flow_common.h
	$(CC) $(CFLAGS) -I. $< -o $@ $(LDLIBS)

clean:
	rm -f $(APPS) $(SOLS) flows.pcap

.PHONY: all clean
