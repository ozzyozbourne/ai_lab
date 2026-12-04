# SPDX-License-Identifier: BSD-3-Clause
# Chapter 17 Makefile. Source the course env script first so that pkg-config
# finds libdpdk.pc (and DPDK_SRC is set). Every program links DPDK statically.
#
#   make          build all examples and the exercise solutions
#   make clean

PKGCONF ?= pkg-config

ifneq ($(MAKECMDGOALS),clean)
ifneq ($(shell $(PKGCONF) --exists libdpdk && echo 0),0)
$(error "no installation of DPDK found (is PKG_CONFIG_PATH set?)")
endif
endif

# ALLOW_EXPERIMENTAL_API: rte_hash_rcu_qsbr_dq_reclaim() (hash_rcu.c) is
# still experimental in 26.11.
CFLAGS += -O2 -g -Wall -Wextra -DALLOW_EXPERIMENTAL_API \
	  $(shell $(PKGCONF) --cflags libdpdk)
LDLIBS  = $(shell $(PKGCONF) --libs --static libdpdk) -lpthread

APPS = hash_fill flow_table hash_rcu efd_member zero_key
SOLS = flow_aging cuckoo_xray

all: $(APPS) $(SOLS)

%: %.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

flow_aging: solutions/flow_aging.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

# cuckoo_xray reads the PRIVATE header lib/hash/rte_cuckoo_hash.h from the
# DPDK source tree (learning tool only, see the comment in the source).
cuckoo_xray: solutions/cuckoo_xray.c
	$(CC) $(CFLAGS) -I$(DPDK_SRC)/lib/hash $< -o $@ $(LDLIBS)

clean:
	rm -f $(APPS) $(SOLS) flows.pcap

.PHONY: all clean
