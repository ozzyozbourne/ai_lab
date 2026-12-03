# SPDX-License-Identifier: BSD-3-Clause
# Chapter 23 Makefile. Run "source <dpdk-env.sh>" first so that pkg-config
# finds libdpdk.pc and DPDK_SRC points at the DPDK 26.11 source tree.
# Every program links DPDK statically.
#
# my_pmd (net_toy) is a driver, so it needs driver-side headers that are
# NOT installed: ethdev_driver.h, ethdev_vdev.h (lib/ethdev),
# bus_vdev_driver.h (drivers/bus/vdev) and dev_driver.h (lib/eal/include),
# plus -DALLOW_INTERNAL_API for the __rte_internal functions they declare
# (rte_eth_dev_allocate, rte_eth_dev_probing_finish, rte_vdev_register...).

PKGCONF ?= pkg-config
CC      ?= gcc

ifneq ($(MAKECMDGOALS),clean)
ifeq ($(shell $(PKGCONF) --exists libdpdk && echo yes),)
$(error libdpdk not found by pkg-config: source the DPDK env script first)
endif
ifeq ($(DPDK_SRC),)
$(error DPDK_SRC is not set (needed for the internal driver headers))
endif
endif

DPDK_CFLAGS := $(shell $(PKGCONF) --cflags libdpdk 2>/dev/null)
DPDK_LDLIBS := $(shell $(PKGCONF) --libs --static libdpdk 2>/dev/null)

CFLAGS  += -O2 -g -Wall -Wextra $(DPDK_CFLAGS) -DALLOW_EXPERIMENTAL_API
DRV_CFLAGS = -DALLOW_INTERNAL_API -I$(DPDK_SRC)/lib/ethdev \
	     -I$(DPDK_SRC)/drivers/bus/vdev -I$(DPDK_SRC)/lib/eal/include
LDLIBS  += $(DPDK_LDLIBS)

APPS = desc_ring_sim my_pmd my_pmd_xstats knobs_probe

all: $(APPS)

desc_ring_sim: desc_ring_sim.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

knobs_probe: knobs_probe.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

my_pmd: my_pmd.c
	$(CC) $(CFLAGS) $(DRV_CFLAGS) $< -o $@ $(LDLIBS)

# exercise 1 solution: the same driver with xstats callbacks compiled in
my_pmd_xstats: my_pmd.c
	$(CC) $(CFLAGS) $(DRV_CFLAGS) -DTOY_XSTATS $< -o $@ $(LDLIBS)

clean:
	$(RM) $(APPS)

.PHONY: all clean
