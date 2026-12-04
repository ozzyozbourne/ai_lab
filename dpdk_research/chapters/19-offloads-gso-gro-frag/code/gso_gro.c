/* SPDX-License-Identifier: BSD-3-Clause
 *
 * gso_gro.c - Chapter 19: software segmentation (GSO) and merging (GRO).
 *
 * Part 1  rte_gso_segment(): one 8054-byte TCP/IPv4 packet becomes MSS-sized
 *         segments. Each segment = a small DIRECT mbuf holding a copy of the
 *         headers + an INDIRECT mbuf pointing at a slice of the original
 *         payload (zero copy), so the original's refcnt goes up.
 * Part 2  rte_gro_reassemble_burst() (lightweight mode): the segments, given
 *         in a shuffled order inside one burst: in order they merge back into one
 *         packet; shuffled, into fewer packets (each segment merges with
 *         at most one neighbour already in the table).
 * Part 3  heavyweight mode: a GRO context that keeps packets across calls,
 *         a flow with a missing segment, rte_gro_get_pkt_count() and
 *         rte_gro_timeout_flush().
 *
 * No ports needed:
 *   ./gso_gro -l 0 --no-pci --no-huge -m 128 --file-prefix=ch19-gso
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_mbuf.h>
#include <rte_ether.h>
#include <rte_ip.h>
#include <rte_tcp.h>
#include <rte_ethdev.h>
#include <rte_cycles.h>
#include <rte_gso.h>
#include <rte_gro.h>

#define HDRS (RTE_ETHER_HDR_LEN + 20 + 20)
#define MAXSEG 16

static struct rte_mempool *direct, *indirect;

/* One Ether/IPv4/TCP packet of 'payload' bytes starting at TCP seq 'seq'. */
static struct rte_mbuf *
make_tcp(uint16_t payload, uint32_t seq, uint16_t sport, uint8_t tcp_flags)
{
	struct rte_mbuf *m = rte_pktmbuf_alloc(direct);
	if (m == NULL)
		rte_exit(EXIT_FAILURE, "alloc: %s\n", rte_strerror(rte_errno));
	char *p = rte_pktmbuf_append(m, HDRS + payload);
	if (p == NULL)
		rte_exit(EXIT_FAILURE, "append\n");
	memset(p, 0, HDRS);
	struct rte_ether_hdr *eh = (struct rte_ether_hdr *)p;
	eh->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);
	struct rte_ipv4_hdr *ip = (struct rte_ipv4_hdr *)(eh + 1);
	ip->version_ihl = RTE_IPV4_VHL_DEF;
	ip->time_to_live = 64;
	ip->next_proto_id = IPPROTO_TCP;
	ip->total_length = rte_cpu_to_be_16(40 + payload);
	ip->packet_id = rte_cpu_to_be_16(100 + seq / 1000);
	ip->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 19, 0, 1));
	ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(10, 19, 0, 2));
	struct rte_tcp_hdr *tcp = (struct rte_tcp_hdr *)(ip + 1);
	tcp->src_port = rte_cpu_to_be_16(sport);
	tcp->dst_port = rte_cpu_to_be_16(80);
	tcp->sent_seq = rte_cpu_to_be_32(seq);
	tcp->data_off = 5 << 4;
	tcp->tcp_flags = tcp_flags;
	memset(p + HDRS, 'x', payload);

	/* GSO reads l2/l3/l4_len + ol_flags; GRO reads packet_type + lens. */
	m->l2_len = RTE_ETHER_HDR_LEN; m->l3_len = 20; m->l4_len = 20;
	m->packet_type = RTE_PTYPE_L2_ETHER | RTE_PTYPE_L3_IPV4 | RTE_PTYPE_L4_TCP;
	m->ol_flags = RTE_MBUF_F_TX_IPV4 | RTE_MBUF_F_TX_TCP_SEG;
	return m;
}

