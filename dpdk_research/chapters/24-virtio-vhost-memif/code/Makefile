# SPDX-License-Identifier: BSD-3-Clause
# Chapter 24 Makefile. Run "source <dpdk-env.sh>" first so that pkg-config
# finds libdpdk.pc. Every program links DPDK statically.
#
#   vhostapp          raw librte_vhost echo backend
#   vhostapp_tel      the same with the /vhostapp/stats telemetry command
#                     (exercise 1 solution, -DVHOSTAPP_TELEMETRY)
#   desc_status_vhost descriptor status / queue info on net_vhost and
#                     virtio_user (one binary, behaviour picked by the driver)

PKGCONF ?= pkg-config
CC      ?= gcc

ifneq ($(MAKECMDGOALS),clean)
ifeq ($(shell $(PKGCONF) --exists libdpdk && echo yes),)
$(error libdpdk not found by pkg-config: source the DPDK env script first)
endif
endif

DPDK_CFLAGS := $(shell $(PKGCONF) --cflags libdpdk 2>/dev/null)
DPDK_LDLIBS := $(shell $(PKGCONF) --libs --static libdpdk 2>/dev/null)

# No -DALLOW_EXPERIMENTAL_API: every call used here is stable API in 26.11
# (in rte_vhost.h only rte_vhost_notify_guest is __rte_experimental).
CFLAGS += -O2 -g -Wall $(DPDK_CFLAGS)
LDLIBS += $(DPDK_LDLIBS)

APPS = vhostapp vhostapp_tel desc_status_vhost

all: $(APPS)

vhostapp: vhostapp.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

vhostapp_tel: vhostapp.c
	$(CC) $(CFLAGS) -DVHOSTAPP_TELEMETRY $< -o $@ $(LDLIBS)

desc_status_vhost: desc_status_vhost.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

clean:
	$(RM) $(APPS)

.PHONY: all clean
