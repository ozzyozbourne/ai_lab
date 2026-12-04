/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 29: fuzz_parse.c - a packet parser written for hostile input, and
 * the fuzz target that attacks it.
 *
 * parse_pkt() is the kind of header walker every DPDK app has (ch10): it
 * follows Ethernet -> up to two VLAN tags -> IPv4 or IPv6 (+ extension
 * headers) -> UDP or TCP. Every header is read with rte_pktmbuf_read(), which
 *   - returns a pointer into the mbuf when the bytes are contiguous,
 *   - copies them into a stack buffer when they straddle two segments,
 *   - returns NULL when the packet is too short.
 * So the parser never trusts a length field it has not checked against the
 * real packet length (rte_pktmbuf_pkt_len), and chained mbufs just work.
 *
 * Build with -DBUG=1 to get the classic mistake instead: trust the IPv4 IHL
 * field and read the UDP ports with rte_pktmbuf_mtod_offset(). ASan catches
 * the out-of-bounds read the first time a mutated IHL points past the data.
 *
 * LLVMFuzzerTestOneInput() is the standard libFuzzer entry point. Here it is
 * driven by replay_main.c (gcc + ASan/UBSan) because the clang fuzzer runtime
 * is not installed on this machine; with it, the same file links unchanged:
 *     clang -g -O1 -fsanitize=fuzzer,address,undefined fuzz_parse.c ...
 *
 * No EAL is needed: the target builds "fake" mbufs on the heap, each segment
 * malloc()ed with exactly its data size so ASan sees every overread.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <rte_mbuf.h>
#include <rte_ether.h>
#include <rte_ip4.h>
#include <rte_ip6.h>
#include <rte_udp.h>
#include <rte_tcp.h>
#include <rte_net.h>

#include "fuzz_parse.h"

#ifndef BUG
#define BUG 0
#endif
#ifndef ODD_SPLIT
#define ODD_SPLIT 0
#endif

/* Read 'len' bytes at 'off' or fail the parse: the only way headers are read. */
#define READ_HDR(m, off, len, buf, out) ({                              \
	const void *_p = rte_pktmbuf_read((m), (off), (len), (buf));     \
	if (_p == NULL) { (out)->err = PERR_TRUNC; return (out)->err; }  \
	_p; })

static int
parse_l4(const struct rte_mbuf *m, uint32_t off, uint32_t l3_end, uint8_t proto,
	 struct pkt_info *pi)
{
	pi->l4_proto = proto;
	if (proto == IPPROTO_UDP) {
		struct rte_udp_hdr ub;
		const struct rte_udp_hdr *u = READ_HDR(m, off, sizeof(ub), &ub, pi);
		uint16_t ulen = rte_be_to_cpu_16(u->dgram_len);

		/* the UDP length must cover its header and fit in the IP payload */
		if (ulen < sizeof(*u) || off + ulen > l3_end)
			return pi->err = PERR_L4LEN;
		pi->path |= PATH_UDP;
		pi->sport = rte_be_to_cpu_16(u->src_port);
		pi->dport = rte_be_to_cpu_16(u->dst_port);
		pi->l4_len = sizeof(*u);
	} else if (proto == IPPROTO_TCP) {
		struct rte_tcp_hdr tb;
		const struct rte_tcp_hdr *t = READ_HDR(m, off, sizeof(tb), &tb, pi);
		uint32_t doff = (t->data_off >> 4) * 4u;

		/* data offset: at least 20 bytes, and inside the IP payload */
		if (doff < sizeof(*t) || off + doff > l3_end)
			return pi->err = PERR_L4LEN;
		if (doff > sizeof(*t))
			pi->path |= PATH_TCPOPT;
		pi->path |= PATH_TCP;
		pi->sport = rte_be_to_cpu_16(t->src_port);
		pi->dport = rte_be_to_cpu_16(t->dst_port);
		pi->l4_len = doff;
	} else {
		pi->path |= PATH_OTHER_L4;
		return PERR_OK;
	}
	pi->payload_len = l3_end - off - pi->l4_len;
	return PERR_OK;
}

