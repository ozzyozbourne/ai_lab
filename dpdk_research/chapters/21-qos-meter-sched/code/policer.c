/* SPDX-License-Identifier: BSD-3-Clause
 *
 * policer.c - Chapter 21: a per-flow trTCM policer with a policy table.
 *
 * Packets come from a pcap file (net_pcap). Each source IP is one flow with
 * its own trTCM meter (CIR 1 MB/s, PIR 2 MB/s). The meter colours every
 * packet; the POLICY TABLE turns the colour into an action:
 *
 *      green  -> pass, DSCP unchanged (AF11)
 *      yellow -> pass, re-mark DSCP to at least AF12 ("drop me first
 *                downstream"); a packet that already carries AF13 keeps it,
 *                because a policer may raise drop precedence, never lower it
 *      red    -> drop
 *
 * The clock: a meter needs "now" in TSC cycles. When we replay a trace, the
 * right "now" is the time the packet was CAPTURED, not the time we read it
 * (the pcap PMD delivers the whole second of traffic in a few ms). net_pcap
 * offers RTE_ETH_RX_OFFLOAD_TIMESTAMP: it puts the pcap timestamp (ns) into
 * the standard Rx timestamp mbuf dynamic field, and we convert ns -> cycles.
 *
 * Build with -DCOLOR_AWARE=1 (solutions/policer_aware.c) for exercise 1: the
 * incoming DSCP (AF11/AF12/AF13) becomes the input colour.
 *
 * run: ./policer -l 0 --no-pci --no-huge -m 128 --file-prefix=ch21-pol \
 *        --vdev=net_pcap0,rx_pcap=traffic.pcap,tx_pcap=policed.pcap
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_mbuf_dyn.h>
#include <rte_ether.h>
#include <rte_ip.h>
#include <rte_cycles.h>
#include <rte_meter.h>

#include "ch21_port.h"

#ifndef COLOR_AWARE
#define COLOR_AWARE 0
#endif

#define BURST     32
#define NB_FLOWS  256                   /* flow id = last byte of source IP */

#define DSCP_AF11 10                    /* low drop precedence    (green)  */
#define DSCP_AF12 12                    /* medium drop precedence (yellow) */
#define DSCP_AF13 14                    /* high drop precedence   (red)    */

/* ---- the policy table: one row per OUTPUT colour of the meter ---- */
enum action { ACT_PASS, ACT_REMARK, ACT_DROP };
struct policy { enum action act; uint8_t dscp; const char *text; };
static const struct policy policy_table[RTE_COLORS] = {
	[RTE_COLOR_GREEN]  = { ACT_PASS,   0,         "pass" },
	[RTE_COLOR_YELLOW] = { ACT_REMARK, DSCP_AF12, "pass, re-mark DSCP >= AF12" },
	[RTE_COLOR_RED]    = { ACT_DROP,   0,         "drop" },
};

/* ---- meters: one shared profile, one run-time context per flow ---- */
static struct rte_meter_trtcm_params params = {
	.cir = 1000000, .pir = 2000000, .cbs = 10000, .pbs = 10000 };
static struct rte_meter_trtcm_profile profile;
static struct rte_meter_trtcm meters[NB_FLOWS];

struct flow_stats { uint64_t pkts, color[RTE_COLORS], passed, bytes_out; };
static struct flow_stats fst[NB_FLOWS];

static int ts_off = -1;                  /* offset of the Rx timestamp dynfield */
static uint64_t ts_flag;                 /* ol_flags bit meaning "timestamp valid" */

#if COLOR_AWARE
/* Map the DSCP that arrived with the packet to an input colour. */
static enum rte_color
dscp_to_color(uint8_t dscp)
{
	switch (dscp) {
	case DSCP_AF13: return RTE_COLOR_RED;
	case DSCP_AF12: return RTE_COLOR_YELLOW;
	default:        return RTE_COLOR_GREEN;
	}
}
#endif

/* Re-mark to at least 'dscp': within the AF1x class a larger code point
 * means higher drop precedence (AF11=10 < AF12=12 < AF13=14). A DiffServ
 * policer may make a packet MORE droppable, never less, so an AF13 packet
 * that the meter colours yellow stays AF13. Keeps the 2 ECN bits and fixes
 * the header checksum when the DSCP changes. */
static void
set_dscp(struct rte_ipv4_hdr *ip, uint8_t dscp)
{
	uint8_t cur = ip->type_of_service >> 2;

	if (cur >= DSCP_AF11 && cur <= DSCP_AF13 && cur >= dscp)
		return;                 /* already at least this droppable */
	ip->type_of_service = (uint8_t)((dscp << 2) | (ip->type_of_service & 0x3));
	ip->hdr_checksum = 0;
	ip->hdr_checksum = rte_ipv4_cksum(ip);
}

