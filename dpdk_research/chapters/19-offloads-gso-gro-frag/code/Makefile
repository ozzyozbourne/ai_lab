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

# ALLOW_EXPERIMENTAL_API: rte_gro_ctx_create/rte_gro_reassemble/
# rte_gro_timeout_flush and the ip_reassembly ethdev calls are experimental.
CFLAGS += -O2 -g -Wall -Wextra -DALLOW_EXPERIMENTAL_API \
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