static int
parse_ipv4(const struct rte_mbuf *m, uint32_t off, struct pkt_info *pi)
{
	struct rte_ipv4_hdr ib;
	const struct rte_ipv4_hdr *ip = READ_HDR(m, off, sizeof(ib), &ib, pi);
	uint32_t ihl = (ip->version_ihl & RTE_IPV4_HDR_IHL_MASK) * RTE_IPV4_IHL_MULTIPLIER;
	uint32_t tot = rte_be_to_cpu_16(ip->total_length);

	if ((ip->version_ihl >> 4) != 4)
		return pi->err = PERR_VERSION;
#if BUG
	/* BUG: trusts IHL and the first segment. A real-world classic. */
	if (ip->next_proto_id == IPPROTO_UDP) {
		const struct rte_udp_hdr *u =
			rte_pktmbuf_mtod_offset(m, const struct rte_udp_hdr *, off + ihl);
		pi->sport = rte_be_to_cpu_16(u->src_port);   /* may read past the end */
	}
#endif
	/* IHL is a 4-bit count of 32-bit words: 5..15 is legal */
	if (ihl < sizeof(*ip))
		return pi->err = PERR_IHL;
	/* total_length must cover the header and must not exceed the frame
	 * (it may be shorter: Ethernet pads small frames to 60 bytes) */
	if (tot < ihl || off + tot > rte_pktmbuf_pkt_len(m))
		return pi->err = PERR_TOTLEN;
	if (ihl > sizeof(*ip))
		pi->path |= PATH_IP4OPT;
	pi->path |= PATH_IPV4;
	pi->l3_len = ihl;
	/* only the first fragment carries the L4 header */
	if (rte_be_to_cpu_16(ip->fragment_offset) & RTE_IPV4_HDR_OFFSET_MASK) {
		pi->path |= PATH_FRAG;
		return PERR_OK;
	}
	return parse_l4(m, off + ihl, off + tot, ip->next_proto_id, pi);
}

static int
parse_ipv6(const struct rte_mbuf *m, uint32_t off, struct pkt_info *pi)
{
	struct rte_ipv6_hdr hb;
	const struct rte_ipv6_hdr *ip6 = READ_HDR(m, off, sizeof(hb), &hb, pi);
	uint32_t end = off + sizeof(*ip6) + rte_be_to_cpu_16(ip6->payload_len);
	uint8_t nh = ip6->proto;
	int i;

	if ((rte_be_to_cpu_32(ip6->vtc_flow) >> 28) != 6)
		return pi->err = PERR_VERSION;
	if (end > rte_pktmbuf_pkt_len(m))
		return pi->err = PERR_TOTLEN;
	pi->path |= PATH_IPV6;
	off += sizeof(*ip6);
	/* walk at most 8 extension headers: a chain of thousands is an attack */
	for (i = 0; i < 8; i++) {
		uint8_t eb[2];
		const uint8_t *e;

		if (nh != IPPROTO_HOPOPTS && nh != IPPROTO_ROUTING &&
		    nh != IPPROTO_DSTOPTS)
			break;
		e = READ_HDR(m, off, 2, eb, pi);
		pi->path |= PATH_IP6EXT;
		nh = e[0];
		off += (e[1] + 1u) * 8u;      /* length in 8-byte units, minus one */
		if (off > end)
			return pi->err = PERR_TOTLEN;
	}
	if (i == 8)
		return pi->err = PERR_EXTCHAIN;
	pi->l3_len = off - pi->l2_len;
	return parse_l4(m, off, end, nh, pi);
}

