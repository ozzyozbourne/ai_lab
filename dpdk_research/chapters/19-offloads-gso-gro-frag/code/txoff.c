/* SPDX-License-Identifier: BSD-3-Clause
 *
 * txoff.c - Chapter 19: TX checksum offload and TSO on net_tap.
 *
 * The program builds packets whose checksums are deliberately NOT computed in
 * software, sets the mbuf offload fields, and sends them on a net_tap port.
 * cap.py (an AF_PACKET socket on the kernel side of the tap) recomputes the
 * checksums of whatever arrives, so you can see who filled them in.
 *
 *   packet A: UDP, ol_flags = IPV4|IP_CKSUM|UDP_CKSUM, IP cksum 0,
 *             UDP cksum = pseudo-header only           -> must arrive valid
 *   packet B: the same UDP packet with ol_flags = 0     -> arrives INVALID
 *   packet C: TCP with 3000 B payload, TCP_SEG, tso_segsz=1000
 *                                                       -> 3 valid segments
 *
 * It also shows what rte_eth_tx_prepare() does (nothing on tap: the PMD has
 * no tx_pkt_prepare callback) and what a real NIC's prepare step checks,
 * by calling rte_validate_tx_offload() and rte_net_intel_cksum_prepare()
 * directly.
 *
 * Run: see run.sh (needs root: net_tap creates interface ch19tap1).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_ether.h>
#include <rte_ip.h>
#include <rte_udp.h>
#include <rte_tcp.h>
#include <rte_net.h>
#include <rte_cycles.h>

#define PORT 0

static struct rte_mempool *mp;

/* Build Ether/IPv4/{UDP|TCP}/payload with checksums left for the NIC. */
static struct rte_mbuf *
build(int tcp, uint16_t paylen, uint64_t ol_flags)
{
	struct rte_mbuf *m = rte_pktmbuf_alloc(mp);
	if (m == NULL)
		rte_exit(EXIT_FAILURE, "mbuf pool exhausted\n");
	uint16_t l4 = tcp ? sizeof(struct rte_tcp_hdr) : sizeof(struct rte_udp_hdr);
	char *p = rte_pktmbuf_append(m, RTE_ETHER_HDR_LEN + 20 + l4 + paylen);
	if (p == NULL)
		rte_exit(EXIT_FAILURE, "append failed\n");

	struct rte_ether_hdr *eth = (struct rte_ether_hdr *)p;
	memset(&eth->dst_addr, 0xff, RTE_ETHER_ADDR_LEN);   /* broadcast */
	rte_eth_macaddr_get(PORT, &eth->src_addr);
	eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);

	struct rte_ipv4_hdr *ip = (struct rte_ipv4_hdr *)(eth + 1);
	memset(ip, 0, sizeof(*ip));
	ip->version_ihl = RTE_IPV4_VHL_DEF;
	ip->time_to_live = 64;
	ip->next_proto_id = tcp ? IPPROTO_TCP : IPPROTO_UDP;
	ip->total_length = rte_cpu_to_be_16(20 + l4 + paylen);
	ip->packet_id = rte_cpu_to_be_16(7);
	ip->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 19, 1, 2));
	ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(10, 19, 1, 1));
	ip->hdr_checksum = 0;          /* NOT computed: the "NIC" does it */

	if (tcp) {
		struct rte_tcp_hdr *t = (struct rte_tcp_hdr *)(ip + 1);
		memset(t, 0, sizeof(*t));
		t->src_port = rte_cpu_to_be_16(5555);
		t->dst_port = rte_cpu_to_be_16(7777);
		t->sent_seq = rte_cpu_to_be_32(1000);
		t->data_off = (sizeof(*t) / 4) << 4;
		t->tcp_flags = RTE_TCP_ACK_FLAG | RTE_TCP_PSH_FLAG;
		t->rx_win = rte_cpu_to_be_16(0xffff);
		/* For TSO the pseudo-header sum is taken WITHOUT the length:
		 * rte_ipv4_phdr_cksum() leaves it out when TCP_SEG is set. */
		t->cksum = rte_ipv4_phdr_cksum(ip, ol_flags);
	} else {
		struct rte_udp_hdr *u = (struct rte_udp_hdr *)(ip + 1);
		u->src_port = rte_cpu_to_be_16(5555);
		u->dst_port = rte_cpu_to_be_16(9999);
		u->dgram_len = rte_cpu_to_be_16(sizeof(*u) + paylen);
		/* Seed the L4 checksum with the pseudo-header sum only. */
		u->dgram_cksum = rte_ipv4_phdr_cksum(ip, ol_flags);
	}
	memset(p + RTE_ETHER_HDR_LEN + 20 + l4, 'A', paylen);

	/* The offload "request": lengths tell the NIC where headers are. */
	m->l2_len = RTE_ETHER_HDR_LEN;
	m->l3_len = 20;
	m->l4_len = l4;
	m->ol_flags = ol_flags;
	return m;
}

