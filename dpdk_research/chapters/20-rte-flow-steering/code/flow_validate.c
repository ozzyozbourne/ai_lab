/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 20 - flow_validate.c
 *
 * Part A: ask rte_flow_conv() (26.11 ops) for the name, spec size and
 *         DEFAULT MASK of common pattern items. The default mask is what a
 *         PMD uses when you give an item a spec but no mask.
 * Part B: build good and bad rules in C and run rte_flow_validate() on
 *         net_tap. For each failure print error.type, the message and the
 *         index of the offending item/action computed from error.cause.
 *
 * Run (see run.sh):
 *   ./flow_validate -l 0 --no-pci --no-huge -m 128 --file-prefix=ch20-val \
 *        --vdev=net_tap0,iface=ch20tap1
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_flow.h>
#include <rte_ip.h>
#include <rte_udp.h>
#include <rte_byteorder.h>

#include "flow_common.h"

#define NB_Q 2

/* ------------------------------------------------------------------ */
/* Part A: item names, sizes and default masks from rte_flow_conv()   */
/* ------------------------------------------------------------------ */
static void
dump_item_info(enum rte_flow_item_type type)
{
	struct rte_flow_error err;
	const char *name = NULL;
	const void *mask = NULL;
	size_t size = 0;
	int ret;

	/* src is the item TYPE cast to a pointer, not an item structure. */
	rte_flow_conv(RTE_FLOW_CONV_OP_ITEM_NAME_PTR, &name, sizeof(name),
		      (const void *)(uintptr_t)type, &err);
	ret = rte_flow_conv(RTE_FLOW_CONV_OP_ITEM_SIZE, &size, sizeof(size),
			    (const void *)(uintptr_t)type, &err);
	if (ret < 0) {
		printf("  type %-4d  ITEM_SIZE failed: %s\n", type, err.message);
		return;
	}
	rte_flow_conv(RTE_FLOW_CONV_OP_ITEM_DEFAULT_MASK_PTR, &mask,
		      sizeof(mask), (const void *)(uintptr_t)type, &err);

	printf("  %-10s size %3zu  default mask: ", name ? name : "?", size);
	if (mask == NULL) {
		printf("(none)\n");
		return;
	}
	/* Print the mask bytes; '..' = 00 so the matched fields stand out. */
	for (size_t i = 0; i < size && i < 40; i++)
		printf(((const uint8_t *)mask)[i] ? "%02x" : "..",
		       ((const uint8_t *)mask)[i]);
	printf("%s\n", size > 40 ? "..." : "");
}

/* ------------------------------------------------------------------ */
/* Part B: rules to validate                                           */
/* ------------------------------------------------------------------ */
struct test_rule {
	const char *what;
	struct rte_flow_attr attr;
	struct rte_flow_item pattern[6];
	struct rte_flow_action actions[4];
};

/* Item specs and masks used by the rules (network byte order!). */
static const struct rte_flow_item_udp udp_5001 = {
	.hdr.dst_port = RTE_BE16(5001) };
/* Without this mask the DEFAULT udp mask (src AND dst port) would apply
 * and the rule would only match packets whose source port is 0. */
static const struct rte_flow_item_udp udp_dst_mask = {
	.hdr.dst_port = RTE_BE16(0xffff) };
static const struct rte_flow_item_udp udp_6000 = {
	.hdr.dst_port = RTE_BE16(6000) };
static const struct rte_flow_item_udp udp_6009 = {
	.hdr.dst_port = RTE_BE16(6009) };
static const struct rte_flow_item_ipv4 ip_ttl = { .hdr.time_to_live = 64 };
static const struct rte_flow_item_ipv4 ip_ttl_mask = {
	.hdr.time_to_live = 0xff };
static const struct rte_flow_item_ipv4 ip_dst_mask = {
	.hdr.dst_addr = RTE_BE32(0xffffff00) };

