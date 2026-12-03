/* SPDX-License-Identifier: BSD-3-Clause
 *
 * offload_caps.c - Chapter 19: the ethdev offload capability model.
 *
 * For every port that EAL created (net_null, net_ring, net_tap, net_af_packet
 * in run.sh) this program:
 *   1. prints rx/tx_offload_capa by name, and which of them are per-queue;
 *   2. prints the buffer-split / multi-mempool capability fields;
 *   3. configures the port asking for one offload it does NOT have and shows
 *      that rte_eth_dev_configure() refuses it (-EINVAL);
 *   4. configures it again correctly (capa & wanted) and probes the "optional"
 *      ethdev APIs: IP reassembly offload, buffer-split header ptypes,
 *      UDP tunnel port registration and buffer-split queue setup;
 *   5. prints the real return codes, so you can see ENOTSUP for yourself.
 *
 * Run (see run.sh):
 *   ./offload_caps -l 0 --no-pci --no-huge -m 128 --file-prefix=ch19-caps \
 *       --vdev=net_null0 --vdev=net_ring0 --vdev=net_tap0,iface=ch19tap0 \
 *       --vdev=net_af_packet0,iface=ch19a
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>

/* Print every set bit of an offload mask by its official name. */
static void
print_offloads(const char *title, uint64_t mask, uint64_t per_queue, int is_rx)
{
	int n = 0;

	printf("  %-8s:", title);
	for (int bit = 0; bit < 64; bit++) {
		uint64_t f = RTE_BIT64(bit);
		if (!(mask & f))
			continue;
		const char *name = is_rx ? rte_eth_dev_rx_offload_name(f)
					 : rte_eth_dev_tx_offload_name(f);
		/* '*' marks an offload that can be set per queue */
		printf("%s %s%s", (n++ % 4 == 0 && n > 1) ? "\n            " : "",
		       name, (per_queue & f) ? "*" : "");
	}
	if (n == 0)
		printf(" (none)");
	printf("\n");
}

static const char *
rc_str(int rc)
{
	static char buf[64];
	if (rc >= 0)
		snprintf(buf, sizeof(buf), "%d (ok)", rc);
	else
		snprintf(buf, sizeof(buf), "%d (%s)", rc, rte_strerror(-rc));
	return buf;
}

