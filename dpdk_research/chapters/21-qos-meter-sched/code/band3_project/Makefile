# SPDX-License-Identifier: BSD-3-Clause
# Band 3 project (chapter 21).
#   make        build the reference solution as ./l3fwd_qos
#   make mine   build your own my_l3fwd_qos.c as ./my_l3fwd_qos
PKGCONF ?= pkg-config
# rte_lpm_rcu_qsbr_add() and the RCU defer queue are experimental in 26.11
CFLAGS += -O2 -g -Wall -Wextra -DALLOW_EXPERIMENTAL_API $(shell $(PKGCONF) --cflags libdpdk)
LDLIBS  = $(shell $(PKGCONF) --libs --static libdpdk) -lpthread

all: l3fwd_qos

l3fwd_qos: solution/l3fwd_qos.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

mine: my_l3fwd_qos.c
	$(CC) $(CFLAGS) $< -o my_l3fwd_qos $(LDLIBS)

clean:
	rm -f l3fwd_qos my_l3fwd_qos in.pcap empty.pcap out0.pcap out1.pcap expected.txt

.PHONY: all mine clean
