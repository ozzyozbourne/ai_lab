/* SPDX-License-Identifier: BSD-3-Clause
 *
 * desc_status_vhost.c - Chapter 24: descriptor status and queue info on two
 * real virtual PMDs, net_vhost (host side) and virtio_user (guest side).
 *
 * One binary, two roles; the role follows the driver of port 0:
 *
 *   net_vhost       "slow consumer": does not read for 2 s, then drains
 *                   slowly, printing rte_eth_rx_queue_count() every 250 ms
 *                   (how many guest TX descriptors are waiting for us).
 *   net_virtio_user "sender": transmits 8 packets every 50 ms for 3.5 s and
 *                   reports how many the guest TX ring accepted.
 *
 * Both roles first print an "API probe" table: which of the optional
 * descriptor/queue introspection calls the PMD implements.
 *
 * Run (two processes, server first):
 *   ./desc_status_vhost -l 2 --no-huge -m 256 --no-pci --file-prefix=ch24-ds-vh \
 *        --vdev=net_vhost0,iface=$PWD/ds.sock
 *   ./desc_status_vhost -l 1 --no-huge -m 256 --no-pci --file-prefix=ch24-ds-vu \
 *        --vdev=virtio_user0,path=$PWD/ds.sock
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_ether.h>
#include <rte_cycles.h>

#define PORT 0
#define NB_DESC 256
#define TICK_US 250000

static struct rte_mempool *mp;

/* print "value" or "-errno (name)" */
static void
show_ret(const char *what, int ret)
{
	if (ret < 0)
		printf("  %-44s -> %d (%s)\n", what, ret, rte_strerror(-ret));
	else
		printf("  %-44s -> %d\n", what, ret);
}

/* Which optional introspection ops does this PMD implement? */
static void
api_probe(void)
{
	struct rte_eth_rxq_info rxq;
	struct rte_eth_txq_info txq;
	struct rte_eth_burst_mode bm;
	int ret;

	printf("API probe on port %u:\n", PORT);

	memset(&rxq, 0, sizeof(rxq));
	ret = rte_eth_rx_queue_info_get(PORT, 0, &rxq);
	if (ret == 0)
		printf("  %-44s -> 0, nb_desc=%u\n", "rte_eth_rx_queue_info_get(q0)", rxq.nb_desc);
	else
		show_ret("rte_eth_rx_queue_info_get(q0)", ret);

	memset(&txq, 0, sizeof(txq));
	ret = rte_eth_tx_queue_info_get(PORT, 0, &txq);
	if (ret == 0)
		printf("  %-44s -> 0, nb_desc=%u\n", "rte_eth_tx_queue_info_get(q0)", txq.nb_desc);
	else
		show_ret("rte_eth_tx_queue_info_get(q0)", ret);

	ret = rte_eth_rx_burst_mode_get(PORT, 0, &bm);
	if (ret == 0)
		printf("  %-44s -> \"%s\"\n", "rte_eth_rx_burst_mode_get(q0)", bm.info);
	else
		show_ret("rte_eth_rx_burst_mode_get(q0)", ret);

	ret = rte_eth_tx_burst_mode_get(PORT, 0, &bm);
	if (ret == 0)
		printf("  %-44s -> \"%s\"\n", "rte_eth_tx_burst_mode_get(q0)", bm.info);
	else
		show_ret("rte_eth_tx_burst_mode_get(q0)", ret);

	show_ret("rte_eth_rx_queue_count(q0)", rte_eth_rx_queue_count(PORT, 0));
	show_ret("rte_eth_rx_descriptor_status(q0, off 0)",
		 rte_eth_rx_descriptor_status(PORT, 0, 0));
	show_ret("rte_eth_tx_descriptor_status(q0, off 0)",
		 rte_eth_tx_descriptor_status(PORT, 0, 0));
	show_ret("rte_eth_tx_done_cleanup(q0, 0 = all)",
		 rte_eth_tx_done_cleanup(PORT, 0, 0));
}

static int
wait_link_up(unsigned int max_ms)
{
	struct rte_eth_link link;
	for (unsigned int ms = 0; ms < max_ms; ms += 10) {
		if (rte_eth_link_get_nowait(PORT, &link) == 0 && link.link_status)
			return 0;
		rte_delay_ms(10);
	}
	return -1;
}