static const struct rte_flow_action_queue q0 = { .index = 0 };
static const struct rte_flow_action_queue q7 = { .index = 7 };
static const struct rte_flow_action_mark mark5 = { .id = 5 };
static const struct rte_flow_action_jump jump2 = { .group = 2 };
static const uint16_t rss_queues[] = { 0, 1 };
static const struct rte_flow_action_rss rss_inner = {
	.func = RTE_ETH_HASH_FUNCTION_DEFAULT,
	.level = 2,                      /* inner headers of a tunnel */
	.types = RTE_ETH_RSS_NONFRAG_IPV4_UDP,
	.key_len = 0, .key = NULL,       /* NULL = use the port's key */
	.queue_num = 2, .queue = rss_queues,
};

#define I(t)        { .type = RTE_FLOW_ITEM_TYPE_##t }
#define IS(t, s)    { .type = RTE_FLOW_ITEM_TYPE_##t, .spec = (s) }
#define ISM(t, s, m) { .type = RTE_FLOW_ITEM_TYPE_##t, .spec = (s), .mask = (m) }
#define END_I       { .type = RTE_FLOW_ITEM_TYPE_END }
#define A(t, c)     { .type = RTE_FLOW_ACTION_TYPE_##t, .conf = (c) }
#define END_A       { .type = RTE_FLOW_ACTION_TYPE_END }

static struct test_rule rules[] = {
	{ "1 eth/ipv4/udp dst 5001 -> queue 0 (the rule we want)",
	  .attr = { .ingress = 1 },
	  .pattern = { I(ETH), I(IPV4), ISM(UDP, &udp_5001, &udp_dst_mask), END_I },
	  .actions = { A(QUEUE, &q0), END_A } },
	{ "2 eth/ipv4/udp/vxlan -> queue 0 (item tap cannot parse)",
	  .attr = { .ingress = 1 },
	  .pattern = { I(ETH), I(IPV4), I(UDP), I(VXLAN), END_I },
	  .actions = { A(QUEUE, &q0), END_A } },
	{ "3 ... -> queue 7 (only 2 Rx queues exist)",
	  .attr = { .ingress = 1 },
	  .pattern = { I(ETH), I(IPV4), ISM(UDP, &udp_5001, &udp_dst_mask), END_I },
	  .actions = { A(QUEUE, &q7), END_A } },
	{ "4 ... -> mark 5 + queue 0 (MARK unsupported by tap)",
	  .attr = { .ingress = 1 },
	  .pattern = { I(ETH), I(IPV4), ISM(UDP, &udp_5001, &udp_dst_mask), END_I },
	  .actions = { A(MARK, &mark5), A(QUEUE, &q0), END_A } },
	{ "5 eth/ipv4/udp -> rss level 2 over queues 0,1",
	  .attr = { .ingress = 1 },
	  .pattern = { I(ETH), I(IPV4), I(UDP), END_I },
	  .actions = { A(RSS, &rss_inner), END_A } },
	{ "6 udp dst 6000..6009 using spec+last (a range)",
	  .attr = { .ingress = 1 },
	  .pattern = { I(ETH), I(IPV4),
		       { .type = RTE_FLOW_ITEM_TYPE_UDP, .spec = &udp_6000,
			 .last = &udp_6009 }, END_I },
	  .actions = { A(QUEUE, &q0), END_A } },
	{ "7 ipv4 mask without a spec",
	  .attr = { .ingress = 1 },
	  .pattern = { I(ETH), { .type = RTE_FLOW_ITEM_TYPE_IPV4,
				 .mask = &ip_dst_mask }, END_I },
	  .actions = { A(QUEUE, &q0), END_A } },
	{ "8 ipv4 ttl == 64 (a field tap's mask cannot cover)",
	  .attr = { .ingress = 1 },
	  .pattern = { I(ETH), { .type = RTE_FLOW_ITEM_TYPE_IPV4,
				 .spec = &ip_ttl, .mask = &ip_ttl_mask },
		       END_I },
	  .actions = { A(QUEUE, &q0), END_A } },
	{ "9 pattern that starts at IPV4 (no ETH)",
	  .attr = { .ingress = 1 },
	  .pattern = { I(IPV4), I(UDP), END_I },
	  .actions = { A(QUEUE, &q0), END_A } },
	{ "10 group 1: eth -> jump group 2",
	  .attr = { .ingress = 1, .group = 1 },
	  .pattern = { I(ETH), END_I },
	  .actions = { A(JUMP, &jump2), END_A } },
	{ "11 group 16 (tap allows 0..15)",
	  .attr = { .ingress = 1, .group = 16 },
	  .pattern = { I(ETH), END_I },
	  .actions = { A(DROP, NULL), END_A } },
	{ "12 transfer=1 (e-switch rule)",
	  .attr = { .transfer = 1 },
	  .pattern = { I(ETH), END_I },
	  .actions = { A(DROP, NULL), END_A } },
	{ "13 transfer=1 + ingress=1 (rejected by ethdev itself)",
	  .attr = { .transfer = 1, .ingress = 1 },
	  .pattern = { I(ETH), END_I },
	  .actions = { A(DROP, NULL), END_A } },
	{ "14 egress eth -> drop",
	  .attr = { .egress = 1 },
	  .pattern = { I(ETH), END_I },
	  .actions = { A(DROP, NULL), END_A } },
};

