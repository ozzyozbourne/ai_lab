; SPDX-License-Identifier: BSD-3-Clause
; Chapter 28: a tiny IPv4 router written in the SWX pipeline language.
; Parse Ethernet + IPv4, longest-prefix-match on the IPv4 destination,
; the action rewrites the destination MAC, decrements the TTL (with an
; incremental checksum update) and picks the output port. Misses and
; non-IPv4 frames are dropped (sent to the implicit drop port).

//
// Headers: struct types, then header instances.
//
struct ethernet_h {
	bit<48> dst_addr
	bit<48> src_addr
	bit<16> ethertype
}

struct ipv4_h {
	bit<8> ver_ihl
	bit<8> diffserv
	bit<16> total_len
	bit<16> identification
	bit<16> flags_offset
	bit<8> ttl
	bit<8> protocol
	bit<16> hdr_checksum
	bit<32> src_addr
	bit<32> dst_addr
}

header ethernet instanceof ethernet_h
header ipv4 instanceof ipv4_h

//
// Per-packet metadata (scratch space, never emitted).
//
struct metadata_t {
	bit<32> port_in
	bit<32> port_out
}

metadata instanceof metadata_t

//
// Actions: the table entry supplies the arguments (t.*).
//
struct fwd_args_t {
	bit<48> dmac
	bit<32> port
}

action fwd args instanceof fwd_args_t {
	mov h.ethernet.dst_addr t.dmac
	cksub h.ipv4.hdr_checksum h.ipv4.ttl
	sub h.ipv4.ttl 0x1
	ckadd h.ipv4.hdr_checksum h.ipv4.ttl
	mov m.port_out t.port
	return
}

action drop args none {
	drop
}

//
// Table: one LPM key -> wildcard-match table type.
//
table route {
	key {
		h.ipv4.dst_addr lpm
	}

	actions {
		fwd
		drop
	}

	default_action drop args none

	size 1024
}

//
// The pipeline program (the "main" of every packet).
//
apply {
	rx m.port_in
	extract h.ethernet
	jmpneq NOT_IPV4 h.ethernet.ethertype 0x0800
	extract h.ipv4
	table route
	emit h.ethernet
	emit h.ipv4
	tx m.port_out
	NOT_IPV4 : drop
}
