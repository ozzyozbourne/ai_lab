/* SPDX-License-Identifier: BSD-3-Clause
 *
 * frag_reasm.c - Chapter 19: IPv4 fragmentation and reassembly (lib/ip_frag).
 *
 * Part 1  rte_ipv4_fragment_packet(): a 4028-byte datagram, MTU 1500, becomes
 *         3 fragments. Zero copy: each fragment = direct mbuf (copied IP
 *         header) + indirect mbuf (slice of the original payload).
 *         The DF bit makes fragmentation fail; the fragments' IP checksum is 0.
 * Part 2  out-of-order reassembly with rte_ipv4_frag_reassemble_packet().
 * Part 3  timeouts and the death row: an incomplete datagram expires, its
 *         fragments are moved to the death row and freed by
 *         rte_ip_frag_free_death_row().
 *
 *   ./frag_reasm -l 0 --no-pci --no-huge -m 128 --file-prefix=ch19-frag
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_mbuf.h>
#include <rte_ip.h>
#include <rte_udp.h>
#include <rte_cycles.h>
#include <rte_ip_frag.h>

static struct rte_mempool *direct, *indirect;

/* An IPv4/UDP datagram WITHOUT L2 header (the fragment API wants the mbuf
 * data to start at the IP header). */
static struct rte_mbuf *
make_dgram(uint16_t plen, uint16_t id, int df)
{
	struct rte_mbuf *m = rte_pktmbuf_alloc(direct);
	if (m == NULL)
		rte_exit(EXIT_FAILURE, "alloc: %s\n", rte_strerror(rte_errno));
	struct rte_ipv4_hdr *ip = (struct rte_ipv4_hdr *)rte_pktmbuf_append(m,
			sizeof(*ip) + sizeof(struct rte_udp_hdr) + plen);
	if (ip == NULL)
		rte_exit(EXIT_FAILURE, "append failed\n");
	memset(ip, 0, sizeof(*ip));
	ip->version_ihl = RTE_IPV4_VHL_DEF;
	ip->time_to_live = 64;
	ip->next_proto_id = IPPROTO_UDP;
	ip->total_length = rte_cpu_to_be_16(m->pkt_len);
	ip->packet_id = rte_cpu_to_be_16(id);
	ip->fragment_offset = df ? rte_cpu_to_be_16(RTE_IPV4_HDR_DF_FLAG) : 0;
	ip->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 19, 0, 1));
	ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(10, 19, 0, 2));
	struct rte_udp_hdr *udp = (struct rte_udp_hdr *)(ip + 1);
	udp->src_port = rte_cpu_to_be_16(1000);
	udp->dst_port = rte_cpu_to_be_16(2000);
	udp->dgram_len = rte_cpu_to_be_16(sizeof(*udp) + plen);
	for (uint16_t i = 0; i < plen; i++)     /* recognisable payload */
		((uint8_t *)(udp + 1))[i] = (uint8_t)i;
	ip->hdr_checksum = rte_ipv4_cksum(ip);
	return m;
}

/* Feed one fragment to the reassembly table. */
static struct rte_mbuf *
feed(struct rte_ip_frag_tbl *tbl, struct rte_ip_frag_death_row *dr,
     struct rte_mbuf *f, uint64_t now)
{
	struct rte_ipv4_hdr *ip = rte_pktmbuf_mtod(f, struct rte_ipv4_hdr *);
	f->l2_len = 0;                       /* data starts at the IP header */
	f->l3_len = rte_ipv4_hdr_len(ip);
	return rte_ipv4_frag_reassemble_packet(tbl, dr, f, now, ip);
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	setvbuf(stdout, NULL, _IOLBF, 0);

	direct = rte_pktmbuf_pool_create("direct", 1023, 32, 0,
					 RTE_MBUF_DEFAULT_BUF_SIZE + 4096, SOCKET_ID_ANY);
	indirect = rte_pktmbuf_pool_create("indirect", 1023, 32, 0, 0, SOCKET_ID_ANY);
	if (direct == NULL || indirect == NULL)
		rte_exit(EXIT_FAILURE, "pool: %s\n", rte_strerror(rte_errno));

	/* ------------------------------------------------------------ 1 */
	printf("=== Part 1: fragment ===\n");
	struct rte_mbuf *m = make_dgram(4000, 42, 1);
	struct rte_mbuf *frags[8];
	int n = rte_ipv4_fragment_packet(m, frags, 8, 1500, direct, indirect);
	printf("with DF set: rte_ipv4_fragment_packet -> %d (%s)\n", n,
	       n < 0 ? rte_strerror(-n) : "ok");
	rte_pktmbuf_free(m);