static int
count_items(const struct rte_flow_item *p)
{
	int n = 0;
	while (p[n].type != RTE_FLOW_ITEM_TYPE_END)
		n++;
	return n + 1;
}

static int
count_actions(const struct rte_flow_action *a)
{
	int n = 0;
	while (a[n].type != RTE_FLOW_ACTION_TYPE_END)
		n++;
	return n + 1;
}

int
main(int argc, char **argv)
{
	struct rte_mempool *mp;
	uint16_t port = 0;
	unsigned int i, ok = 0;

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	printf("== Part A: rte_flow_conv(ITEM_NAME_PTR / ITEM_SIZE / "
	       "ITEM_DEFAULT_MASK_PTR) ==\n");
	static const enum rte_flow_item_type types[] = {
		RTE_FLOW_ITEM_TYPE_ETH, RTE_FLOW_ITEM_TYPE_VLAN,
		RTE_FLOW_ITEM_TYPE_IPV4, RTE_FLOW_ITEM_TYPE_IPV6,
		RTE_FLOW_ITEM_TYPE_UDP, RTE_FLOW_ITEM_TYPE_TCP,
		RTE_FLOW_ITEM_TYPE_VXLAN, RTE_FLOW_ITEM_TYPE_MARK,
		RTE_FLOW_ITEM_TYPE_REPRESENTED_PORT, RTE_FLOW_ITEM_TYPE_VOID,
		(enum rte_flow_item_type)9999,
	};
	for (i = 0; i < RTE_DIM(types); i++)
		dump_item_info(types[i]);

	if (rte_eth_dev_count_avail() < 1)
		rte_exit(EXIT_FAILURE, "need --vdev=net_tap0\n");
	mp = rte_pktmbuf_pool_create("mp", 1024, 0, 0,
				     RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "mempool: %s\n", rte_strerror(rte_errno));
	/* Validation checks queue indexes, so the port must be configured.
	 * It does not need to be started. */
	if (flow_port_init(port, NB_Q, mp, 0) < 0)
		rte_exit(EXIT_FAILURE, "port init failed\n");

	struct rte_eth_dev_info di;
	if (rte_eth_dev_info_get(port, &di) != 0)
		rte_exit(EXIT_FAILURE, "dev_info\n");
	printf("\n== Part B: rte_flow_validate() on port %u (%s), %u Rx queues ==\n",
	       port, di.driver_name, NB_Q);

	for (i = 0; i < RTE_DIM(rules); i++) {
		struct test_rule *r = &rules[i];
		struct rte_flow_error err;
		int ret;

		/* Poison the error so we can see what the PMD filled in. */
		memset(&err, 0x22, sizeof(err));
		ret = rte_flow_validate(port, &r->attr, r->pattern,
					r->actions, &err);
		printf("rule %-56s ", r->what);
		if (ret == 0) {
			printf("OK\n");
			ok++;
		} else {
			flow_print_error(ret, &err, r->pattern,
					 count_items(r->pattern), r->actions,
					 count_actions(r->actions));
		}
	}
	printf("\n%u of %zu rules validated on %s\n", ok, RTE_DIM(rules),
	       di.driver_name);

	rte_eth_dev_close(port);
	rte_eal_cleanup();
	return 0;
}