static void
show(const char *tag, struct rte_mbuf *m)
{
	struct rte_ipv4_hdr *h = rte_pktmbuf_mtod_offset(m, struct rte_ipv4_hdr *,
							RTE_ETHER_HDR_LEN);
	struct rte_tcp_hdr *t = (struct rte_tcp_hdr *)(h + 1);
	printf("  %-7s len=%4u nb_segs=%2u ip_id=%u seq=%u flags=%s%s\n", tag,
	       m->pkt_len, m->nb_segs, rte_be_to_cpu_16(h->packet_id),
	       rte_be_to_cpu_32(t->sent_seq),
	       (t->tcp_flags & RTE_TCP_ACK_FLAG) ? "A" : "",
	       (t->tcp_flags & RTE_TCP_PSH_FLAG) ? "P" : "");
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* direct pool: big enough for the 8054-byte original */
	direct = rte_pktmbuf_pool_create("direct", 1023, 32, 0,
					 RTE_PKTMBUF_HEADROOM + 10240, SOCKET_ID_ANY);
	/* indirect pool: data room 0, these mbufs only point at others */
	indirect = rte_pktmbuf_pool_create("indirect", 1023, 32, 0, 0, SOCKET_ID_ANY);
	if (direct == NULL || indirect == NULL)
		rte_exit(EXIT_FAILURE, "pool: %s\n", rte_strerror(rte_errno));

	/* ------------------------------------------------------------ 1 */
	printf("=== Part 1: GSO ===\n");
	struct rte_mbuf *big = make_tcp(8000, 1000, 5555,
					 RTE_TCP_ACK_FLAG | RTE_TCP_PSH_FLAG);
	struct rte_gso_ctx gso = {
		.direct_pool = direct, .indirect_pool = indirect,
		.gso_types = RTE_ETH_TX_OFFLOAD_TCP_TSO,
		.gso_size = 1514,     /* max size of an output frame, headers incl. */
		.flag = 0,            /* 0 = increment IP id per segment */
	};
	struct rte_mbuf *segs[MAXSEG];
	printf("input: len=%u refcnt=%u ol_flags has TCP_SEG=%d\n", big->pkt_len,
	       rte_mbuf_refcnt_read(big), !!(big->ol_flags & RTE_MBUF_F_TX_TCP_SEG));
	int n = rte_gso_segment(big, &gso, segs, MAXSEG);
	printf("rte_gso_segment -> %d segments (MSS = 1514 - 54 = 1460)\n", n);
	if (n <= 0)
		rte_exit(EXIT_FAILURE, "gso failed: %d\n", n);
	for (int i = 0; i < n; i++) {
		char tag[16];
		snprintf(tag, sizeof(tag), "seg %d", i);
		show(tag, segs[i]);
	}
	printf("seg 0: first mbuf %s (%u B headers), second mbuf %s -> original\n",
	       RTE_MBUF_DIRECT(segs[0]) ? "direct" : "indirect", segs[0]->data_len,
	       RTE_MBUF_DIRECT(segs[0]->next) ? "direct" : "indirect");
	printf("input refcnt now %u (1 + %d indirect references)\n",
	       rte_mbuf_refcnt_read(big), n);
	rte_pktmbuf_free(big);  /* GSO never frees the input: we drop our ref */
	printf("after freeing the input: refcnt %u, data lives on in segments\n",
	       rte_mbuf_refcnt_read(big));

	/* ------------------------------------------------------------ 2 */
	printf("\n=== Part 2: GRO lightweight (one burst) ===\n");
	struct rte_gro_param gp = { .gro_types = RTE_GRO_TCP_IPV4,
		.max_flow_num = 4, .max_item_per_flow = 32 };
	for (int round = 0; round < 2; round++) {
		struct rte_mbuf *burst[MAXSEG];
		static const int order[2][6] = { { 0, 1, 2, 3, 4, 5 },
						 { 3, 0, 5, 1, 4, 2 } };
		if (round == 1) {   /* segment the same packet again */
			big = make_tcp(8000, 1000, 5555,
				       RTE_TCP_ACK_FLAG | RTE_TCP_PSH_FLAG);
			n = rte_gso_segment(big, &gso, segs, MAXSEG);
			rte_pktmbuf_free(big);
			if (n <= 0)
				rte_exit(EXIT_FAILURE, "gso failed: %d\n", n);
		}
		printf("burst order:");
		for (int i = 0; i < n; i++) {
			struct rte_mbuf *s = segs[order[round][i]];
			/* GSO output is a TX packet; GRO needs RX metadata. */
			s->packet_type = RTE_PTYPE_L2_ETHER | RTE_PTYPE_L3_IPV4 |
					 RTE_PTYPE_L4_TCP;
			s->l2_len = RTE_ETHER_HDR_LEN; s->l3_len = 20; s->l4_len = 20;
			burst[i] = s;
			printf(" seg%d", order[round][i]);
		}
		uint16_t out = rte_gro_reassemble_burst(burst, n, &gp);
		printf("\nrte_gro_reassemble_burst: %d in -> %u out\n", n, out);
		for (int i = 0; i < out; i++) {
			show("merged", burst[i]);
			rte_pktmbuf_free(burst[i]);
		}
	}

	/* ------------------------------------------------------------ 3 */
	printf("\n=== Part 3: GRO heavyweight (context + timeout flush) ===\n");
	struct rte_gro_param hp = { .gro_types = RTE_GRO_TCP_IPV4,
		.max_flow_num = 8, .max_item_per_flow = 8, .socket_id = 0 };
	void *ctx = rte_gro_ctx_create(&hp);
	if (ctx == NULL)
		rte_exit(EXIT_FAILURE, "gro ctx\n");

	/* flow A (port 1111): 3 x 1000 B in order -> mergeable.
	 * flow B (port 2222): seq 1000 and 3000 -> the 2000 segment is missing. */
	const uint8_t A = RTE_TCP_ACK_FLAG;  /* only pure ACK starts a GRO flow */
	struct rte_mbuf *rx[8] = {
		make_tcp(1000, 1000, 1111, A), make_tcp(1000, 1000, 2222, A),
		make_tcp(1000, 2000, 1111, A), make_tcp(1000, 3000, 2222, A),
		make_tcp(1000, 3000, 1111, A),
	};
	for (int i = 0; i < 5; i++)
		rx[i]->ol_flags = 0;           /* these are RX packets */
	uint16_t left = rte_gro_reassemble(rx, 5, ctx);
	printf("rte_gro_reassemble(5 pkts) returned %u unprocessed; table holds %" PRIu64 "\n",
	       left, rte_gro_get_pkt_count(ctx));

	/* Packets stay in the table until they are older than timeout_cycles.
	 * A timeout of 0 means "flush everything now". */
	struct rte_mbuf *fl[8];
	uint64_t hz = rte_get_tsc_hz();
	uint16_t nf = rte_gro_timeout_flush(ctx, hz /* 1 s */, RTE_GRO_TCP_IPV4, fl, 8);
	printf("timeout_flush(1 s) right away -> %u packets (too young)\n", nf);
	rte_delay_ms(20);
	nf = rte_gro_timeout_flush(ctx, hz / 100 /* 10 ms */, RTE_GRO_TCP_IPV4, fl, 8);
	printf("after 20 ms, timeout_flush(10 ms) -> %u packets:\n", nf);
	for (int i = 0; i < nf; i++) {
		struct rte_tcp_hdr *t = rte_pktmbuf_mtod_offset(fl[i], struct rte_tcp_hdr *,
								RTE_ETHER_HDR_LEN + 20);
		printf("  flow sport=%u len=%4u nb_segs=%u seq=%u\n",
		       rte_be_to_cpu_16(t->src_port), fl[i]->pkt_len, fl[i]->nb_segs,
		       rte_be_to_cpu_32(t->sent_seq));
		rte_pktmbuf_free(fl[i]);
	}
	printf("table now holds %" PRIu64 "\n", rte_gro_get_pkt_count(ctx));
	rte_gro_ctx_destroy(ctx);

	printf("\nmempool check: direct in use=%u indirect in use=%u\n",
	       rte_mempool_in_use_count(direct), rte_mempool_in_use_count(indirect));
	rte_eal_cleanup();
	return 0;
}