/* ---- host side: a deliberately slow consumer on net_vhost ---- */
static void
run_vhost(void)
{
	struct rte_mbuf *pkts[96];
	uint64_t got = 0;

	printf("\n[vhost] waiting for the virtio side to connect...\n");
	if (wait_link_up(15000) < 0) {
		printf("[vhost] no peer, giving up\n");
		return;
	}
	printf("[vhost] link up: guest connected\n");
	/* Ask again now: with a guest attached, net_vhost's queue info
	 * returns the ring size the GUEST chose (vring.size), not 0. */
	struct rte_eth_rxq_info rxq;
	struct rte_eth_txq_info txq;
	memset(&rxq, 0, sizeof(rxq));
	memset(&txq, 0, sizeof(txq));
	if (rte_eth_rx_queue_info_get(PORT, 0, &rxq) == 0 &&
	    rte_eth_tx_queue_info_get(PORT, 0, &txq) == 0)
		printf("[vhost] queue info after connect: rx nb_desc=%u, tx nb_desc=%u\n",
		       rxq.nb_desc, txq.nb_desc);
	printf("[vhost] tick  phase      rx_queue_count  received_total\n");
	for (int tick = 1; tick <= 16; tick++) {
		usleep(TICK_US);
		const char *phase = "not-reading";
		if (tick > 8) {          /* phase B: drain up to 96 per tick */
			phase = "drain-96";
			uint16_t n = rte_eth_rx_burst(PORT, 0, pkts, 96);
			got += n;
			rte_pktmbuf_free_bulk(pkts, n);
		}
		printf("[vhost] %4d  %-11s %14d  %14" PRIu64 "\n", tick, phase,
		       rte_eth_rx_queue_count(PORT, 0), got);
		fflush(stdout);
	}
	/* vhost's tx_done_cleanup is a stub: eth_vhost_tx() copies the data
	 * into guest buffers and frees the mbufs at once, so nothing is held */
	show_ret("[vhost] rte_eth_tx_done_cleanup(q0, 0)",
		 rte_eth_tx_done_cleanup(PORT, 0, 0));
}

/* ---- guest side: a steady sender on virtio_user ---- */
static void
run_virtio(void)
{
	struct rte_mbuf *pkts[8];
	uint64_t sent = 0, refused = 0;
	struct rte_ether_addr me;

	rte_eth_macaddr_get(PORT, &me);
	if (wait_link_up(15000) < 0) {
		printf("[virtio] link never came up\n");
		return;
	}
	printf("\n[virtio] link up, sending 8 packets every 50 ms\n");
	printf("[virtio] tick  sent_total  refused_total (guest TX ring full)\n");
	for (int i = 1; i <= 70; i++) {          /* 70 x 50 ms = 3.5 s */
		if (rte_pktmbuf_alloc_bulk(mp, pkts, 8) != 0)
			break;
		for (int k = 0; k < 8; k++) {
			struct rte_ether_hdr *eh = (struct rte_ether_hdr *)
				rte_pktmbuf_append(pkts[k], 64);
			memset(eh, 0, 64);
			memset(&eh->dst_addr, 0xff, RTE_ETHER_ADDR_LEN);
			rte_ether_addr_copy(&me, &eh->src_addr);
			eh->ether_type = rte_cpu_to_be_16(0x88b5); /* local experimental */
		}
		uint16_t n = rte_eth_tx_burst(PORT, 0, pkts, 8);
		sent += n;
		refused += 8 - n;
		if (n < 8)
			rte_pktmbuf_free_bulk(&pkts[n], 8 - n);
		if (i % 5 == 0) {
			printf("[virtio] %4d  %10" PRIu64 "  %13" PRIu64 "\n",
			       i / 5, sent, refused);
			fflush(stdout);
		}
		usleep(50000);
	}
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	if (!rte_eth_dev_is_valid_port(PORT))
		rte_exit(EXIT_FAILURE, "need one --vdev port\n");

	struct rte_eth_dev_info info;
	if (rte_eth_dev_info_get(PORT, &info) != 0)
		rte_exit(EXIT_FAILURE, "dev_info_get failed\n");
	printf("port %u driver=%s\n", PORT, info.driver_name);

	mp = rte_pktmbuf_pool_create("ds_pool", 4095, 128, 0,
				     RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "pool: %s\n", rte_strerror(rte_errno));

	struct rte_eth_conf conf;
	memset(&conf, 0, sizeof(conf));
	if (rte_eth_dev_configure(PORT, 1, 1, &conf) != 0 ||
	    rte_eth_rx_queue_setup(PORT, 0, NB_DESC, rte_socket_id(), NULL, mp) != 0 ||
	    rte_eth_tx_queue_setup(PORT, 0, NB_DESC, rte_socket_id(), NULL) != 0)
		rte_exit(EXIT_FAILURE, "port setup failed\n");
	if (rte_eth_dev_start(PORT) != 0)
		rte_exit(EXIT_FAILURE, "start failed\n");

	int is_vhost = strcmp(info.driver_name, "net_vhost") == 0;
	if (!is_vhost)              /* virtio: wait for the handshake first */
		wait_link_up(15000);
	api_probe();

	if (is_vhost)
		run_vhost();
	else
		run_virtio();

	rte_eth_dev_stop(PORT);
	rte_eth_dev_close(PORT);
	rte_eal_cleanup();
	return 0;
}
