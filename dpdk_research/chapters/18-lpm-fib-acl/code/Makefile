# SPDX-License-Identifier: BSD-3-Clause
# Chapter 18 Makefile. Run "source <dpdk-env.sh>" first so that pkg-config
# finds libdpdk.pc and DPDK_SRC points to the 26.11 source tree.
#
#   make          build the chapter programs, the exercise solutions and
#                 dpdk-test-fib / dpdk-test-acl (built from $DPDK_SRC/app)
#   make clean

PKGCONF ?= pkg-config

ifneq ($(shell $(PKGCONF) --exists libdpdk && echo 0),0)
$(error "no installation of DPDK found (is PKG_CONFIG_PATH set?)")
endif

# ALLOW_EXPERIMENTAL_API: rte_fib_rcu_qsbr_add() is experimental in 26.11.
CFLAGS += -O2 -g -Wall -Wextra -DALLOW_EXPERIMENTAL_API $(shell $(PKGCONF) --cflags libdpdk)
LDLIBS  = $(shell $(PKGCONF) --libs --static libdpdk) -lpthread

APPS  = dir24_visual lpm_fib acl_5tuple route_update_rcu
SOLS  = routes100k dns_acl rib_walk
TOOLS = dpdk-test-fib dpdk-test-acl

all: $(APPS) $(SOLS) $(TOOLS)

%: %.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

%: solutions/%.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

# The DPDK build here enabled only a few apps, so the two benchmark tools are
# compiled straight from their single source file. test-fib includes
# rte_os_shim.h, which lives in lib/eal/linux/include (not installed).
ifeq ($(DPDK_SRC),)
$(TOOLS):
	@echo "DPDK_SRC is not set: cannot build $@"; false
else
dpdk-test-fib: $(DPDK_SRC)/app/test-fib/main.c
	$(CC) -O2 -Wall -DALLOW_EXPERIMENTAL_API -I$(DPDK_SRC)/lib/eal/linux/include \
		$(shell $(PKGCONF) --cflags libdpdk) $< -o $@ $(LDLIBS)

dpdk-test-acl: $(DPDK_SRC)/app/test-acl/main.c
	$(CC) -O2 -Wall -DALLOW_EXPERIMENTAL_API \
		$(shell $(PKGCONF) --cflags libdpdk) $< -o $@ $(LDLIBS)
endif

clean:
	rm -f $(APPS) $(SOLS) $(TOOLS) *.pcap acl_big_rule acl_big_trace

.PHONY: all clean
