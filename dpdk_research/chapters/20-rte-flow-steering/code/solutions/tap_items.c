/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 20 - solution to exercise 1: which pattern items does net_tap
 * accept, and what is each item's default mask?
 *
 * For each item type we build the shortest sensible stack that ends with
 * it (L3 items after ETH, L4 items after ETH/IPV4, tunnels after
 * ETH/IPV4/UDP), validate "stack -> DROP" on the tap port, and print the
 * default mask from rte_flow_conv(RTE_FLOW_CONV_OP_ITEM_DEFAULT_MASK_PTR).
 * Build: make tap_items
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_flow.h>

#include "flow_common.h"

struct probe {
	enum rte_flow_item_type type;
	int depth;              /* 0: alone, 1: after ETH, 2: ETH/IPV4, 3: ETH/IPV4/UDP */
};

static const struct probe probes[] = {
	{ RTE_FLOW_ITEM_TYPE_ETH, 0 },   { RTE_FLOW_ITEM_TYPE_VLAN, 1 },
	{ RTE_FLOW_ITEM_TYPE_IPV4, 1 },  { RTE_FLOW_ITEM_TYPE_IPV6, 1 },
	{ RTE_FLOW_ITEM_TYPE_ARP_ETH_IPV4, 1 }, { RTE_FLOW_ITEM_TYPE_MPLS, 1 },
	{ RTE_FLOW_ITEM_TYPE_UDP, 2 },   { RTE_FLOW_ITEM_TYPE_TCP, 2 },
	{ RTE_FLOW_ITEM_TYPE_SCTP, 2 },  { RTE_FLOW_ITEM_TYPE_ICMP, 2 },
	{ RTE_FLOW_ITEM_TYPE_GRE, 2 },   { RTE_FLOW_ITEM_TYPE_ESP, 2 },
	{ RTE_FLOW_ITEM_TYPE_VXLAN, 3 }, { RTE_FLOW_ITEM_TYPE_GENEVE, 3 },
	{ RTE_FLOW_ITEM_TYPE_GTPU, 3 },  { RTE_FLOW_ITEM_TYPE_MARK, 0 },
};

int
main(int argc, char **argv)
{
	struct rte_mempool *mp;
	unsigned int i;

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	mp = rte_pktmbuf_pool_create("mp", 1023, 0, 0,
				     RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL || flow_port_init(0, 2, mp, 0) < 0)
		rte_exit(EXIT_FAILURE, "port init failed\n");

	const struct rte_flow_attr attr = { .ingress = 1 };
	const struct rte_flow_action drop[] = {
		{ .type = RTE_FLOW_ACTION_TYPE_DROP },
		{ .type = RTE_FLOW_ACTION_TYPE_END } };
	static const enum rte_flow_item_type prefix[] = {
		RTE_FLOW_ITEM_TYPE_ETH, RTE_FLOW_ITEM_TYPE_IPV4,
		RTE_FLOW_ITEM_TYPE_UDP };

	printf("%-14s %-22s %s\n", "item", "pattern", "tap verdict / default mask");
	for (i = 0; i < RTE_DIM(probes); i++) {
		struct rte_flow_item pat[5];
		struct rte_flow_error err;
		const char *name = "?";
		const uint8_t *mask = NULL;
		size_t size = 0;
		char stack[64] = "";
		int d, ret;

		memset(pat, 0, sizeof(pat));
		for (d = 0; d < probes[i].depth; d++)
			pat[d].type = prefix[d];
		pat[d].type = probes[i].type;
		pat[d + 1].type = RTE_FLOW_ITEM_TYPE_END;
		for (int k = 0; k <= d; k++) {
			const char *n;
			rte_flow_conv(RTE_FLOW_CONV_OP_ITEM_NAME_PTR, &n,
				      sizeof(n), (void *)(uintptr_t)pat[k].type,
				      NULL);
			strncat(stack, n, sizeof(stack) - strlen(stack) - 2);
			if (k < d)
				strcat(stack, "/");
			if (k == d)
				name = n;
		}
		rte_flow_conv(RTE_FLOW_CONV_OP_ITEM_SIZE, &size, sizeof(size),
			      (void *)(uintptr_t)probes[i].type, NULL);
		rte_flow_conv(RTE_FLOW_CONV_OP_ITEM_DEFAULT_MASK_PTR, &mask,
			      sizeof(mask), (void *)(uintptr_t)probes[i].type,
			      NULL);
		ret = rte_flow_validate(0, &attr, pat, drop, &err);
		printf("%-14s %-22s %-9s ", name, stack,
		       ret == 0 ? "ACCEPTED" : "rejected");
		for (size_t b = 0; mask && b < size && b < 24; b++)
			printf(mask[b] ? "%02x" : "..", mask[b]);
		printf("%s\n", mask ? (size > 24 ? "..." : "") : "(no mask)");
	}
	rte_eth_dev_close(0);
	rte_eal_cleanup();
	return 0;
}
