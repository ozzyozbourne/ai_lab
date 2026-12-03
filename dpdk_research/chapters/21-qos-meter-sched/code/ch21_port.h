/* SPDX-License-Identifier: BSD-3-Clause
 *
 * ch21_port.h - the one-queue port bring-up used by the chapter 21 programs
 * (the same steps as ch8: configure, queue setup, start).
 */
#ifndef CH21_PORT_H
#define CH21_PORT_H

#include <rte_ethdev.h>
#include <rte_mbuf.h>

/* Bring up port with 1 Rx and 1 Tx queue. rx_offloads is requested only if
 * the port reports it; the return value says which offloads we got. */
static inline uint64_t
ch21_port_init(uint16_t port, struct rte_mempool *mp, uint64_t rx_offloads)
{
	struct rte_eth_conf conf = {0};
	struct rte_eth_dev_info info;
	int ret;

	ret = rte_eth_dev_info_get(port, &info);
	if (ret != 0)
		rte_exit(EXIT_FAILURE, "port %u: dev_info_get: %s\n", port, rte_strerror(-ret));
	conf.rxmode.offloads = rx_offloads & info.rx_offload_capa;
	ret = rte_eth_dev_configure(port, 1, 1, &conf);
	if (ret != 0)
		rte_exit(EXIT_FAILURE, "port %u: configure: %s\n", port, rte_strerror(-ret));
	ret = rte_eth_rx_queue_setup(port, 0, 512, rte_eth_dev_socket_id(port), NULL, mp);
	if (ret != 0)
		rte_exit(EXIT_FAILURE, "port %u: rxq: %s\n", port, rte_strerror(-ret));
	ret = rte_eth_tx_queue_setup(port, 0, 512, rte_eth_dev_socket_id(port), NULL);
	if (ret != 0)
		rte_exit(EXIT_FAILURE, "port %u: txq: %s\n", port, rte_strerror(-ret));
	ret = rte_eth_dev_start(port);
	if (ret != 0)
		rte_exit(EXIT_FAILURE, "port %u: start: %s\n", port, rte_strerror(-ret));
	return conf.rxmode.offloads;
}

#endif
