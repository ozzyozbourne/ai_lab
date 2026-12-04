# SPDX-License-Identifier: BSD-3-Clause
# Chapter 26 Makefile. Run "source <dpdk-env.sh>" first so that pkg-config
# finds libdpdk.pc and DPDK_SRC points to the DPDK 26.11 source tree.
#
#   make          build the chapter programs, the exercise solutions and
#                 dpdk-test-sad (compiled from $DPDK_SRC/app/test-sad)
#   make clean

PKGCONF ?= pkg-config

ifneq ($(shell $(PKGCONF) --exists libdpdk && echo 0),0)
$(error "no installation of DPDK found (is PKG_CONFIG_PATH set?)")
endif

# ALLOW_EXPERIMENTAL_API: a few cryptodev/eventdev calls used here
# (e.g. rte_cryptodev_add_enq_callback) are still experimental in 26.11.
CFLAGS += -O2 -g -Wall -Wextra -DALLOW_EXPERIMENTAL_API $(shell $(PKGCONF) --cflags libdpdk)
LDLIBS  = $(shell $(PKGCONF) --libs --static libdpdk) -lpthread

APPS  = crypto_caps aes_cbc_hmac aes_gcm asym_modexp ipsec_sad ipsec_esp crypto_event_adapter
SOLS  = aes_ctr_inplace gcm_burst32
TOOLS = dpdk-test-sad

all: $(APPS) $(SOLS) $(TOOLS)

%: %.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

%: solutions/%.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

# The DPDK build here did not enable app/test-sad, so the benchmark is
# compiled straight from its single source file (same recipe as ch18's
# dpdk-test-acl).
ifeq ($(DPDK_SRC),)
$(TOOLS):
	@echo "DPDK_SRC is not set: cannot build $@"; false
else
dpdk-test-sad: $(DPDK_SRC)/app/test-sad/main.c
	$(CC) -O2 -DALLOW_EXPERIMENTAL_API \
		$(shell $(PKGCONF) --cflags libdpdk) $< -o $@ $(LDLIBS)
endif

clean:
	rm -f $(APPS) $(SOLS) $(TOOLS)

.PHONY: all clean
