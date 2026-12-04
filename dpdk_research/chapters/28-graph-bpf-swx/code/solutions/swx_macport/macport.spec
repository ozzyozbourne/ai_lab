; SPDX-License-Identifier: BSD-3-Clause
; Exercise 3 (medium): l2fwd plus an exact-match table, keyed on the input
; port, whose action rewrites the Ethernet destination MAC.

struct ethernet_h {
	bit<48> dst_addr
	bit<48> src_addr
	bit<16> ethertype
}

header ethernet instanceof ethernet_h

struct metadata_t {
	bit<32> port
}

metadata instanceof metadata_t

struct set_dmac_args_t {
	bit<48> dmac
}

action set_dmac args instanceof set_dmac_args_t {
	mov h.ethernet.dst_addr t.dmac
	return
}

action keep args none {
	return
}

// every key field "exact" -> exact-match (hash) table type
table port_mac {
	key {
		m.port exact
	}

	actions {
		set_dmac
		keep
	}

	default_action keep args none

	size 16
}

apply {
	rx m.port
	extract h.ethernet
	table port_mac
	xor m.port 1
	emit h.ethernet
	tx m.port
}