	m = make_dgram(4000, 42, 0);
	printf("original: pkt_len=%u nb_segs=%u refcnt=%u\n",
	       m->pkt_len, m->nb_segs, rte_mbuf_refcnt_read(m));
	n = rte_ipv4_fragment_packet(m, frags, 8, 1500, direct, indirect);
	printf("rte_ipv4_fragment_packet(mtu 1500) -> %d fragments, original refcnt %u\n",
	       n, rte_mbuf_refcnt_read(m));
	for (int i = 0; i < n; i++) {
		struct rte_ipv4_hdr *h = rte_pktmbuf_mtod(frags[i], struct rte_ipv4_hdr *);
		uint16_t fo = rte_be_to_cpu_16(h->fragment_offset);
		printf("  frag %d: pkt_len=%4u segs=%u [%s+%s] off=%4u MF=%d id=%u cksum=0x%04x\n",
		       i, frags[i]->pkt_len, frags[i]->nb_segs,
		       RTE_MBUF_DIRECT(frags[i]) ? "direct" : "indirect",
		       RTE_MBUF_DIRECT(frags[i]->next) ? "direct" : "indirect",
		       (fo & RTE_IPV4_HDR_OFFSET_MASK) * 8,
		       !!(fo & RTE_IPV4_HDR_MF_FLAG), rte_be_to_cpu_16(h->packet_id),
		       h->hdr_checksum);
	}
	/* The library leaves hdr_checksum = 0: compute it (or request
	 * RTE_MBUF_F_TX_IP_CKSUM) before the fragments go on the wire. */
	rte_pktmbuf_free(m);   /* we still own the input; fragments keep refs */

	/* ------------------------------------------------------------ 2 */
	printf("\n=== Part 2: reassemble out of order ===\n");
	uint64_t hz = rte_get_tsc_hz();
	/* 64 buckets x 4 entries, max 256 datagrams in flight, 100 ms timeout */
	struct rte_ip_frag_tbl *tbl = rte_ip_frag_table_create(64, 4, 256,
							       hz / 10, SOCKET_ID_ANY);
	if (tbl == NULL)
		rte_exit(EXIT_FAILURE, "rte_ip_frag_table_create: %s\n",
			 rte_strerror(rte_errno));
	struct rte_ip_frag_death_row dr;
	memset(&dr, 0, sizeof(dr));
	int order[] = { 2, 0, 1 };
	for (int k = 0; k < n; k++) {
		struct rte_mbuf *r = feed(tbl, &dr, frags[order[k]], rte_rdtsc());
		printf("  feed frag %d -> %s\n", order[k], r ? "REASSEMBLED" : "pending");
		if (r != NULL) {
			struct rte_ipv4_hdr *h = rte_pktmbuf_mtod(r, struct rte_ipv4_hdr *);
			const uint8_t *pl = rte_pktmbuf_mtod_offset(r, const uint8_t *, 28);
			int ok = 1;
			/* walk the chain and verify every payload byte */
			uint8_t buf[4000];
			const uint8_t *all = rte_pktmbuf_read(r, 28, 4000, buf);
			for (int i = 0; i < 4000; i++)
				ok &= all[i] == (uint8_t)i;
			printf("  result: pkt_len=%u nb_segs=%u total_length=%u frag_off=0x%04x "
			       "payload %s (first byte %u)\n", r->pkt_len, r->nb_segs,
			       rte_be_to_cpu_16(h->total_length),
			       rte_be_to_cpu_16(h->fragment_offset),
			       ok ? "intact" : "CORRUPT", pl[0]);
			rte_pktmbuf_free(r);
		}
	}

	/* ------------------------------------------------------------ 3 */
	printf("\n=== Part 3: a lost fragment, timeout and death row ===\n");
	m = make_dgram(4000, 43, 0);
	n = rte_ipv4_fragment_packet(m, frags, 8, 1500, direct, indirect);
	rte_pktmbuf_free(m);
	uint64_t t0 = rte_rdtsc();
	feed(tbl, &dr, frags[0], t0);
	feed(tbl, &dr, frags[2], t0);       /* frag 1 is "lost" */
	rte_pktmbuf_free(frags[1]);
	printf("id 43: fed frags 0 and 2, frag 1 lost; mbufs in use: direct=%u indirect=%u\n",
	       rte_mempool_in_use_count(direct), rte_mempool_in_use_count(indirect));

	/* Sweep expired entries with rte_ip_frag_table_del_expired_entries():
	 * at 50 ms the entry is still alive, at 200 ms (timeout 100 ms) it is
	 * expired and its fragments go to the death row. */
	uint64_t t1 = t0 + hz / 20;             /* 50 ms later: still alive */
	rte_ip_frag_table_del_expired_entries(tbl, &dr, t1);
	printf("t+50 ms:  del_expired_entries -> death row holds %u mbufs\n", dr.cnt);
	t1 = t0 + hz / 5;                       /* 200 ms later: expired */
	rte_ip_frag_table_del_expired_entries(tbl, &dr, t1);
	printf("t+200 ms: del_expired_entries -> death row holds %u mbufs "
	       "(the 2 stored fragments)\n", dr.cnt);
	/* Nothing is freed yet: the death row is a "to free" list that the
	 * fast path empties when convenient (here: now, prefetching 3 ahead). */
	rte_ip_frag_free_death_row(&dr, 3);
	printf("rte_ip_frag_free_death_row -> death row %u; in use: direct=%u indirect=%u\n",
	       dr.cnt, rte_mempool_in_use_count(direct), rte_mempool_in_use_count(indirect));
	rte_ip_frag_table_destroy(tbl);
	printf("final in use: direct=%u indirect=%u\n",
	       rte_mempool_in_use_count(direct), rte_mempool_in_use_count(indirect));
	rte_eal_cleanup();
	return 0;
}
