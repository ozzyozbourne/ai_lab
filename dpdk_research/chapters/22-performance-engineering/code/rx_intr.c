/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 22: rx_intr.c - Rx interrupts from scratch.
 *
 * A poll-mode loop burns 100% of a CPU even when no packet arrives. The
 * ethdev Rx-interrupt API lets an lcore sleep when its queue is idle:
 *
 *   setup:  port_conf.intr_conf.rxq = 1                 (before configure)
 *           rte_eth_dev_rx_intr_ctl_q(port, q, RTE_EPOLL_PER_THREAD,
 *                                     RTE_INTR_EVENT_ADD, data)
 *   loop:   poll; after N empty polls in a row:
 *             rte_eth_dev_rx_intr_enable(port, q)     arm
 *             poll ONCE more                          close the race window
 *             rte_epoll_wait(RTE_EPOLL_PER_THREAD, ...)  sleep
 *             rte_eth_dev_rx_intr_disable(port, q)    back to polling
 *
 * Why the extra poll? A packet that lands after the last empty poll but
 * before the interrupt is armed raised no interrupt (it was disabled). On a
 * NIC whose interrupt fires only for NEW descriptors, that packet waits in
 * the ring until the next packet (or the epoll timeout) wakes us.
 *
 * The port is net_tap: its "interrupt" is the tap file descriptor itself,
 * registered edge-triggered (EPOLLET) in the per-thread epoll instance. The
 * Python sender (run.sh) writes bursts into the kernel side of the tap
 * interface every 200 ms, each frame carrying its CLOCK_MONOTONIC send time,
 * so we can print the wake-up latency.
 *
 *   ./rx_intr -l 0 --no-pci --no-huge -m 128 --file-prefix=ch22-intr \
 *       --vdev=net_tap0,iface=ch22tap1 -- [--busy] [--no-repoll]
 *       [--gap-us U] [--empty N] [--timeout-ms T] [--seconds S]
 *   --busy        never sleep (classic poll mode) for comparison
 *   --no-repoll   skip the re-poll after arming (shows what it was for)
 *   --gap-us U    busy-wait U us between the last poll and the arm, which
 *                 widens the race window on purpose (default 0)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <getopt.h>
#include <inttypes.h>
#include <time.h>
#include <sys/resource.h>

#include <rte_eal.h>
#include <rte_common.h>
#include <rte_cycles.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_ether.h>
#include <rte_interrupts.h>
#include <rte_epoll.h>

#define BURST 32
#define ETH_P_CH22 0x88B5          /* IEEE "local experimental" EtherType */
#define MAGIC 0x43483232494e5452ULL /* "CH22INTR" */

struct probe {                       /* payload written by the sender */
	uint64_t magic;
	uint64_t send_ns;            /* CLOCK_MONOTONIC at send time */
};

struct counters {
	uint64_t pkts, probes, polls, empty_polls;
	uint64_t arms;               /* rte_eth_dev_rx_intr_enable() calls */
	uint64_t repoll_hits;        /* the re-poll after arming found packets */
	uint64_t wakeups;            /* rte_epoll_wait() returned an event */
	uint64_t timeouts;           /* rte_epoll_wait() timed out */
	uint64_t empty_wakeups;      /* woke up, but the first poll was empty */
	double lat_sum_us, lat_max_us;
};

static uint64_t
now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

/* "Process" a burst: free the mbufs, account latency of probe frames. */
static void
consume(struct rte_mbuf **m, uint16_t n, struct counters *c)
{
	uint64_t t = now_ns();
	uint16_t i;

	for (i = 0; i < n; i++) {
		struct rte_ether_hdr *eth = rte_pktmbuf_mtod(m[i], struct rte_ether_hdr *);

		if (eth->ether_type == rte_cpu_to_be_16(ETH_P_CH22) &&
		    rte_pktmbuf_data_len(m[i]) >= sizeof(*eth) + sizeof(struct probe)) {
			struct probe p;

			memcpy(&p, eth + 1, sizeof(p));
			if (p.magic == MAGIC && t > p.send_ns) {
				double us = (t - p.send_ns) / 1000.0;

				c->probes++;
				c->lat_sum_us += us;
				if (us > c->lat_max_us)
					c->lat_max_us = us;
			}
		}
		rte_pktmbuf_free(m[i]);
	}
	c->pkts += n;
}

