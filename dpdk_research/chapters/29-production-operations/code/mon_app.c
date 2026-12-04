/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 29: mon_app.c - a forwarder with a seeded fault, to practise the
 * golden-signals runbook on live telemetry.
 *
 * Port 0 is net_pcap reading a large capture; every received frame is sent
 * back out (tx_pcap=/dev/null). The fault: one frame in every --leak N is
 * never freed (think "an error path forgot rte_pktmbuf_free"). The pool
 * slowly drains; once it is empty the PMD cannot allocate receive buffers
 * and its rx_nombuf counter starts to climb while rx stops.
 *
 * The receive loop is paced (--poll-us, busy-waiting like a real PMD loop,
 * so "top" shows 100% CPU the whole time) to keep the pcap from being read
 * in a fraction of a second. The lcore reports its busy/total cycles through
 * rte_lcore_register_usage_cb(), which feeds /eal/lcore/usage: that, not
 * top, tells you how much work the core really does.
 *
 *   ./mon_app -l 0 --no-pci --no-huge -m 128 --file-prefix=ch29-mon \
 *       --vdev=net_pcap0,rx_pcap=big.pcap,tx_pcap=/dev/null -- \
 *       [--leak 16] [--pool 4095] [--poll-us 1000] [--seconds 6]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <signal.h>
#include <getopt.h>

#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_lcore.h>
#include <rte_cycles.h>

#define BURST 32

static volatile bool quit;
static void on_signal(int s) { (void)s; quit = true; }

/* Written by the lcore loop, read by the telemetry thread on request.
 * Plain 64-bit loads/stores are atomic on x86-64; use rte_atomic_* or
 * RTE_LCORE_VAR for anything more than a monitoring counter (ch14). */
static uint64_t busy_cycles, total_cycles;

static int
usage_cb(unsigned int lcore_id, struct rte_lcore_usage *u)
{
	if (lcore_id != rte_get_main_lcore())
		return -1;                     /* only lcore 0 polls */
	u->total_cycles = total_cycles;
	u->busy_cycles = busy_cycles;
	return 0;
}

int
main(int argc, char **argv)
{
	static const struct option lo[] = {
		{ "leak", required_argument, NULL, 'l' },
		{ "pool", required_argument, NULL, 'p' },
		{ "poll-us", required_argument, NULL, 'u' },
		{ "seconds", required_argument, NULL, 's' },
		{ NULL, 0, NULL, 0 } };
	unsigned int leak = 16, pool_n = 4095, poll_us = 1000, seconds = 6;
	uint64_t leaked = 0, seen = 0, end, start;
	struct rte_eth_conf conf = { 0 };
	struct rte_eth_stats st;
	struct rte_mempool *mp;
	int ret, opt;

	ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	while ((opt = getopt_long(argc, argv, "", lo, NULL)) != -1) {
		switch (opt) {
		case 'l': leak = atoi(optarg); break;
		case 'p': pool_n = atoi(optarg); break;
		case 'u': poll_us = atoi(optarg); break;
		case 's': seconds = atoi(optarg); break;
		}
	}
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	rte_lcore_register_usage_cb(usage_cb);

	/* cache 0: every mbuf is visible in the common pool count, so the
	 * telemetry view of "in use" is exact */
	mp = rte_pktmbuf_pool_create("mon_pool", pool_n, 0, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL || rte_eth_dev_configure(0, 1, 1, &conf) < 0 ||
	    rte_eth_rx_queue_setup(0, 0, 512, rte_eth_dev_socket_id(0), NULL, mp) < 0 ||
	    rte_eth_tx_queue_setup(0, 0, 512, rte_eth_dev_socket_id(0), NULL) < 0 ||
	    rte_eth_dev_start(0) < 0)
		rte_exit(EXIT_FAILURE, "port 0 setup failed\n");
	printf("mon_app: pool=%u mbufs, leaking 1 frame in %u, poll every %u us, %u s\n",
	       pool_n, leak, poll_us, seconds);
	fflush(stdout);

	start = rte_get_tsc_cycles();
	end = start + rte_get_tsc_hz() * seconds;
	while (!quit && rte_get_tsc_cycles() < end) {
		struct rte_mbuf *pkts[BURST], *keep[BURST];
		uint64_t t0 = rte_get_tsc_cycles(), t1;
		uint16_t n = rte_eth_rx_burst(0, 0, pkts, BURST), k = 0, sent;

		for (uint16_t i = 0; i < n; i++) {
			if (leak && ++seen % leak == 0)
				leaked++;          /* the bug: dropped on the floor */
			else
				keep[k++] = pkts[i];
		}
		if (k) {
			sent = rte_eth_tx_burst(0, 0, keep, k);
			rte_pktmbuf_free_bulk(keep + sent, k - sent);
		}
		t1 = rte_get_tsc_cycles();
		if (n > 0)
			busy_cycles += t1 - t0;   /* only polls that did work */
		rte_delay_us_block(poll_us);       /* pacing, still "100% CPU" */
		total_cycles = rte_get_tsc_cycles() - start;
	}
	rte_eth_stats_get(0, &st);
	printf("mon_app: rx=%llu tx=%llu rx_nombuf=%llu leaked=%llu pool_in_use=%u\n",
	       (unsigned long long)st.ipackets, (unsigned long long)st.opackets,
	       (unsigned long long)st.rx_nombuf, (unsigned long long)leaked,
	       rte_mempool_in_use_count(mp));
	rte_eth_dev_stop(0);
	rte_eth_dev_close(0);
	rte_eal_cleanup();
	return 0;
}
