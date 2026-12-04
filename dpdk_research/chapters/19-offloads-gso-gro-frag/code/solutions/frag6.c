/* SPDX-License-Identifier: BSD-3-Clause
 *
 * solutions/frag6.c - Chapter 19, exercise 2: IPv6 fragmentation/reassembly.
 *
 * Differences from IPv4 that this program makes visible:
 *  - fragmentation info lives in an 8-byte Fragment extension header
 *    (next header 44) inserted after the IPv6 header, not in the base header;
 *  - fragment payloads are multiples of 8 bytes: MTU 1500 - 40 - 8 = 1452,
 *    rounded down to 1448;
 *  - there is no header checksum to fix afterwards;
 *  - the identification is 32 bits, and rte_ipv6_fragment_packet() always
 *    writes 0 there (lib/ip_frag/rte_ipv6_fragmentation.c): set a real,
 *    per-datagram id yourself before sending fragments on a real network.
 *
 *   ./frag6 -l 0 --no-pci --no-huge -m 128 --file-prefix=ch19-frag6
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rte_eal.h>
#include <rte_mbuf.h>
#include <rte_ip.h>
#include <rte_udp.h>
#include <rte_cycles.h>
#include <rte_ip_frag.h>

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	setvbuf(stdout, NULL, _IOLBF, 0);
	struct rte_mempool *direct = rte_pktmbuf_pool_create("direct", 1023, 32, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE + 4096, SOCKET_ID_ANY);
	struct rte_mempool *indirect = rte_pktmbuf_pool_create("indirect", 1023, 32,
			0, 0, SOCKET_ID_ANY);
	if (direct == NULL || indirect == NULL)
		rte_exit(EXIT_FAILURE, "pools\n");

	/* IPv6/UDP datagram, 4000 B of payload, no L2 header. */
	uint16_t plen = 4000;
	struct rte_mbuf *m = rte_pktmbuf_alloc(direct);
	struct rte_ipv6_hdr *ip = (struct rte_ipv6_hdr *)rte_pktmbuf_append(m,
			sizeof(*ip) + sizeof(struct rte_udp_hdr) + plen);
	if (ip == NULL)
		rte_exit(EXIT_FAILURE, "append\n");
	memset(ip, 0, sizeof(*ip));
	ip->vtc_flow = rte_cpu_to_be_32(6 << 28);
	ip->payload_len = rte_cpu_to_be_16(sizeof(struct rte_udp_hdr) + plen);
	ip->proto = IPPROTO_UDP;
	ip->hop_limits = 64;
	ip->src_addr = (struct rte_ipv6_addr)RTE_IPV6(0xfd00, 0x19, 0, 0, 0, 0, 0, 1);
	ip->dst_addr = (struct rte_ipv6_addr)RTE_IPV6(0xfd00, 0x19, 0, 0, 0, 0, 0, 2);
	struct rte_udp_hdr *udp = (struct rte_udp_hdr *)(ip + 1);
	udp->src_port = rte_cpu_to_be_16(1000);
	udp->dst_port = rte_cpu_to_be_16(2000);
	udp->dgram_len = ip->payload_len;
	for (uint16_t i = 0; i < plen; i++)
		((uint8_t *)(udp + 1))[i] = (uint8_t)i;
	udp->dgram_cksum = 0;   /* the sum covers this field: zero it first */
	udp->dgram_cksum = rte_ipv6_udptcp_cksum(ip, udp);

	struct rte_mbuf *frags[8];
	int n = rte_ipv6_fragment_packet(m, frags, 8, 1500, direct, indirect);
	printf("original pkt_len=%u -> rte_ipv6_fragment_packet(mtu 1500) = %d, refcnt %u\n",
	       m->pkt_len, n, rte_mbuf_refcnt_read(m));
	rte_pktmbuf_free(m);
	for (int i = 0; i < n; i++) {
		struct rte_ipv6_hdr *h = rte_pktmbuf_mtod(frags[i], struct rte_ipv6_hdr *);
		struct rte_ipv6_fragment_ext *fh = rte_ipv6_frag_get_ipv6_fragment_header(h);
		uint16_t fo = rte_be_to_cpu_16(fh->frag_data);
		printf("  frag %d: pkt_len=%4u next_hdr=%u frag_hdr.next=%u off=%4u M=%u id=0x%x\n",
		       i, frags[i]->pkt_len, h->proto, fh->next_header,
		       RTE_IPV6_GET_FO(fo) * 8, RTE_IPV6_GET_MF(fo),
		       rte_be_to_cpu_32(fh->id));
	}

	struct rte_ip_frag_tbl *tbl = rte_ip_frag_table_create(64, 4, 256,
			rte_get_tsc_hz(), SOCKET_ID_ANY);
	struct rte_ip_frag_death_row dr;
	memset(&dr, 0, sizeof(dr));
	for (int k = n - 1; k >= 0; k--) {      /* deliver in reverse order */
		struct rte_mbuf *f = frags[k];
		struct rte_ipv6_hdr *h = rte_pktmbuf_mtod(f, struct rte_ipv6_hdr *);
		struct rte_ipv6_fragment_ext *fh = rte_ipv6_frag_get_ipv6_fragment_header(h);
		f->l2_len = 0;
		f->l3_len = sizeof(*h) + sizeof(*fh);   /* base + fragment header */
		struct rte_mbuf *r = rte_ipv6_frag_reassemble_packet(tbl, &dr, f,
				rte_rdtsc(), h, fh);
		printf("  feed frag %d -> %s", k, r ? "REASSEMBLED" : "pending\n");
		if (r) {
			uint8_t buf[4000];
			const uint8_t *pl = rte_pktmbuf_read(r, 48, plen, buf);
			int ok = 1;
			for (int i = 0; i < plen; i++)
				ok &= pl[i] == (uint8_t)i;
			struct rte_ipv6_hdr *rh = rte_pktmbuf_mtod(r, struct rte_ipv6_hdr *);
			printf(": pkt_len=%u nb_segs=%u next_hdr=%u payload %s\n", r->pkt_len,
			       r->nb_segs, rh->proto, ok ? "intact" : "CORRUPT");
			rte_pktmbuf_free(r);
		}
	}
	rte_ip_frag_free_death_row(&dr, 0);
	rte_ip_frag_table_destroy(tbl);
	rte_eal_cleanup();
	return 0;
}