static void
send_one(const char *what, struct rte_mbuf *m)
{
	/* Print before tx_burst: after a successful send the mbuf belongs to
	 * the driver and may already be freed. */
	printf("%-40s pkt_len=%5u ol_flags=0x%-14" PRIx64, what, m->pkt_len,
	       m->ol_flags);
	uint16_t np = rte_eth_tx_prepare(PORT, 0, &m, 1);
	uint16_t ns = np ? rte_eth_tx_burst(PORT, 0, &m, 1) : 0;
	printf(" prepare=%u sent=%u\n", np, ns);
	if (ns == 0)
		rte_pktmbuf_free(m);
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* Room for a 3000-byte payload in one segment. */
	mp = rte_pktmbuf_pool_create("mp", 2047, 32, 0,
				     RTE_MBUF_DEFAULT_BUF_SIZE + 4096, SOCKET_ID_ANY);
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "pool: %s\n", rte_strerror(rte_errno));

	/* "rxfirst" reproduces a net_tap quirk: see the chapter text. */
	int rx_first = argc > 1 && strcmp(argv[argc - 1], "rxfirst") == 0;
	struct rte_eth_dev_info di;
	if (rte_eth_dev_info_get(PORT, &di) != 0)
		rte_exit(EXIT_FAILURE, "no port\n");
	uint64_t want = RTE_ETH_TX_OFFLOAD_IPV4_CKSUM | RTE_ETH_TX_OFFLOAD_UDP_CKSUM |
			RTE_ETH_TX_OFFLOAD_TCP_CKSUM | RTE_ETH_TX_OFFLOAD_TCP_TSO;
	printf("tx_offload_capa=0x%" PRIx64 " want=0x%" PRIx64 " missing=0x%" PRIx64 "\n",
	       di.tx_offload_capa, want, want & ~di.tx_offload_capa);

	/* Port-level enable. Without this the per-packet flags are a
	 * request the driver was never told to honour. */
	struct rte_eth_conf conf = {0};
	conf.txmode.offloads = want & di.tx_offload_capa;
	if (rte_eth_dev_configure(PORT, 1, 1, &conf) != 0)
		rte_exit(EXIT_FAILURE, "configure failed\n");
	/* net_tap shares one kernel fd between Rx and Tx queue N, and only the
	 * queue setup that CREATES the fd initialises the Tx GSO context used
	 * for TSO. Setting up Tx first keeps TSO working. */
	int rc1, rc2;
	if (rx_first) {
		rc1 = rte_eth_rx_queue_setup(PORT, 0, 256, SOCKET_ID_ANY, NULL, mp);
		rc2 = rte_eth_tx_queue_setup(PORT, 0, 256, SOCKET_ID_ANY, NULL);
	} else {
		rc2 = rte_eth_tx_queue_setup(PORT, 0, 256, SOCKET_ID_ANY, NULL);
		rc1 = rte_eth_rx_queue_setup(PORT, 0, 256, SOCKET_ID_ANY, NULL, mp);
	}
	printf("queue setup order: %s first\n", rx_first ? "rx" : "tx");
	if (rc1 != 0 || rc2 != 0 || rte_eth_dev_start(PORT) != 0)
		rte_exit(EXIT_FAILURE, "port setup failed\n");

	/* --- what a real NIC's tx_prepare checks -------------------------- */
	struct rte_mbuf *bad = build(1, 3000, RTE_MBUF_F_TX_IPV4 |
				     RTE_MBUF_F_TX_IP_CKSUM | RTE_MBUF_F_TX_TCP_SEG);
	bad->tso_segsz = 0;            /* forgot the MSS */
	printf("rte_validate_tx_offload(TCP_SEG, tso_segsz=0)   -> %d\n",
	       rte_validate_tx_offload(bad));
	bad->tso_segsz = 1000;
	bad->ol_flags &= ~RTE_MBUF_F_TX_IP_CKSUM;  /* IPv4 TSO without IP cksum */
	printf("rte_validate_tx_offload(TCP_SEG, no IP_CKSUM)   -> %d\n",
	       rte_validate_tx_offload(bad));
	bad->l3_len = 0;  /* note: lengths are NOT validated by this helper */
	bad->ol_flags |= RTE_MBUF_F_TX_IP_CKSUM;
	printf("rte_validate_tx_offload(ok flags, l3_len=0)     -> %d\n",
	       rte_validate_tx_offload(bad));
	rte_pktmbuf_free(bad);

	struct rte_mbuf *fix = build(0, 32, RTE_MBUF_F_TX_IPV4 |
				     RTE_MBUF_F_TX_IP_CKSUM | RTE_MBUF_F_TX_UDP_CKSUM);
	struct rte_udp_hdr *uh = rte_pktmbuf_mtod_offset(fix, struct rte_udp_hdr *,
							 RTE_ETHER_HDR_LEN + 20);
	uh->dgram_cksum = 0x1234;      /* garbage, as an app might leave it */
	int rc = rte_net_intel_cksum_prepare(fix);
	printf("rte_net_intel_cksum_prepare -> %d, UDP cksum field 0x1234 -> 0x%04x "
	       "(pseudo-header sum)\n", rc, rte_be_to_cpu_16(uh->dgram_cksum));
	rte_pktmbuf_free(fix);

	/* Let the kernel side of the tap come up and cap.py start. */
	rte_delay_ms(2000);

	send_one("A: UDP, IP+UDP cksum offload",
		 build(0, 32, RTE_MBUF_F_TX_IPV4 | RTE_MBUF_F_TX_IP_CKSUM |
			      RTE_MBUF_F_TX_UDP_CKSUM));
	rte_delay_ms(200);
	send_one("B: UDP, same bytes, NO offload flags", build(0, 32, 0));
	rte_delay_ms(200);
	struct rte_mbuf *t = build(1, 3000, RTE_MBUF_F_TX_IPV4 |
				  RTE_MBUF_F_TX_IP_CKSUM | RTE_MBUF_F_TX_TCP_SEG);
	t->tso_segsz = 1000;           /* TCP payload bytes per segment (MSS) */
	send_one("C: TCP 3000 B, TCP_SEG tso_segsz=1000", t);
	rte_delay_ms(1000);

	struct rte_eth_stats st;
	rte_eth_stats_get(PORT, &st);
	printf("port stats: opackets=%" PRIu64 " obytes=%" PRIu64 " oerrors=%" PRIu64 "\n",
	       st.opackets, st.obytes, st.oerrors);

	rte_eth_dev_stop(PORT);
	rte_eth_dev_close(PORT);
	rte_eal_cleanup();
	return 0;
}
