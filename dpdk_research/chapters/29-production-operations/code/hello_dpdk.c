/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 29: hello_dpdk.c - the "service" used by every production lab.
 *
 * A deliberately small DPDK program that does what a real service does at
 * start-up, and reports how long each step took:
 *
 *   1. rte_eal_init()           (memory, runtime dir, telemetry socket, buses)
 *   2. one mbuf pool + every port configured with 1 Rx / 1 Tx queue, started
 *   3. optionally stays alive for --hold S seconds (so other scripts can look
 *      at /run/dpdk/<prefix>, kill it, read its telemetry socket, ...)
 *   4. stops the ports and calls rte_eal_cleanup()
 *
 * The last line it prints is machine readable, for restart_budget.sh:
 *   BUDGET init_us=<n> ports_us=<n> total_us=<n>
 *
 *   ./hello_dpdk -l 0 --no-pci --no-huge -m 64 --file-prefix=ch29-hello \
 *       --vdev=net_null0 -- [--hold S] [--quiet]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <getopt.h>

#include <rte_eal.h>
#include <rte_version.h>
#include <rte_lcore.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_cycles.h>

#define NB_MBUF   1023     /* small pool: start-up cost should not depend on it */
#define RING_SIZE 256

static volatile bool quit;
static void on_signal(int s) { (void)s; quit = true; }

/* Wall-clock microseconds; CLOCK_MONOTONIC works before rte_eal_init(),
 * unlike the TSC helpers, which need the EAL to have calibrated the TSC. */
static uint64_t now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000u + ts.tv_nsec / 1000;
}

static int port_up(uint16_t port, struct rte_mempool *mp)
{
	struct rte_eth_conf conf;
	int ret;

	memset(&conf, 0, sizeof(conf));
	ret = rte_eth_dev_configure(port, 1, 1, &conf);
	if (ret == 0)
		ret = rte_eth_rx_queue_setup(port, 0, RING_SIZE,
				rte_eth_dev_socket_id(port), NULL, mp);
	if (ret == 0)
		ret = rte_eth_tx_queue_setup(port, 0, RING_SIZE,
				rte_eth_dev_socket_id(port), NULL);
	if (ret == 0)
		ret = rte_eth_dev_start(port);
	return ret;
}

int main(int argc, char **argv)
{
	static const struct option longopts[] = {
		{ "hold",  required_argument, NULL, 'h' },
		{ "quiet", no_argument,       NULL, 'q' },
		{ NULL, 0, NULL, 0 }
	};
	unsigned int hold = 0;
	bool quiet = false;
	uint64_t t0, t1, t2;
	uint16_t port, nb_ports = 0;
	struct rte_mempool *mp = NULL;
	int ret, opt;

	t0 = now_us();
	ret = rte_eal_init(argc, argv);
	if (ret < 0) {
		/* rte_errno says why; the EAL already logged the details. */
		fprintf(stderr, "hello_dpdk: rte_eal_init failed: %s\n",
			rte_strerror(rte_errno));
		return 1;
	}
	t1 = now_us();
	argc -= ret;
	argv += ret;

	while ((opt = getopt_long(argc, argv, "", longopts, NULL)) != -1) {
		if (opt == 'h')
			hold = (unsigned int)atoi(optarg);
		else if (opt == 'q')
			quiet = true;
	}
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);

	if (!quiet) {
		/* rte_version() is the run-time version of the library we are
		 * linked with; RTE_VERSION is the compile-time one. They differ
		 * when a shared-library app runs on a newer DPDK. */
		printf("%s (built against %d.%02d), %u lcore(s), %u port(s)\n",
		       rte_version(), RTE_VER_YEAR, RTE_VER_MONTH,
		       rte_lcore_count(), rte_eth_dev_count_avail());
		printf("runtime dir: %s  hugepages: %s  IOVA: %s\n",
		       rte_eal_get_runtime_dir(),
		       rte_eal_has_hugepages() ? "yes" : "no",
		       rte_eal_iova_mode() == RTE_IOVA_VA ? "VA" : "PA");
	}
#if RTE_VERSION < RTE_VERSION_NUM(25, 11, 0, 0)
#error "this chapter targets DPDK 25.11 or newer"
#endif

	nb_ports = rte_eth_dev_count_avail();
	if (nb_ports > 0) {
		mp = rte_pktmbuf_pool_create("ch29_pool", NB_MBUF, 0, 0,
				RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
		if (mp == NULL) {
			fprintf(stderr, "pool: %s\n", rte_strerror(rte_errno));
			rte_eal_cleanup();
			return 1;
		}
		RTE_ETH_FOREACH_DEV(port) {
			ret = port_up(port, mp);
			if (ret < 0)
				fprintf(stderr, "port %u: %s\n", port, rte_strerror(-ret));
		}
	}
	t2 = now_us();

	if (hold > 0) {
		if (!quiet)
			printf("holding for %u s (pid %d)\n", hold, (int)getpid());
		fflush(stdout);
		for (unsigned int i = 0; i < hold * 10 && !quit; i++)
			usleep(100000);
	}

	RTE_ETH_FOREACH_DEV(port) {
		rte_eth_dev_stop(port);
		rte_eth_dev_close(port);
	}
	rte_mempool_free(mp);
	printf("BUDGET init_us=%llu ports_us=%llu total_us=%llu\n",
	       (unsigned long long)(t1 - t0), (unsigned long long)(t2 - t1),
	       (unsigned long long)(t2 - t0));
	fflush(stdout);
	return rte_eal_cleanup() == 0 ? 0 : 1;
}
