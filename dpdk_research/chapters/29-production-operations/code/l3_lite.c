/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 29: l3_lite.c - the "application under test" for the golden-pcap
 * CI job. It is a one-port IPv4 forwarder in the style of the ch30 router:
 *
 *   for every frame received on port 0:
 *     - not untagged IPv4, or a header that fails validation -> drop
 *     - TTL <= 1                                             -> drop
 *     - otherwise: TTL--, recompute the IPv4 header checksum,
 *       dst MAC = next hop (02:00:00:00:00:fe), src MAC = our port MAC,
 *       transmit on port 0
 *
 * In CI, port 0 is net_pcap: rx_pcap=in.pcap feeds the frames and
 * tx_pcap=out.pcap records what we sent. The program stops by itself once
 * the input is drained (no packet for IDLE_MS milliseconds).
 *
 * Build with -DBUG=1 for the regression the CI job must catch: the TTL is
 * decremented but the checksum is not updated.
 *
 *   ./l3_lite -l 0 --no-pci --no-huge -m 64 --in-memory \
 *       --vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=out.pcap
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_ether.h>
#include <rte_ip4.h>
#include <rte_cycles.h>

#ifndef BUG
#define BUG 0
#endif
#define BURST   32
#define IDLE_MS 300

static const struct rte_ether_addr next_hop = {
	.addr_bytes = { 0x02, 0, 0, 0, 0, 0xfe } };

struct counters { uint64_t rx, tx, drop_l2, drop_hdr, drop_ttl; };

/* Returns 1 if the frame should be sent, 0 if it must be dropped. */
static int
process(struct rte_mbuf *m, const struct rte_ether_addr *me, struct counters *c)
{
	struct rte_ether_hdr *eh = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);
	struct rte_ipv4_hdr *ip;

	if (m->data_len < sizeof(*eh) + sizeof(*ip) ||
	    eh->ether_type != RTE_BE16(RTE_ETHER_TYPE_IPV4)) {
		c->drop_l2++;
		return 0;
	}
	ip = (struct rte_ipv4_hdr *)(eh + 1);
	/* validate before trusting: version, IHL inside the frame, and the
	 * header checksum (one's-complement sum over a correct header,
	 * checksum field included, is 0xffff) */
	if ((ip->version_ihl >> 4) != 4 || rte_ipv4_hdr_len(ip) < sizeof(*ip) ||
	    m->data_len < sizeof(*eh) + rte_ipv4_hdr_len(ip) ||
	    rte_raw_cksum(ip, rte_ipv4_hdr_len(ip)) != 0xffff) {
		c->drop_hdr++;
		return 0;
	}
	if (ip->time_to_live <= 1) {
		c->drop_ttl++;           /* a router would send ICMP time exceeded */
		return 0;
	}
	ip->time_to_live--;
#if !BUG
	ip->hdr_checksum = 0;
	ip->hdr_checksum = rte_ipv4_cksum(ip);
#endif
	rte_ether_addr_copy(&next_hop, &eh->dst_addr);
	rte_ether_addr_copy(me, &eh->src_addr);
	return 1;
}

int
main(int argc, char **argv)
{
	struct rte_eth_conf conf = { 0 };
	struct rte_ether_addr me;
	struct rte_mempool *mp;
	struct counters c = { 0 };
	uint64_t last_rx, idle;
	int ret = rte_eal_init(argc, argv);

	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	if (rte_eth_dev_count_avail() != 1)
		rte_exit(EXIT_FAILURE, "need exactly one port (net_pcap)\n");
	mp = rte_pktmbuf_pool_create("l3_pool", 1023, 64, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL ||
	    rte_eth_dev_configure(0, 1, 1, &conf) < 0 ||
	    rte_eth_rx_queue_setup(0, 0, 256, rte_eth_dev_socket_id(0), NULL, mp) < 0 ||
	    rte_eth_tx_queue_setup(0, 0, 256, rte_eth_dev_socket_id(0), NULL) < 0 ||
	    rte_eth_dev_start(0) < 0)
		rte_exit(EXIT_FAILURE, "port 0 setup failed\n");
	rte_eth_macaddr_get(0, &me);

	idle = rte_get_tsc_hz() / 1000 * IDLE_MS;
	last_rx = rte_get_tsc_cycles();
	while (rte_get_tsc_cycles() - last_rx < idle) {
		struct rte_mbuf *pkts[BURST], *out[BURST];
		uint16_t n = rte_eth_rx_burst(0, 0, pkts, BURST), k = 0, sent;

		if (n == 0)
			continue;
		last_rx = rte_get_tsc_cycles();
		c.rx += n;
		for (uint16_t i = 0; i < n; i++) {
			if (process(pkts[i], &me, &c))
				out[k++] = pkts[i];
			else
				rte_pktmbuf_free(pkts[i]);
		}
		sent = rte_eth_tx_burst(0, 0, out, k);
		c.tx += sent;
		rte_pktmbuf_free_bulk(out + sent, k - sent);
	}
	printf("l3_lite%s: rx=%llu tx=%llu drop_l2=%llu drop_hdr=%llu drop_ttl=%llu\n",
	       BUG ? " (BUG build)" : "",
	       (unsigned long long)c.rx, (unsigned long long)c.tx,
	       (unsigned long long)c.drop_l2, (unsigned long long)c.drop_hdr,
	       (unsigned long long)c.drop_ttl);
	rte_eth_dev_stop(0);
	rte_eth_dev_close(0);   /* closing net_pcap flushes tx_pcap to disk */
	rte_eal_cleanup();
	return 0;
}
