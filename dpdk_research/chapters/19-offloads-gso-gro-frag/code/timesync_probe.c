/* SPDX-License-Identifier: BSD-3-Clause
 *
 * timesync_probe.c - Chapter 19: what timestamping can each port do here?
 *
 * 1. For every port, call the IEEE 1588 (timesync) API and rte_eth_read_clock()
 *    and print the real return codes. Software PMDs have no PTP clock, so
 *    expect -ENOTSUP: this is the API a ptp4l-like daemon needs from a NIC.
 * 2. On a port that offers RTE_ETH_RX_OFFLOAD_TIMESTAMP (net_af_packet: the
 *    kernel stamps each frame), enable it, look up the timestamp dynamic
 *    field + flag, receive a few frames sent by the peer veth and print the
 *    stamp and how long ago (CLOCK_REALTIME) it was taken.
 *
 *   ./timesync_probe -l 0 --no-pci --no-huge -m 128 --file-prefix=ch19-ts \
 *       --vdev=net_null0 --vdev=net_tap0,iface=ch19tap3 \
 *       --vdev=net_af_packet0,iface=ch19c      (peer ch19d gets 3 frames)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_mbuf_dyn.h>
#include <rte_cycles.h>

static const char *
rc_str(int rc)
{
	static char buf[4][48];
	static int k;
	char *b = buf[k++ & 3];
	if (rc >= 0)
		snprintf(b, 48, "%d", rc);
	else
		snprintf(b, 48, "%d (%s)", rc, rte_strerror(-rc));
	return b;
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	setvbuf(stdout, NULL, _IOLBF, 0);

	struct rte_mempool *mp = rte_pktmbuf_pool_create("mp", 2047, 32, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE, SOCKET_ID_ANY);
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "pool\n");

	uint16_t port, ts_port = RTE_MAX_ETHPORTS;
	RTE_ETH_FOREACH_DEV(port) {
		struct rte_eth_dev_info di;
		char name[RTE_ETH_NAME_MAX_LEN];
		if (rte_eth_dev_info_get(port, &di) != 0)
			continue;
		rte_eth_dev_get_name_by_port(port, name, sizeof(name));

		struct rte_eth_conf conf = {0};
		int has_ts = !!(di.rx_offload_capa & RTE_ETH_RX_OFFLOAD_TIMESTAMP);
		if (has_ts) {
			conf.rxmode.offloads = RTE_ETH_RX_OFFLOAD_TIMESTAMP;
			ts_port = port;
		}
		if (rte_eth_dev_configure(port, 1, 1, &conf) != 0 ||
		    rte_eth_tx_queue_setup(port, 0, 256, SOCKET_ID_ANY, NULL) != 0 ||
		    rte_eth_rx_queue_setup(port, 0, 256, SOCKET_ID_ANY, NULL, mp) != 0 ||
		    rte_eth_dev_start(port) != 0)
			rte_exit(EXIT_FAILURE, "port %u setup\n", port);

		struct timespec ts;
		uint64_t clk;
		printf("port %u %-15s RX TIMESTAMP capa=%d\n", port, name, has_ts);
		printf("  timesync_enable=%s read_time=%s adjust_time=%s\n",
		       rc_str(rte_eth_timesync_enable(port)),
		       rc_str(rte_eth_timesync_read_time(port, &ts)),
		       rc_str(rte_eth_timesync_adjust_time(port, 1000)));
		printf("  read_rx_timestamp=%s read_clock=%s\n",
		       rc_str(rte_eth_timesync_read_rx_timestamp(port, &ts, 0)),
		       rc_str(rte_eth_read_clock(port, &clk)));
	}

	if (ts_port == RTE_MAX_ETHPORTS) {
		printf("no port with RX TIMESTAMP offload\n");
		goto out;
	}

	/* The PMD registered the dynamic field when we enabled the offload.
	 * Calling the register function again returns the same offset/flag. */
	int off;
	uint64_t flag;
	int rc = rte_mbuf_dyn_rx_timestamp_register(&off, &flag);
	printf("\nrx timestamp dynfield: rc=%d offset=%d flag=0x%" PRIx64
	       " (lookup by name: offset %d)\n", rc, off, flag,
	       rte_mbuf_dynfield_lookup(RTE_MBUF_DYNFIELD_TIMESTAMP_NAME, NULL));
	printf("waiting for frames on port %u ...\n", ts_port);

	int got = 0;
	uint64_t end = rte_get_tsc_cycles() + 6 * rte_get_tsc_hz();
	while (got < 3 && rte_get_tsc_cycles() < end) {
		struct rte_mbuf *b[8];
		uint16_t nb = rte_eth_rx_burst(ts_port, 0, b, 8);
		struct timespec now;
		clock_gettime(CLOCK_REALTIME, &now);
		uint64_t now_ns = (uint64_t)now.tv_sec * 1000000000ULL + now.tv_nsec;
		for (uint16_t i = 0; i < nb; i++) {
			struct rte_mbuf *m = b[i];
			uint16_t et = rte_be_to_cpu_16(*rte_pktmbuf_mtod_offset(m,
					uint16_t *, 12));
			if (et == 0x88f7 && (m->ol_flags & flag)) {
				uint64_t t = *RTE_MBUF_DYNFIELD(m, off, rte_mbuf_timestamp_t *);
				printf("  frame %d: len=%u ethertype=0x%04x stamp=%" PRIu64
				       ".%09" PRIu64 " (kernel stamped it %" PRIu64 " us before "
				       "the app saw it)\n", ++got, m->pkt_len, et,
				       t / UINT64_C(1000000000), t % UINT64_C(1000000000),
				       (uint64_t)((now_ns - t) / 1000));
			}
			rte_pktmbuf_free(m);
		}
	}
	if (got == 0)
		printf("  no frames received\n");
out:
	RTE_ETH_FOREACH_DEV(port) {
		rte_eth_dev_stop(port);
		rte_eth_dev_close(port);
	}
	rte_eal_cleanup();
	return 0;
}
