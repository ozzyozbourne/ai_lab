/* SPDX-License-Identifier: BSD-3-Clause
 *
 * solutions/vlan_tx.c - Chapter 19, exercise 1: VLAN insertion.
 *
 * Send one UDP packet tagged with VLAN 100, priority 5.
 *  - If the port advertises RTE_ETH_TX_OFFLOAD_VLAN_INSERT, enable it and
 *    just set m->vlan_tci + RTE_MBUF_F_TX_VLAN: the driver inserts the tag.
 *  - Otherwise (net_tap!) fall back to software: rte_vlan_insert() moves the
 *    Ethernet header 4 bytes forward into the headroom and writes the tag.
 * cap.py on the kernel side shows the tag that arrived.
 *
 *   ./vlan_tx -l 0 --no-pci --no-huge -m 128 --file-prefix=ch19-vlan \
 *       --vdev=net_tap0,iface=ch19tap5            (software fallback)
 *   ./vlan_tx ... --vdev=net_af_packet0,iface=ch19e   (offload path)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_ether.h>
#include <rte_ip.h>
#include <rte_udp.h>
#include <rte_cycles.h>

#define PORT 0

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	setvbuf(stdout, NULL, _IOLBF, 0);
	struct rte_mempool *mp = rte_pktmbuf_pool_create("mp", 1023, 32, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE, SOCKET_ID_ANY);
	struct rte_eth_dev_info di;
	if (mp == NULL || rte_eth_dev_info_get(PORT, &di) != 0)
		rte_exit(EXIT_FAILURE, "setup\n");

	int hw = !!(di.tx_offload_capa & RTE_ETH_TX_OFFLOAD_VLAN_INSERT);
	struct rte_eth_conf conf = {0};
	if (hw)
		conf.txmode.offloads = RTE_ETH_TX_OFFLOAD_VLAN_INSERT;
	printf("driver %s: VLAN_INSERT capa=%d -> using %s\n", di.driver_name, hw,
	       hw ? "the offload (RTE_MBUF_F_TX_VLAN)" : "software rte_vlan_insert()");
	if (rte_eth_dev_configure(PORT, 1, 1, &conf) != 0 ||
	    rte_eth_tx_queue_setup(PORT, 0, 256, SOCKET_ID_ANY, NULL) != 0 ||
	    rte_eth_rx_queue_setup(PORT, 0, 256, SOCKET_ID_ANY, NULL, mp) != 0 ||
	    rte_eth_dev_start(PORT) != 0)
		rte_exit(EXIT_FAILURE, "port\n");
	rte_delay_ms(1500);   /* let cap.py start */

	/* Ether/IPv4/UDP with correct checksums (no checksum offload here). */
	struct rte_mbuf *m = rte_pktmbuf_alloc(mp);
	char *p = rte_pktmbuf_append(m, 14 + 20 + 8 + 18);
	if (p == NULL)
		rte_exit(EXIT_FAILURE, "append\n");
	struct rte_ether_hdr *eth = (struct rte_ether_hdr *)p;
	memset(&eth->dst_addr, 0xff, 6);
	rte_eth_macaddr_get(PORT, &eth->src_addr);
	eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);
	struct rte_ipv4_hdr *ip = (struct rte_ipv4_hdr *)(eth + 1);
	memset(ip, 0, 20);
	ip->version_ihl = RTE_IPV4_VHL_DEF;
	ip->time_to_live = 64;
	ip->next_proto_id = IPPROTO_UDP;
	ip->total_length = rte_cpu_to_be_16(20 + 8 + 18);
	ip->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 19, 1, 2));
	ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(10, 19, 1, 1));
	struct rte_udp_hdr *u = (struct rte_udp_hdr *)(ip + 1);
	u->src_port = rte_cpu_to_be_16(5555);
	u->dst_port = rte_cpu_to_be_16(9999);
	u->dgram_len = rte_cpu_to_be_16(8 + 18);
	memcpy(u + 1, "hello from vlan100", 18);
	ip->hdr_checksum = rte_ipv4_cksum(ip);
	u->dgram_cksum = 0;
	u->dgram_cksum = rte_ipv4_udptcp_cksum(ip, u);

	/* TCI = PCP(3 bits) | DEI(1) | VID(12) */
	m->vlan_tci = (5 << 13) | 100;
	if (hw) {
		m->ol_flags |= RTE_MBUF_F_TX_VLAN;
	} else if (rte_vlan_insert(&m) != 0) {
		rte_exit(EXIT_FAILURE, "rte_vlan_insert failed\n");
	}
	printf("sending pkt_len=%u (tag %s)\n", m->pkt_len,
	       hw ? "to be inserted by the driver" : "already in the data");
	uint16_t ns = rte_eth_tx_burst(PORT, 0, &m, 1);
	printf("sent %u\n", ns);
	if (ns == 0)
		rte_pktmbuf_free(m);
	rte_delay_ms(500);
	rte_eth_dev_stop(PORT);
	rte_eth_dev_close(PORT);
	rte_eal_cleanup();
	return 0;
}