static void
probe_port(uint16_t port, struct rte_mempool *mp, struct rte_mempool *hdr_mp)
{
	struct rte_eth_dev_info di;
	char name[RTE_ETH_NAME_MAX_LEN];
	int rc;

	rte_eth_dev_get_name_by_port(port, name, sizeof(name)); /* 26.11: 3 args */
	if (rte_eth_dev_info_get(port, &di) != 0)
		return;
	printf("\n=== port %u: %s (driver %s) ===\n", port, name, di.driver_name);
	print_offloads("RX capa", di.rx_offload_capa, di.rx_queue_offload_capa, 1);
	print_offloads("TX capa", di.tx_offload_capa, di.tx_queue_offload_capa, 0);
	printf("  buffer split: max_nseg=%u multi_pools=%u offset_allowed=%u "
	       "selective_rx=%u; max_rx_mempools=%u\n",
	       di.rx_seg_capa.max_nseg, di.rx_seg_capa.multi_pools,
	       di.rx_seg_capa.offset_allowed, di.rx_seg_capa.selective_rx,
	       di.max_rx_mempools);

	/* --- 3. ask for an offload the port does not advertise ------------ */
	struct rte_eth_conf bad = {0};
	bad.rxmode.offloads = RTE_ETH_RX_OFFLOAD_TIMESTAMP;
	if (di.rx_offload_capa & RTE_ETH_RX_OFFLOAD_TIMESTAMP)
		bad.rxmode.offloads = RTE_ETH_RX_OFFLOAD_TCP_LRO;
	rc = rte_eth_dev_configure(port, 1, 1, &bad);
	printf("  configure(rx %s) -> %s\n",
	       rte_eth_dev_rx_offload_name(bad.rxmode.offloads), rc_str(rc));

	/* --- 4. the correct pattern: request (wanted & capa) --------------- */
	uint64_t want_rx = RTE_ETH_RX_OFFLOAD_CHECKSUM;
	uint64_t want_tx = RTE_ETH_TX_OFFLOAD_IPV4_CKSUM |
			   RTE_ETH_TX_OFFLOAD_UDP_CKSUM |
			   RTE_ETH_TX_OFFLOAD_TCP_CKSUM |
			   RTE_ETH_TX_OFFLOAD_MULTI_SEGS;
	struct rte_eth_conf conf = {0};
	conf.rxmode.offloads = want_rx & di.rx_offload_capa;
	conf.txmode.offloads = want_tx & di.tx_offload_capa;
	rc = rte_eth_dev_configure(port, 1, 1, &conf);
	printf("  configure(rx 0x%" PRIx64 ", tx 0x%" PRIx64 ") -> %s\n",
	       conf.rxmode.offloads, conf.txmode.offloads, rc_str(rc));
	if (rc != 0)
		return;

	/* IP reassembly offload: the first call of the HW reassembly API.  */
	struct rte_eth_ip_reassembly_params ra;
	memset(&ra, 0, sizeof(ra));
	rc = rte_eth_ip_reassembly_capability_get(port, &ra);
	printf("  ip_reassembly_capability_get -> %s", rc_str(rc));
	if (rc == 0)
		printf(" timeout_ms=%u max_frags=%u flags=0x%x",
		       ra.timeout_ms, ra.max_frags, ra.flags);
	printf("\n");

	/* Which protocol headers can the NIC split on? */
	uint32_t ptypes[16];
	rc = rte_eth_buffer_split_get_supported_hdr_ptypes(port, ptypes, 16);
	printf("  buffer_split_get_supported_hdr_ptypes -> %s\n", rc_str(rc));

	/* Tell the NIC parser that UDP port 4790 carries VXLAN. */
	struct rte_eth_udp_tunnel tun = {
		.udp_port = 4790, .prot_type = RTE_ETH_TUNNEL_TYPE_VXLAN };
	rc = rte_eth_dev_udp_tunnel_port_add(port, &tun);
	printf("  udp_tunnel_port_add(VXLAN, 4790) -> %s\n", rc_str(rc));

	/* Buffer split queue: headers (up to UDP) in hdr_mp, payload in mp.
	 * mb_pool must be NULL and the queue offload must include
	 * RTE_ETH_RX_OFFLOAD_BUFFER_SPLIT. */
	union rte_eth_rxseg seg[2];
	memset(seg, 0, sizeof(seg));
	seg[0].split.mp = hdr_mp;
	seg[0].split.proto_hdr = RTE_PTYPE_L2_ETHER | RTE_PTYPE_L3_IPV4 |
				 RTE_PTYPE_L4_UDP;
	seg[1].split.mp = mp;          /* the rest of the packet */
	struct rte_eth_rxconf rxq = di.default_rxconf;
	rxq.offloads = RTE_ETH_RX_OFFLOAD_BUFFER_SPLIT;
	rxq.rx_seg = seg;
	rxq.rx_nseg = 2;
	rc = rte_eth_rx_queue_setup(port, 0, 256, SOCKET_ID_ANY, &rxq, NULL);
	printf("  rx_queue_setup(BUFFER_SPLIT, 2 segs) -> %s\n", rc_str(rc));

	/* Multi-mempool Rx: two pools of different sizes for one queue. */
	struct rte_mempool *pools[2] = { hdr_mp, mp };
	rxq = di.default_rxconf;
	rxq.rx_mempools = pools;
	rxq.rx_nmempool = 2;
	rc = rte_eth_rx_queue_setup(port, 0, 256, SOCKET_ID_ANY, &rxq, NULL);
	printf("  rx_queue_setup(rx_mempools, 2 pools) -> %s\n", rc_str(rc));

	/* And the normal single-pool queue, which must work. */
	rc = rte_eth_rx_queue_setup(port, 0, 256, SOCKET_ID_ANY, NULL, mp);
	printf("  rx_queue_setup(single pool) -> %s\n", rc_str(rc));
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	setvbuf(stdout, NULL, _IOLBF, 0);

	struct rte_mempool *mp = rte_pktmbuf_pool_create("mp", 2047, 32, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE, SOCKET_ID_ANY);
	/* a small pool for headers: 128 B of data room after the headroom */
	struct rte_mempool *hdr_mp = rte_pktmbuf_pool_create("hdr", 1023, 32, 0,
			RTE_PKTMBUF_HEADROOM + 128, SOCKET_ID_ANY);
	if (mp == NULL || hdr_mp == NULL)
		rte_exit(EXIT_FAILURE, "pool: %s\n", rte_strerror(rte_errno));

	printf("ports: %u   ('*' = also settable per queue)\n",
	       rte_eth_dev_count_avail());
	uint16_t port;
	RTE_ETH_FOREACH_DEV(port)
		probe_port(port, mp, hdr_mp);

	RTE_ETH_FOREACH_DEV(port)
		rte_eth_dev_close(port);
	rte_eal_cleanup();
	return 0;
}
