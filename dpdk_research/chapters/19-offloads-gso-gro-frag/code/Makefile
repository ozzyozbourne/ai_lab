# SPDX-License-Identifier: BSD-3-Clause
# Chapter 19 Makefile. Source the course env script first so that pkg-config
# finds libdpdk.pc. Every program links DPDK statically.
#
#   make          build all examples and the exercise solutions
#   make clean

PKGCONF ?= pkg-config

ifneq ($(MAKECMDGOALS),clean)
ifneq ($(shell $(PKGCONF) --exists libdpdk && echo 0),0)
$(error "no installation of DPDK found (is PKG_CONFIG_PATH set?)")
endif
endif

# No -DALLOW_EXPERIMENTAL_API: lib/gro has no experimental symbols, and in
# 26.11 the rte_eth_ip_reassembly_* and buffer-split ptype calls were
# promoted to stable, so every program here builds with stable APIs only.
CFLAGS += -O2 -g -Wall -Wextra \
	  $(shell $(PKGCONF) --cflags libdpdk)
LDLIBS  = $(shell $(PKGCONF) --libs --static libdpdk) -lpthread

APPS = offload_caps txoff rx_cksum gso_gro frag_reasm timesync_probe
SOLS = vlan_tx frag6

all: $(APPS) $(SOLS)

%: %.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

%: solutions/%.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

clean:
	rm -f $(APPS) $(SOLS)

.PHONY: all clean
