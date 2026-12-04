# SPDX-License-Identifier: BSD-3-Clause
# Chapter 22 Makefile. Run "source <dpdk-env.sh>" first so that pkg-config
# finds libdpdk.pc. Every program links DPDK statically.
#
#   make            build all labs and the exercise solution
#   make ptype      print both flow-record layouts with gdb 'ptype /o'
#                   (pahole is not installed here; gdb does the same job)

PKGCONF ?= pkg-config

ifneq ($(MAKECMDGOALS),clean)
ifneq ($(shell $(PKGCONF) --exists libdpdk && echo 0),0)
$(error "no installation of DPDK found (is PKG_CONFIG_PATH set?)")
endif
endif

# -g: gdb needs debug info for 'ptype /o' and for readable pmp stacks.
# ALLOW_EXPERIMENTAL_API: rte_power_qos_*, rte_power_set_uncore_env and
# rte_pmu_* are experimental in 26.11 (power_probe.c needs it).
# Note: pkg-config adds -march=native, so __AVX2__/__AVX512F__ are defined
# for the whole file; branch_simd_lab.c still marks each SIMD function with
# __attribute__((target(...))) as a portable build would need.
CFLAGS += -O2 -g -Wall -Wextra -Wno-unused-parameter -DALLOW_EXPERIMENTAL_API \
	  $(shell $(PKGCONF) --cflags libdpdk)
LDLIBS  = $(shell $(PKGCONF) --libs --static libdpdk) -lm

APPS = layout_lab prefetch_lab branch_simd_lab rx_intr power_probe latency_hist
SOLS = mini_l2fwd_prefetch

all: $(APPS) $(SOLS)

%: %.c ch22_stats.h
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

mini_l2fwd_prefetch: solutions/mini_l2fwd_prefetch.c
	$(CC) $(CFLAGS) -I../../10-packet-headers-l2fwd/code $< -o $@ $(LDLIBS)

ptype: layout_lab
	@gdb -batch -nx -ex 'ptype /o struct flow_mixed' -ex 'ptype /o struct flow_hot' ./layout_lab

clean:
	rm -f $(APPS) $(SOLS)

.PHONY: all clean ptype
