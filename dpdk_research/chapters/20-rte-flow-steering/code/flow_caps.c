/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 20 - flow_caps.c: probe the "advanced" rte_flow features and the
 * legacy multi-queue modes, in the order a real application must call them.
 *
 *   BEFORE rte_eth_dev_configure():
 *     1. rte_eth_rx_metadata_negotiate()   may MARK/FLAG reach my mbufs?
 *   rte_eth_dev_configure() attempts:
 *     2. DCB  (RTE_ETH_MQ_RX_DCB)          26.11: rejected without get_dcb_info
 *     3. VMDq (RTE_ETH_MQ_RX_VMDQ_ONLY)    26.11: rejected with 0 VMDq pools
 *     4. port RSS with 2 queues            26.11: rejected if no RSS types
 *     5. plain 2 queues                    accepted
 *   AFTER configure, BEFORE start:
 *     6. rte_flow_info_get() / rte_flow_configure()   template API resources
 *   AFTER start:
 *     7. rte_flow_action_handle_create(COUNT)         indirect (shared) action
 *     8. rte_flow_get_aged_flows()                    AGE action results
 *     9. rte_flow_dev_dump()                          PMD's view of the rules
 *    10. rte_flow_flush()                             remove all rules
 *
 * Run (see run.sh):
 *   ./flow_caps -l 0 --no-pci --no-huge -m 128 --file-prefix=ch20-caps \
 *       --vdev=net_tap0,iface=ch20tap5 --vdev=net_null0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_flow.h>

#include "flow_common.h"

static void
say(const char *what, int ret, const struct rte_flow_error *err)
{
	printf("  %-44s ", what);
	if (ret >= 0) {
		printf("OK (%d)\n", ret);
		return;
	}
	printf("%d %s", ret, rte_strerror(-ret));
	if (err != NULL && err->message != NULL)
		printf(" | type=%s \"%s\"", flow_error_type_str(err->type),
		       err->message);
	printf("\n");
}

static int
try_configure(uint16_t port, const char *what, uint32_t rx_mq,
	      uint32_t tx_mq, uint64_t rss_hf)
{
	struct rte_eth_conf conf;
	int ret;

	memset(&conf, 0, sizeof(conf));
	conf.rxmode.mq_mode = rx_mq;
	conf.txmode.mq_mode = tx_mq;
	conf.rx_adv_conf.rss_conf.rss_hf = rss_hf;
	if (rx_mq & RTE_ETH_MQ_RX_DCB_FLAG) {   /* 4 TCs, prio i -> TC i%4 */
		conf.rx_adv_conf.dcb_rx_conf.nb_tcs = RTE_ETH_4_TCS;
		for (int i = 0; i < RTE_ETH_DCB_NUM_USER_PRIORITIES; i++)
			conf.rx_adv_conf.dcb_rx_conf.dcb_tc[i] = i % 4;
	}
	if (rx_mq & RTE_ETH_MQ_RX_VMDQ_FLAG) {  /* 8 pools, VLAN i -> pool i */
		struct rte_eth_vmdq_rx_conf *v = &conf.rx_adv_conf.vmdq_rx_conf;
		v->nb_queue_pools = RTE_ETH_8_POOLS;
		v->nb_pool_maps = 8;
		for (int i = 0; i < 8; i++) {
			v->pool_map[i].vlan_id = 100 + i;
			v->pool_map[i].pools = 1ULL << i;
		}
	}
	ret = rte_eth_dev_configure(port, 2, 2, &conf);
	say(what, ret, NULL);
	return ret;
}

