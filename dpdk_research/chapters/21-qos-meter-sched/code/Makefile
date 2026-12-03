# SPDX-License-Identifier: BSD-3-Clause
# Chapter 21 Makefile. Run "source <dpdk-env.sh>" first so that pkg-config
# finds libdpdk.pc.
#
#   make          build the chapter programs and the exercise solutions
#   make clean
#
# The band 3 project has its own Makefile in band3_project/.

PKGCONF ?= pkg-config

ifneq ($(shell $(PKGCONF) --exists libdpdk && echo 0),0)
$(error "no installation of DPDK found (is PKG_CONFIG_PATH set?)")
endif

# rte_mtr and rte_tm are stable APIs in 26.11; ALLOW_EXPERIMENTAL_API is
# only here so that the same flags work for every program of the chapter.
CFLAGS += -O2 -g -Wall -Wextra -DALLOW_EXPERIMENTAL_API $(shell $(PKGCONF) --cflags libdpdk)
LDLIBS  = $(shell $(PKGCONF) --libs --static libdpdk) -lpthread -lm

APPS = meter_demo policer sched_mini red_curve qos_caps
SOLS = policer_aware sched_pipe0x2 wred_colors

all: $(APPS) $(SOLS)

%: %.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

%: solutions/%.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

clean:
	rm -f $(APPS) $(SOLS) *.pcap

.PHONY: all clean