int
main(int argc, char **argv)
{
	static const struct option lopts[] = {
		{"busy", no_argument, NULL, 'b'},
		{"no-repoll", no_argument, NULL, 'n'},
		{"gap-us", required_argument, NULL, 'g'},
		{"empty", required_argument, NULL, 'e'},
		{"timeout-ms", required_argument, NULL, 't'},
		{"seconds", required_argument, NULL, 's'},
		{NULL, 0, NULL, 0}
	};
	struct rte_eth_conf conf = {0};
	struct rte_mbuf *m[BURST];
	struct counters c = {0};
	struct rte_mempool *pool;
	struct rusage ru;
	bool busy = false, repoll = true;
	unsigned int gap_us = 0, empty_max = 64, seconds = 4;
	int timeout_ms = 100, ret, opt;
	uint64_t deadline, t_start;
	uint32_t empty = 0;
	uint16_t port = 0, n;
	double cpu_s, wall_s;

	ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	while ((opt = getopt_long(argc, argv, "", lopts, NULL)) != -1) {
		switch (opt) {
		case 'b': busy = true; break;
		case 'n': repoll = false; break;
		case 'g': gap_us = atoi(optarg); break;
		case 'e': empty_max = atoi(optarg); break;
		case 't': timeout_ms = atoi(optarg); break;
		case 's': seconds = atoi(optarg); break;
		default: rte_exit(EXIT_FAILURE, "bad option\n");
		}
	}
	if (rte_eth_dev_count_avail() < 1)
		rte_exit(EXIT_FAILURE, "need one port (--vdev=net_tap0,iface=...)\n");

	pool = rte_pktmbuf_pool_create("pool", 2047, 128, 0,
				       RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (pool == NULL)
		rte_exit(EXIT_FAILURE, "mbuf pool: %s\n", rte_strerror(rte_errno));

	/* 1. ask for Rx-queue interrupts BEFORE rte_eth_dev_configure() */
	conf.intr_conf.rxq = busy ? 0 : 1;
	if ((ret = rte_eth_dev_configure(port, 1, 1, &conf)) < 0 ||
	    (ret = rte_eth_rx_queue_setup(port, 0, 512, rte_eth_dev_socket_id(port),
					  NULL, pool)) < 0 ||
	    (ret = rte_eth_tx_queue_setup(port, 0, 512, rte_eth_dev_socket_id(port),
					  NULL)) < 0 ||
	    (ret = rte_eth_dev_start(port)) < 0)
		rte_exit(EXIT_FAILURE, "port setup: %s\n", rte_strerror(-ret));
	rte_eth_dev_set_link_up(port);           /* tap: ifconfig up */

	/* 2. add queue 0's event fd to THIS thread's epoll instance */
	if (!busy) {
		ret = rte_eth_dev_rx_intr_ctl_q(port, 0, RTE_EPOLL_PER_THREAD,
						RTE_INTR_EVENT_ADD,
						(void *)(uintptr_t)0xC22);
		if (ret < 0)
			rte_exit(EXIT_FAILURE, "rx_intr_ctl_q: %s\n", rte_strerror(-ret));
		/* the queue starts with its interrupt disabled */
		rte_eth_dev_rx_intr_disable(port, 0);
	}
	printf("rx_intr: mode=%s, re-poll=%s, empty polls before sleep=%u, "
	       "gap=%u us, epoll timeout=%d ms, %u s\n",
	       busy ? "busy-poll" : "interrupt", repoll ? "yes" : "NO",
	       empty_max, gap_us, timeout_ms, seconds);
	fflush(stdout);

	t_start = rte_get_tsc_cycles();
	deadline = t_start + (uint64_t)seconds * rte_get_tsc_hz();
	while (rte_get_tsc_cycles() < deadline) {
		n = rte_eth_rx_burst(port, 0, m, BURST);
		c.polls++;
		if (n > 0) {
			consume(m, n, &c);
			empty = 0;
			continue;
		}
		c.empty_polls++;
		if (busy || ++empty < empty_max)
			continue;

		/* 3. idle long enough: prepare to sleep */
		if (gap_us)
			rte_delay_us_block(gap_us);   /* widen the window on purpose */
		rte_eth_dev_rx_intr_enable(port, 0);
		c.arms++;
		if (repoll) {
			/* 4. a packet may have arrived after the last empty poll
			 * and before the arm: look once more before sleeping */
			n = rte_eth_rx_burst(port, 0, m, BURST);
			c.polls++;
			if (n > 0) {
				c.repoll_hits++;
				rte_eth_dev_rx_intr_disable(port, 0);
				consume(m, n, &c);
				empty = 0;
				continue;
			}
		}
		/* 5. sleep until the queue's fd fires or the timeout expires */
		{
			struct rte_epoll_event ev[1];
			int k = rte_epoll_wait(RTE_EPOLL_PER_THREAD, ev, 1, timeout_ms);

			if (k > 0)
				c.wakeups++;
			else
				c.timeouts++;
		}
		/* 6. back to polling mode */
		rte_eth_dev_rx_intr_disable(port, 0);
		empty = 0;
		n = rte_eth_rx_burst(port, 0, m, BURST);
		c.polls++;
		if (n == 0)
			c.empty_wakeups++;
		else
			consume(m, n, &c);
	}

	wall_s = (double)(rte_get_tsc_cycles() - t_start) / rte_get_tsc_hz();
	getrusage(RUSAGE_SELF, &ru);
	cpu_s = ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6 +
		ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6;

	printf("packets %" PRIu64 " (probes %" PRIu64 ")  polls %" PRIu64
	       "  empty polls %" PRIu64 "\n", c.pkts, c.probes, c.polls, c.empty_polls);
	if (!busy)
		printf("arms %" PRIu64 "  re-poll hits %" PRIu64 "  wakeups %" PRIu64
		       "  timeouts %" PRIu64 "  empty wakeups %" PRIu64 "\n",
		       c.arms, c.repoll_hits, c.wakeups, c.timeouts, c.empty_wakeups);
	printf("latency send->rx: avg %.1f us, max %.1f us\n",
	       c.probes ? c.lat_sum_us / c.probes : 0.0, c.lat_max_us);
	printf("CPU time %.2f s over %.2f s wall = %.1f%% of one CPU "
	       "(includes ~0.1 s of EAL start-up)\n",
	       cpu_s, wall_s, 100.0 * cpu_s / wall_s);

	{
		struct rte_eth_stats es;

		if (rte_eth_stats_get(port, &es) == 0)
			printf("port stats: ipackets %" PRIu64 " ierrors %" PRIu64
			       " imissed %" PRIu64 " rx_nombuf %" PRIu64 "\n",
			       es.ipackets, es.ierrors, es.imissed, es.rx_nombuf);
	}
	if (!busy)
		rte_eth_dev_rx_intr_ctl_q(port, 0, RTE_EPOLL_PER_THREAD,
					  RTE_INTR_EVENT_DEL, NULL);
	rte_eth_dev_stop(port);
	rte_eth_dev_close(port);
	rte_eal_cleanup();
	return 0;
}