static void
probe(uint16_t port, struct rte_mempool *mp)
{
	struct rte_eth_dev_info di;
	struct rte_flow_error err;
	struct rte_eth_dcb_info dcb;
	uint64_t features;
	int ret;

	if (rte_eth_dev_info_get(port, &di) != 0)
		return;
	printf("\n-- port %u (%s): max_vmdq_pools=%u flow_type_rss_offloads=0x%"
	       PRIx64 " reta_size=%u --\n", port, di.driver_name,
	       di.max_vmdq_pools, di.flow_type_rss_offloads, di.reta_size);

	/* 1. Rx metadata: ask for everything, see what the PMD grants. */
	features = RTE_ETH_RX_METADATA_USER_FLAG | RTE_ETH_RX_METADATA_USER_MARK |
		   RTE_ETH_RX_METADATA_TUNNEL_ID;
	ret = rte_eth_rx_metadata_negotiate(port, &features);
	say("1 rx_metadata_negotiate(FLAG|MARK|TUNNEL_ID)", ret, NULL);
	if (ret == 0)
		printf("    granted: FLAG=%d MARK=%d TUNNEL_ID=%d\n",
		       !!(features & RTE_ETH_RX_METADATA_USER_FLAG),
		       !!(features & RTE_ETH_RX_METADATA_USER_MARK),
		       !!(features & RTE_ETH_RX_METADATA_TUNNEL_ID));

	/* 2-5. Legacy multi-queue modes and the 26.11 validation rules. */
	try_configure(port, "2 configure mq_mode=DCB (4 TCs)",
		      RTE_ETH_MQ_RX_DCB, RTE_ETH_MQ_TX_DCB, 0);
	try_configure(port, "3 configure mq_mode=VMDQ_ONLY (8 pools)",
		      RTE_ETH_MQ_RX_VMDQ_ONLY, RTE_ETH_MQ_TX_VMDQ_ONLY, 0);
	try_configure(port, "4 configure mq_mode=RSS, 2 queues",
		      RTE_ETH_MQ_RX_RSS, RTE_ETH_MQ_TX_NONE,
		      RTE_ETH_RSS_IP & di.flow_type_rss_offloads);
	if (try_configure(port, "5 configure mq_mode=NONE, 2 queues",
			  RTE_ETH_MQ_RX_NONE, RTE_ETH_MQ_TX_NONE, 0) < 0)
		return;
	ret = rte_eth_dev_get_dcb_info(port, &dcb);
	say("  rte_eth_dev_get_dcb_info", ret, NULL);

	/* 6. Template API resources: info_get, then configure BEFORE start. */
	struct rte_flow_port_info pinfo;
	struct rte_flow_queue_info qinfo;
	memset(&err, 0, sizeof(err));
	ret = rte_flow_info_get(port, &pinfo, &qinfo, &err);
	say("6 rte_flow_info_get", ret, &err);
	if (ret == 0)
		printf("    max_nb_queues=%u max_nb_counters=%u max_nb_aging=%u\n",
		       pinfo.max_nb_queues, pinfo.max_nb_counters,
		       pinfo.max_nb_aging_objects);
	const struct rte_flow_port_attr pattr = { .nb_counters = 1024 };
	const struct rte_flow_queue_attr qattr = { .size = 64 };
	const struct rte_flow_queue_attr *qattrs[] = { &qattr };
	memset(&err, 0, sizeof(err));
	ret = rte_flow_configure(port, &pattr, 1, qattrs, &err);
	say("  rte_flow_configure(1 flow queue x 64)", ret, &err);

	for (uint16_t q = 0; q < 2; q++) {
		if (rte_eth_rx_queue_setup(port, q, 256, rte_socket_id(),
					   NULL, mp) < 0 ||
		    rte_eth_tx_queue_setup(port, q, 256, rte_socket_id(),
					   NULL) < 0)
			return;
	}
	if (rte_eth_dev_start(port) < 0)
		return;

	/* 7. An indirect COUNT action: one counter that many rules share. */
	const struct rte_flow_indir_action_conf iconf = { .ingress = 1 };
	const struct rte_flow_action count = {
		.type = RTE_FLOW_ACTION_TYPE_COUNT };
	struct rte_flow_action_handle *h;
	memset(&err, 0, sizeof(err));
	h = rte_flow_action_handle_create(port, &iconf, &count, &err);
	say("7 rte_flow_action_handle_create(COUNT)", h ? 0 : -rte_errno, &err);
	if (h != NULL) {
		struct rte_flow_query_count qc = { .reset = 0 };
		ret = rte_flow_action_handle_query(port, h, &qc, &err);
		say("  rte_flow_action_handle_query", ret, &err);
		rte_flow_action_handle_destroy(port, h, &err);
	}

	/* 8. Aged flows: with contexts=NULL it returns how many there are. */
	memset(&err, 0, sizeof(err));
	ret = rte_flow_get_aged_flows(port, NULL, 0, &err);
	say("8 rte_flow_get_aged_flows", ret, &err);

	/* 9. Dump the PMD's internal view of all rules (flow = NULL). */
	memset(&err, 0, sizeof(err));
	ret = rte_flow_dev_dump(port, NULL, stdout, &err);
	say("9 rte_flow_dev_dump(all)", ret, &err);

	/* 10. Flush: safe to call even with no rules. */
	memset(&err, 0, sizeof(err));
	ret = rte_flow_flush(port, &err);
	say("10 rte_flow_flush", ret, &err);

	rte_eth_dev_stop(port);
}

int
main(int argc, char **argv)
{
	struct rte_mempool *mp;
	uint16_t port;

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	mp = rte_pktmbuf_pool_create("mp", 2047, 64, 0,
				     RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "mempool: %s\n", rte_strerror(rte_errno));

	RTE_ETH_FOREACH_DEV(port)
		probe(port, mp);

	RTE_ETH_FOREACH_DEV(port)
		rte_eth_dev_close(port);
	rte_eal_cleanup();
	return 0;
}
