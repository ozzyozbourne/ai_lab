/* SPDX-License-Identifier: BSD-3-Clause
 * responder.c - capstone stage 1: the ch10 ARP / ICMP echo / UDP echo
 * responder, trimmed to its dispatch loop.
 *
 * One port (net_tap). The tap's kernel side plays "the rest of the
 * network": the kernel ARPs for our IP, pings it and sends UDP to it.
 * We answer with our own MAC address. Why not the port's MAC? A tap port
 * reports the same MAC as its kernel interface: it is the other end of
 * the same virtual cable, so using it would make the kernel talk to itself.
 *
 * Usage: responder <EAL args> -- <our IPv4> [our MAC]
 *   ./responder -l 1 --no-pci --no-huge -m 128 --file-prefix=ch30-s1 \
 *       --vdev=net_tap0,iface=ch30tap1 -- 10.30.0.2
 */
#include "cap.h"

#define BURST 32

static struct rte_ether_addr my_mac = {{ 0x02, 0x30, 0, 0, 0, 0x02 }};
static rte_be32_t my_ip;
static uint64_t n_arp, n_icmp, n_udp, n_ignored;

/* ARP request for our IP -> turn the same buffer into the reply */
static int
handle_arp(struct rte_ether_hdr *eth)
{
	struct rte_arp_hdr *arp = (struct rte_arp_hdr *)(eth + 1);

	if (arp->arp_opcode != rte_cpu_to_be_16(RTE_ARP_OP_REQUEST) ||
	    arp->arp_data.arp_tip != my_ip)
		return 0;
	arp->arp_opcode = rte_cpu_to_be_16(RTE_ARP_OP_REPLY);
	arp->arp_data.arp_tha = arp->arp_data.arp_sha;   /* asker becomes target */
	arp->arp_data.arp_tip = arp->arp_data.arp_sip;
	arp->arp_data.arp_sha = my_mac;                  /* we are the sender */
	arp->arp_data.arp_sip = my_ip;
	eth->dst_addr = eth->src_addr;
	eth->src_addr = my_mac;
	n_arp++;
	return 1;
}

/* ICMP echo request or any UDP datagram to our IP -> reply in place */
static int
handle_ipv4(struct rte_mbuf *m, struct rte_ether_hdr *eth)
{
	struct rte_ipv4_hdr *ip = (struct rte_ipv4_hdr *)(eth + 1);
	uint16_t ihl = rte_ipv4_hdr_len(ip);
	rte_be32_t a;

	if (ip->dst_addr != my_ip || rte_ipv4_frag_pkt_is_fragmented(ip))
		return 0;
	if (ip->next_proto_id == IPPROTO_ICMP) {
		struct rte_icmp_hdr *icmp = (struct rte_icmp_hdr *)((char *)ip + ihl);

		if (icmp->icmp_type != RTE_ICMP_TYPE_ECHO_REQUEST)
			return 0;
		icmp->icmp_type = RTE_ICMP_TYPE_ECHO_REPLY;
		icmp->icmp_cksum = 0;
		icmp->icmp_cksum = ~rte_raw_cksum(icmp,
				rte_be_to_cpu_16(ip->total_length) - ihl);
		n_icmp++;
	} else if (ip->next_proto_id == IPPROTO_UDP) {
		struct rte_udp_hdr *udp = (struct rte_udp_hdr *)((char *)ip + ihl);
		rte_be16_t p = udp->src_port;

		udp->src_port = udp->dst_port;
		udp->dst_port = p;
		n_udp++;
	} else {
		return 0;
	}
	a = ip->src_addr;
	ip->src_addr = ip->dst_addr;
	ip->dst_addr = a;
	ip->time_to_live = 64;
	if (ip->next_proto_id == IPPROTO_UDP)
		cap_set_tx_cksum(m, ip, (struct rte_udp_hdr *)((char *)ip + ihl), false);
	else
		cap_set_tx_cksum(m, ip, NULL, false);
	eth->dst_addr = eth->src_addr;
	eth->src_addr = my_mac;
	return 1;
}

int
main(int argc, char **argv)
{
	struct rte_mempool *mp;
	char ip_s[16], mac_s[RTE_ETHER_ADDR_FMT_SIZE];
	int ret = rte_eal_init(argc, argv);

	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	if (argc < 2 || inet_pton(AF_INET, argv[1], &my_ip) != 1)
		rte_exit(EXIT_FAILURE, "usage: responder <EAL> -- <ip> [mac]\n");
	if (argc > 2 && rte_ether_unformat_addr(argv[2], &my_mac) != 0)
		rte_exit(EXIT_FAILURE, "bad MAC %s\n", argv[2]);
	if (rte_eth_dev_count_avail() != 1)
		rte_exit(EXIT_FAILURE, "need exactly one port\n");

	mp = rte_pktmbuf_pool_create("s1_pool", 2047, 64, 0,
				     RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL || cap_port_init(0, mp, 1, 0, NULL) != 0)
		rte_exit(EXIT_FAILURE, "pool or port setup failed\n");
	cap_signals();
	rte_ether_format_addr(mac_s, sizeof(mac_s), &my_mac);
	printf("stage1 responder: ip %s mac %s, Ctrl-C to stop\n",
	       cap_ipstr(my_ip, ip_s), mac_s);
	fflush(stdout);

	while (!cap_quit) {
		struct rte_mbuf *rx[BURST], *tx[BURST];
		uint16_t nrx = rte_eth_rx_burst(0, 0, rx, BURST), ntx = 0, i, sent;

		for (i = 0; i < nrx; i++) {
			struct rte_mbuf *m = rx[i];
			struct rte_ether_hdr *eth = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);
			uint16_t et = rte_be_to_cpu_16(eth->ether_type);
			int reply = 0;

			/* EtherType dispatch (ch10): ARP or IPv4, else ignore */
			if (et == RTE_ETHER_TYPE_ARP &&
			    rte_pktmbuf_data_len(m) >= sizeof(*eth) + sizeof(struct rte_arp_hdr))
				reply = handle_arp(eth);
			else if (et == RTE_ETHER_TYPE_IPV4 &&
				 rte_pktmbuf_data_len(m) >= sizeof(*eth) + sizeof(struct rte_ipv4_hdr))
				reply = handle_ipv4(m, eth);
			if (reply) {
				tx[ntx++] = m;
			} else {
				n_ignored++;
				rte_pktmbuf_free(m);
			}
		}
		sent = rte_eth_tx_burst(0, 0, tx, ntx);
		while (sent < ntx)
			rte_pktmbuf_free(tx[sent++]);
	}
	printf("stage1 counters: arp_replies=%" PRIu64 " icmp_echo=%" PRIu64
	       " udp_echo=%" PRIu64 " ignored=%" PRIu64 "\n",
	       n_arp, n_icmp, n_udp, n_ignored);
	rte_eth_dev_stop(0);
	rte_eth_dev_close(0);
	rte_eal_cleanup();
	return 0;
}
