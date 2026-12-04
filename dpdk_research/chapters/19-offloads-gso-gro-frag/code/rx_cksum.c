/* SPDX-License-Identifier: BSD-3-Clause
 *
 * rx_cksum.c - Chapter 19: RX checksum offload flags on net_tap.
 *
 * inject.py writes five hand-made frames into the kernel side of the tap:
 *   good UDP, UDP with a bad IP checksum, UDP with a bad UDP checksum,
 *   UDP with checksum 0 ("no checksum" in IPv4), and a good TCP segment.
 * This program receives them and decodes the RX checksum bits of ol_flags.
 *
 *   ./rx_cksum <EAL args> -- off   # RX checksum offload NOT enabled
 *   ./rx_cksum <EAL args> -- on    # RTE_ETH_RX_OFFLOAD_CHECKSUM enabled
 *
 * With "off" every packet says UNKNOWN: the driver promises nothing and the
 * application must verify in software if it cares. With "on" net_tap (in
 * software, like a NIC would in hardware) reports GOOD, BAD or NONE.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_ip.h>
#include <rte_cycles.h>

#define PORT 0
static volatile int quit;
static void on_sig(int s) { (void)s; quit = 1; }

static const char *
ip_state(uint64_t f)
{
	switch (f & RTE_MBUF_F_RX_IP_CKSUM_MASK) {
	case RTE_MBUF_F_RX_IP_CKSUM_GOOD: return "GOOD";
	case RTE_MBUF_F_RX_IP_CKSUM_BAD:  return "BAD";
	case RTE_MBUF_F_RX_IP_CKSUM_NONE: return "NONE";
	default:                          return "UNKNOWN";
	}
}

static const char *
l4_state(uint64_t f)
{
	switch (f & RTE_MBUF_F_RX_L4_CKSUM_MASK) {
	case RTE_MBUF_F_RX_L4_CKSUM_GOOD: return "GOOD";
	case RTE_MBUF_F_RX_L4_CKSUM_BAD:  return "BAD";
	case RTE_MBUF_F_RX_L4_CKSUM_NONE: return "NONE";
	default:                          return "UNKNOWN";
	}
}

int
main(int argc, char **argv)
{
	int n = rte_eal_init(argc, argv);
	if (n < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= n; argv += n;
	int on = argc > 1 && strcmp(argv[1], "on") == 0;
	signal(SIGINT, on_sig);
	setvbuf(stdout, NULL, _IOLBF, 0);

	struct rte_mempool *mp = rte_pktmbuf_pool_create("mp", 2047, 32, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE, SOCKET_ID_ANY);
	struct rte_eth_dev_info di;
	if (mp == NULL || rte_eth_dev_info_get(PORT, &di) != 0)
		rte_exit(EXIT_FAILURE, "setup failed\n");

	struct rte_eth_conf conf = {0};
	if (on)  /* request only what the port can do */
		conf.rxmode.offloads = RTE_ETH_RX_OFFLOAD_CHECKSUM & di.rx_offload_capa;
	printf("RX checksum offload %s (rxmode.offloads=0x%" PRIx64 ")\n",
	       on ? "ON" : "OFF", conf.rxmode.offloads);
	if (rte_eth_dev_configure(PORT, 1, 1, &conf) != 0 ||
	    rte_eth_tx_queue_setup(PORT, 0, 256, SOCKET_ID_ANY, NULL) != 0 ||
	    rte_eth_rx_queue_setup(PORT, 0, 256, SOCKET_ID_ANY, NULL, mp) != 0 ||
	    rte_eth_dev_start(PORT) != 0)
		rte_exit(EXIT_FAILURE, "port setup failed\n");

	unsigned int other = 0, shown = 0;
	uint64_t end = rte_get_tsc_cycles() + 6 * rte_get_tsc_hz();
	while (!quit && rte_get_tsc_cycles() < end && shown < 5) {
		struct rte_mbuf *b[32];
		uint16_t nb = rte_eth_rx_burst(PORT, 0, b, 32);
		for (uint16_t i = 0; i < nb; i++) {
			struct rte_mbuf *m = b[i];
			/* Only the injected test frames: IPv4 from 10.19.2.2.
			 * The kernel also sends IPv6 router solicitations etc. */
			struct rte_ipv4_hdr *ip = rte_pktmbuf_mtod_offset(m,
					struct rte_ipv4_hdr *, 14);
			if ((m->packet_type & RTE_PTYPE_L3_MASK) != RTE_PTYPE_L3_IPV4 ||
			    ip->src_addr != rte_cpu_to_be_32(RTE_IPV4(10, 19, 2, 2))) {
				other++;
				rte_pktmbuf_free(m);
				continue;
			}
			char pt[96];
			rte_get_ptype_name(m->packet_type, pt, sizeof(pt));
			/* the injector puts a label in the first payload bytes */
			const char *label = rte_pktmbuf_mtod_offset(m, const char *,
				14 + 20 + ((m->packet_type & RTE_PTYPE_L4_MASK) ==
					   RTE_PTYPE_L4_TCP ? 20 : 8));
			printf("  %-10.10s ptype=%-28s ol_flags=0x%03" PRIx64
			       "  IP=%-7s L4=%s\n", label, pt,
			       m->ol_flags & 0xfff, ip_state(m->ol_flags),
			       l4_state(m->ol_flags));
			shown++;
			rte_pktmbuf_free(m);
		}
	}
	printf("  (%u other frames from the kernel ignored)\n", other);
	rte_eth_dev_stop(PORT);
	rte_eth_dev_close(PORT);
	rte_eal_cleanup();
	return 0;
}
