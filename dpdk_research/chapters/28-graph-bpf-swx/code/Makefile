# SPDX-License-Identifier: BSD-3-Clause
# Chapter 28 Makefile. "source <dpdk-env.sh>" first so pkg-config finds
# libdpdk.pc. Everything links DPDK statically.
# -DALLOW_EXPERIMENTAL_API: rte_bpf_load_ex/exec_burst_ex/get_jit_ex,
# rte_bpf_eth_rx_install, the graph model/dispatch calls and the whole
# rte_swx_* API are experimental in 26.11.
#
#   make         chapter programs + exercise solutions + dpdk-validate-bpf + t1.o
#   make clean

PKGCONF ?= pkg-config
CC      ?= gcc
CLANG   ?= clang
DPDK_SRC ?= $(error DPDK_SRC is not set: source the DPDK env script)

ifneq ($(MAKECMDGOALS),clean)
ifeq ($(shell $(PKGCONF) --exists libdpdk && echo yes),)
$(error libdpdk not found by pkg-config: source the DPDK env script first)
endif
endif

CFLAGS  += -O2 -g -Wall -Wextra $(shell $(PKGCONF) --cflags libdpdk) -DALLOW_EXPERIMENTAL_API
LDLIBS  += $(shell $(PKGCONF) --libs --static libdpdk)

APPS = graph_mini graph_dispatch bpf_filter swx_run \
       solutions/graph_classcount solutions/bpf_ttl

all: $(APPS) tools/dpdk-validate-bpf t1.o

%: %.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

# bpf_filter.c calls pcap_compile(): libpcap is already in the static
# DPDK link line (net_pcap and rte_bpf_convert need it).

# dpdk-validate-bpf is not installed: build it from app/validate-bpf. It
# uses internal lib/bpf headers, hence ALLOW_INTERNAL_API and -I lib/bpf.
tools/dpdk-validate-bpf: $(wildcard $(DPDK_SRC)/app/validate-bpf/*.c)
	@mkdir -p tools
	$(CC) -O2 -DALLOW_EXPERIMENTAL_API -DALLOW_INTERNAL_API -I$(DPDK_SRC)/lib/bpf \
		$(shell $(PKGCONF) --cflags libdpdk) $^ -o $@ $(LDLIBS)

# examples/bpf/t1.c includes <stdint.h> and <netinet/*.h>: clang -target bpf
# needs the x86-64 multiarch include dir and __x86_64__, or it looks for
# gnu/stubs-32.h / bits/libc-header-start.h and fails.
t1.o: $(DPDK_SRC)/examples/bpf/t1.c
	$(CLANG) -O2 -target bpf -D__x86_64__ -I/usr/include/x86_64-linux-gnu -c $< -o $@

clean:
	$(RM) $(APPS) tools/dpdk-validate-bpf t1.o
	$(RM) -r swx/gen

.PHONY: all clean
