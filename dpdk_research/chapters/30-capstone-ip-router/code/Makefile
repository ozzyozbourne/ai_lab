# SPDX-License-Identifier: BSD-3-Clause
# Chapter 30 capstone. Run "source <dpdk-env.sh>" first so that pkg-config
# finds libdpdk.pc. Every program links DPDK statically. No experimental
# API is used, so no -DALLOW_EXPERIMENTAL_API.

PKGCONF ?= pkg-config

ifneq ($(MAKECMDGOALS),clean)
ifneq ($(shell $(PKGCONF) --exists libdpdk && echo 0),0)
$(error "no installation of DPDK found (is PKG_CONFIG_PATH set?)")
endif
endif

CFLAGS += -O2 -g -Wall -Wextra $(shell $(PKGCONF) --cflags libdpdk)
LDLIBS  = $(shell $(PKGCONF) --libs --static libdpdk) -lpthread

APPS = responder responder_plus router router_mq
SOLS = router_ex1 router_ex2

all: $(APPS)

responder responder_plus: %: %.c cap.h
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

router: router.c cap.h
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

# stage 4 = router.c with -DROUTER_MQ (router_mq.c is that one #define)
router_mq: router_mq.c router.c cap.h
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

# exercise solutions: router.c + a patch, built from a scratch copy
solutions: $(SOLS)
router_ex%: router.c cap.h solutions/ex%.patch
	rm -rf .ex$* && mkdir .ex$* && cp router.c cap.h .ex$*/
	patch -s -d .ex$* -p1 < solutions/ex$*.patch
	$(CC) $(CFLAGS) .ex$*/router.c -o $@ $(LDLIBS)
	rm -rf .ex$*

clean:
	rm -rf $(APPS) $(SOLS) .ex* *.o

.PHONY: all clean solutions