int
main(int argc, char **argv)
{
	uint16_t port = 0;
	struct rte_mempool *mp;
	uint64_t hz, base_cyc = 0, base_ns = 0;
	int have_base = 0;

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	if (rte_eth_dev_count_avail() < 1)
		rte_exit(EXIT_FAILURE, "need one port (--vdev=net_pcap0,rx_pcap=...,tx_pcap=...)\n");

	mp = rte_pktmbuf_pool_create("pol_pool", 4095, 128, 0,
				     RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "mbuf pool: %s\n", rte_strerror(rte_errno));

	/* Ask for Rx timestamps. The PMD registers the dynamic field when the
	 * offload is enabled; we look up where it lives in the mbuf. */
	if (!(ch21_port_init(port, mp, RTE_ETH_RX_OFFLOAD_TIMESTAMP) &
	      RTE_ETH_RX_OFFLOAD_TIMESTAMP))
		rte_exit(EXIT_FAILURE, "port has no Rx timestamp offload\n");
	if (rte_mbuf_dyn_rx_timestamp_register(&ts_off, &ts_flag) != 0)
		rte_exit(EXIT_FAILURE, "timestamp dynfield lookup failed\n");

	hz = rte_get_tsc_hz();
	if (rte_meter_trtcm_profile_config(&profile, &params) != 0)
		rte_exit(EXIT_FAILURE, "bad meter profile\n");
	for (int i = 0; i < NB_FLOWS; i++)
		rte_meter_trtcm_config(&meters[i], &profile);   /* stamps "now" */

	printf("trTCM per flow: CIR %" PRIu64 " B/s, PIR %" PRIu64 " B/s, CBS %" PRIu64
	       " B, PBS %" PRIu64 " B, mode: %s\n", params.cir, params.pir, params.cbs,
	       params.pbs, COLOR_AWARE ? "colour-aware (input colour from DSCP)" : "colour-blind");
	printf("policy: green -> %s | yellow -> %s | red -> %s\n",
	       policy_table[0].text, policy_table[1].text, policy_table[2].text);

	struct rte_mbuf *rx[BURST], *tx[BURST];
	uint64_t idle = 0, total = 0, dropped = 0;
	while (idle < 2000000) {            /* pcap EOF: stop after ~2M empty polls */
		uint16_t n = rte_eth_rx_burst(port, 0, rx, BURST), ntx = 0;
		if (n == 0) {
			if (total)
				idle++;
			continue;
		}
		idle = 0;
		for (uint16_t i = 0; i < n; i++) {
			struct rte_mbuf *m = rx[i];
			struct rte_ipv4_hdr *ip = rte_pktmbuf_mtod_offset(m,
					struct rte_ipv4_hdr *, sizeof(struct rte_ether_hdr));
			uint32_t len = rte_be_to_cpu_16(ip->total_length);  /* police L3 bytes */
			uint8_t flow = (uint8_t)(rte_be_to_cpu_32(ip->src_addr) & 0xff);
			uint64_t ns = *RTE_MBUF_DYNFIELD(m, ts_off, rte_mbuf_timestamp_t *);

			/* trace time -> meter time: cycles since the first packet,
			 * added to a base taken after the meters were configured */
			if (!have_base) {
				base_ns = ns;
				base_cyc = rte_get_tsc_cycles();
				have_base = 1;
			}
			uint64_t now = base_cyc +
				(uint64_t)((double)(ns - base_ns) * (double)hz / 1e9);

#if COLOR_AWARE
			enum rte_color in = dscp_to_color(ip->type_of_service >> 2);
			enum rte_color c = rte_meter_trtcm_color_aware_check(&meters[flow],
						&profile, now, len, in);
#else
			enum rte_color c = rte_meter_trtcm_color_blind_check(&meters[flow],
						&profile, now, len);
#endif
			const struct policy *p = &policy_table[c];
			fst[flow].pkts++;
			fst[flow].color[c]++;
			total++;
			if (p->act == ACT_DROP) {
				rte_pktmbuf_free(m);
				dropped++;
				continue;
			}
			if (p->act == ACT_REMARK)
				set_dscp(ip, p->dscp);
			fst[flow].passed++;
			fst[flow].bytes_out += len;
			tx[ntx++] = m;
		}
		uint16_t sent = rte_eth_tx_burst(port, 0, tx, ntx);
		for (uint16_t i = sent; i < ntx; i++)
			rte_pktmbuf_free(tx[i]);
	}

	printf("\nflow (src IP)   offered   green  yellow   red   passed  out rate\n");
	for (int f = 0; f < NB_FLOWS; f++) {
		if (fst[f].pkts == 0)
			continue;
		printf("10.21.0.%-3d     %5" PRIu64 "     %5" PRIu64 "  %5" PRIu64 "  %5" PRIu64
		       "   %5" PRIu64 "  %.2f MB/s\n", f, fst[f].pkts, fst[f].color[0],
		       fst[f].color[1], fst[f].color[2], fst[f].passed,
		       fst[f].bytes_out / 1e6);    /* the trace lasts exactly 1 s */
	}
	printf("total %" PRIu64 " packets, %" PRIu64 " dropped by the policer\n", total, dropped);

	rte_eth_dev_stop(port);
	rte_eth_dev_close(port);
	rte_eal_cleanup();
	return 0;
}
