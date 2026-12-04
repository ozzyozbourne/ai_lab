# SPDX-License-Identifier: BSD-3-Clause
# Chapter 27 Makefile. Run "source <dpdk-env.sh>" first so that pkg-config
# finds libdpdk.pc. Every program links DPDK statically.
# -DALLOW_EXPERIMENTAL_API: rte_bbdev_queue_stats_get, the dmadev access pair
# group calls, rte_gpu_* and the rte_ml_io_* helpers are experimental in 26.11.
#
#   make          build the chapter programs and the exercise solutions
#   make tools    build dpdk-test-dma-perf and dpdk-test-compress-perf from
#                 $(DPDK_SRC)/app (they are not part of the installed tools)

PKGCONF ?= pkg-config
CC      ?= gcc

ifneq ($(MAKECMDGOALS),clean)
ifeq ($(shell $(PKGCONF) --exists libdpdk && echo yes),)
$(error libdpdk not found by pkg-config: source the DPDK env script first)
endif
endif

CFLAGS  += -O2 -g -Wall -Wextra $(shell $(PKGCONF) --cflags libdpdk) -DALLOW_EXPERIMENTAL_API
LDLIBS  += $(shell $(PKGCONF) --libs --static libdpdk)

APPS = comp_roundtrip dma_copy dma_adapter bbdev_null ml_quantize census \
       solutions/two_vchans solutions/dma_payload
TOOLS = tools/dpdk-test-dma-perf tools/dpdk-test-compress-perf

all: $(APPS)

%: %.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

tools: $(TOOLS)

# Multi-file apps: compile all their .c files in one gcc call (no meson).
tools/dpdk-test-dma-perf: $(wildcard $(DPDK_SRC)/app/test-dma-perf/*.c)
	@mkdir -p tools
	$(CC) -O2 -DALLOW_EXPERIMENTAL_API $(shell $(PKGCONF) --cflags libdpdk) $^ -o $@ $(LDLIBS)

tools/dpdk-test-compress-perf: $(wildcard $(DPDK_SRC)/app/test-compress-perf/*.c)
	@mkdir -p tools
	$(CC) -O2 -DALLOW_EXPERIMENTAL_API $(shell $(PKGCONF) --cflags libdpdk) $^ -o $@ $(LDLIBS)

clean:
	$(RM) $(APPS) $(TOOLS)

.PHONY: all tools clean