int
parse_pkt(const struct rte_mbuf *m, struct pkt_info *pi)
{
	struct rte_ether_hdr eb;
	const struct rte_ether_hdr *eh;
	uint32_t off = sizeof(*eh);
	uint16_t type;

	memset(pi, 0, sizeof(*pi));
	eh = READ_HDR(m, 0, sizeof(eb), &eb, pi);
	type = eh->ether_type;
	/* up to two VLAN tags (802.1Q, or 802.1ad outer + 802.1Q inner) */
	while ((type == RTE_BE16(RTE_ETHER_TYPE_VLAN) ||
		type == RTE_BE16(RTE_ETHER_TYPE_QINQ)) && pi->vlans < 2) {
		struct rte_vlan_hdr vb;
		const struct rte_vlan_hdr *vh = READ_HDR(m, off, sizeof(vb), &vb, pi);

		type = vh->eth_proto;
		off += sizeof(*vh);
		pi->vlans++;
		pi->path |= PATH_VLAN;
	}
	pi->l2_len = off;
	if (type == RTE_BE16(RTE_ETHER_TYPE_IPV4))
		return parse_ipv4(m, off, pi);
	if (type == RTE_BE16(RTE_ETHER_TYPE_IPV6))
		return parse_ipv6(m, off, pi);
	pi->path |= PATH_OTHER_L2;
	return PERR_OK;
}

/* ---------------------------------------------------------------- target */

/* Build a chain of up to 3 heap "mbufs" holding data[0..size). Each segment's
 * buffer is malloc()ed with exactly its length: one byte past it is a
 * heap-buffer-overflow for ASan. The invariant rte_pktmbuf_read relies on is
 * kept: sum(data_len) == pkt_len of the first segment. */
static struct rte_mbuf *
fake_chain(const uint8_t *data, size_t size, unsigned int nsegs)
{
	struct rte_mbuf *head = NULL, *prev = NULL;
	size_t done = 0;

	for (unsigned int s = 0; s < nsegs; s++) {
		size_t len = (s == nsegs - 1) ? size - done : (size - done) / 2;
		/* Keep the address parity of the packet offset, as real mbufs
		 * do (data starts at an even headroom, segments are even-sized):
		 * DPDK header structs are 2-byte aligned and UBSan flags
		 * misaligned access. Build with -DODD_SPLIT=1 to see it. */
		uint16_t lead = ODD_SPLIT ? 0 : (done & 1);
		struct rte_mbuf *m = calloc(1, sizeof(*m));
		uint8_t *buf = malloc(lead + (len ? len : 1));

		memcpy(buf + lead, data + done, len);
		m->buf_addr = buf;
		m->buf_len = (uint16_t)(lead + len);
		m->data_off = lead;
		m->data_len = (uint16_t)len;
		m->nb_segs = 1;
		if (prev == NULL)
			head = m;
		else
			prev->next = m;
		prev = m;
		done += len;
	}
	head->pkt_len = (uint32_t)size;
	head->nb_segs = (uint16_t)nsegs;
	return head;
}

static void
free_chain(struct rte_mbuf *m)
{
	while (m != NULL) {
		struct rte_mbuf *n = m->next;
		free(m->buf_addr);
		free(m);
		m = n;
	}
}

uint32_t fuzz_last_path;   /* read by replay_main.c as cheap "coverage" */
int fuzz_last_err;

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	struct pkt_info pi;
	struct rte_net_hdr_lens hl;
	struct rte_mbuf *m;
	unsigned int nsegs;

	/* byte 0 is not packet data: it picks the segmentation (1..3 segs) */
	if (size < 1 || size > 9000)
		return 0;
	nsegs = 1 + data[0] % 3;
	data++;
	size--;
	if (size < nsegs)
		nsegs = 1;
	m = fake_chain(data, size, nsegs);

	fuzz_last_err = parse_pkt(m, &pi);
	fuzz_last_path = pi.path | (nsegs > 1 ? PATH_CHAINED : 0);
	/* DPDK's own software parser gets the same hostile input */
	(void)rte_net_get_ptype(m, &hl, RTE_PTYPE_ALL_MASK);

	free_chain(m);
	return 0;
}
