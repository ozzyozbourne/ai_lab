/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 20 - solution sketch for exercise 4 (stretch):
 * "Insert 1M rules on a real NIC with the template/async API."
 *
 * The synchronous rte_flow_create() parses and validates the whole rule
 * every time and blocks until the hardware has it. The template API moves
 * the expensive part to setup time:
 *
 *   setup (once, port configured but NOT started)
 *     rte_flow_info_get()            how many flow queues/counters exist
 *     rte_flow_configure()           reserve flow queues + counters
 *     rte_flow_pattern_template_create()   WHICH fields are matched (masks)
 *     rte_flow_actions_template_create()   WHICH actions, which conf varies
 *     rte_flow_template_table_create()     a table of nb_flows rules
 *   data path (any lcore, one flow queue per lcore, no locks)
 *     rte_flow_async_create() x N    enqueue, only the VALUES differ
 *     rte_flow_push()                ring the doorbell once per batch
 *     rte_flow_pull()                collect results (user_data tells which)
 *
 * On this VM no PMD implements the template API, so the program stops at
 * the first call and says so; on mlx5 or another template-capable PMD the
 * same code inserts NB_RULES rules. Build: make template_sketch
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_flow.h>
#include <rte_ip.h>

#include "flow_common.h"

#define NB_RULES   (1u << 20)   /* 1M rules */
#define FLOW_QUEUE 0            /* this lcore's flow queue */
#define BURST      64           /* push every 64 enqueues */
#define MAX_RETRY  1000         /* give up on one rule after this many
				 * "queue full" retries */

static int
step(const char *what, int ret, const struct rte_flow_error *err)
{
	printf("  %-40s %s", what, ret == 0 ? "OK\n" : "");
	if (ret != 0)
		printf("%d %s \"%s\"\n      -> stopping here; on a "
		       "template-capable NIC the code continues.\n", ret,
		       rte_strerror(-ret), err->message ? err->message : "");
	return ret;
}

int
main(int argc, char **argv)
{
	struct rte_flow_error err;
	struct rte_mempool *mp;
	uint16_t port = 0;
	int started = 0;
	uint32_t done = 0;
	struct rte_flow_pattern_template *ptmpl = NULL;
	struct rte_flow_actions_template *atmpl = NULL;
	struct rte_flow_template_table *tbl = NULL;
	struct rte_flow *jump = NULL;

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	mp = rte_pktmbuf_pool_create("mp", 1023, 0, 0,
				     RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL || flow_port_init(port, 1, mp, 0) < 0)  /* not started */
		rte_exit(EXIT_FAILURE, "port init failed\n");
	printf("template API on port %u, goal: %u rules\n", port, NB_RULES);

	/* 1. Resources. */
	struct rte_flow_port_info pinfo;
	struct rte_flow_queue_info qinfo;
	memset(&err, 0, sizeof(err));
	if (step("rte_flow_info_get", rte_flow_info_get(port, &pinfo, &qinfo,
						     &err), &err))
		goto out;
	const struct rte_flow_port_attr pattr = { .nb_counters = 0 };
	const struct rte_flow_queue_attr qattr = { .size = 1024 };
	const struct rte_flow_queue_attr *qattrs[] = { &qattr };
	if (step("rte_flow_configure", rte_flow_configure(port, &pattr, 1,
						      qattrs, &err), &err))
		goto out;

	/* 2. Pattern template: match IPv4 dst + UDP dst. Only MASKS here. */
	const struct rte_flow_pattern_template_attr ptattr = {
		.relaxed_matching = 0, .ingress = 1 };
	const struct rte_flow_item_ipv4 ip_m = { .hdr.dst_addr = RTE_BE32(0xffffffff) };
	const struct rte_flow_item_udp udp_m = { .hdr.dst_port = RTE_BE16(0xffff) };
	const struct rte_flow_item pt[] = {
		{ .type = RTE_FLOW_ITEM_TYPE_ETH },
		{ .type = RTE_FLOW_ITEM_TYPE_IPV4, .mask = &ip_m },
		{ .type = RTE_FLOW_ITEM_TYPE_UDP, .mask = &udp_m },
		{ .type = RTE_FLOW_ITEM_TYPE_END },
	};
	ptmpl = rte_flow_pattern_template_create(port, &ptattr, pt, &err);
	if (step("rte_flow_pattern_template_create", ptmpl ? 0 : -rte_errno, &err))
		goto out;

	/* 3. Actions template: QUEUE whose index varies per rule
	 *    (mask conf NULL = "value comes with each rule"). */
	const struct rte_flow_actions_template_attr atattr = { .ingress = 1 };
	const struct rte_flow_action at[] = {
		{ .type = RTE_FLOW_ACTION_TYPE_QUEUE },
		{ .type = RTE_FLOW_ACTION_TYPE_END },
	};
	const struct rte_flow_action am[] = {
		{ .type = RTE_FLOW_ACTION_TYPE_QUEUE, .conf = NULL },
		{ .type = RTE_FLOW_ACTION_TYPE_END },
	};
	atmpl = rte_flow_actions_template_create(port, &atattr, at, am, &err);
	if (step("rte_flow_actions_template_create", atmpl ? 0 : -rte_errno, &err))
		goto out;

	/* 4. A table sized for all rules, in group 1. Group 1 is only reached
	 *    through a JUMP, so step 4b installs "eth -> jump group 1" in
	 *    group 0 once the port is started. (Alternatively put the table
	 *    in group 0 and skip the jump.) */
	const struct rte_flow_template_table_attr tattr = {
		.flow_attr = { .group = 1, .ingress = 1 },
		.nb_flows = NB_RULES,
	};
	tbl = rte_flow_template_table_create(
		port, &tattr, &ptmpl, 1, &atmpl, 1, &err);
	if (step("rte_flow_template_table_create", tbl ? 0 : -rte_errno, &err))
		goto out;

	if (rte_eth_dev_start(port) < 0)
		goto out;
	started = 1;

	/* 4b. Without this rule group 1 is never consulted and none of the
	 *     1M rules would ever be hit. A synchronous rule is fine here;
	 *     the PMD may also require it to be a template rule in group 0. */
	const struct rte_flow_attr jattr = { .group = 0, .ingress = 1 };
	const struct rte_flow_item jp[] = {
		{ .type = RTE_FLOW_ITEM_TYPE_ETH },
		{ .type = RTE_FLOW_ITEM_TYPE_END },
	};
	const struct rte_flow_action_jump jconf = { .group = 1 };
	const struct rte_flow_action ja[] = {
		{ .type = RTE_FLOW_ACTION_TYPE_JUMP, .conf = &jconf },
		{ .type = RTE_FLOW_ACTION_TYPE_END },
	};
	jump = rte_flow_create(port, &jattr, jp, ja, &err);
	if (step("group 0: eth -> jump group 1", jump ? 0 : -rte_errno, &err))
		goto out;

	/* 5. Data path: enqueue rules, push in batches, pull completions. */
	const struct rte_flow_op_attr op = { .postpone = 1 };
	struct rte_flow_op_result res[BURST];
	uint32_t i, failed = 0, enqueued = 0;
	unsigned int retry = 0;
	for (i = 0; i < NB_RULES; i++) {
		struct rte_flow_item_ipv4 ip = {
			.hdr.dst_addr = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 0) + i) };
		struct rte_flow_item_udp udp = { .hdr.dst_port = RTE_BE16(4789) };
		struct rte_flow_action_queue q = { .index = 0 };
		const struct rte_flow_item p[] = {
			{ .type = RTE_FLOW_ITEM_TYPE_ETH },
			{ .type = RTE_FLOW_ITEM_TYPE_IPV4, .spec = &ip },
			{ .type = RTE_FLOW_ITEM_TYPE_UDP, .spec = &udp },
			{ .type = RTE_FLOW_ITEM_TYPE_END },
		};
		const struct rte_flow_action a[] = {
			{ .type = RTE_FLOW_ACTION_TYPE_QUEUE, .conf = &q },
			{ .type = RTE_FLOW_ACTION_TYPE_END },
		};
		/* user_data comes back in rte_flow_op_result: use it to find
		 * which rule an error belongs to. The returned handle is valid
		 * only once the op completed successfully. */
		if (rte_flow_async_create(port, FLOW_QUEUE, &op, tbl, p, 0, a, 0,
					  (void *)(uintptr_t)i, &err) == NULL) {
			int e = rte_errno;
			/* Only a full flow queue is worth retrying. The API
			 * does not fix the errno for that case; PMDs use
			 * EAGAIN, ENOMEM or EBUSY. Anything else (EINVAL,
			 * ENOTSUP, table full ...) is permanent: stop. */
			if ((e != EAGAIN && e != ENOMEM && e != EBUSY) ||
			    ++retry > MAX_RETRY) {
				printf("rule %u: async_create failed: %s \"%s\"\n",
				       i, rte_strerror(e),
				       err.message ? err.message : "");
				break;
			}
			/* queue full: drain completions, then retry rule i */
			rte_flow_push(port, FLOW_QUEUE, &err);
			int n = rte_flow_pull(port, FLOW_QUEUE, res, BURST, &err);
			for (int k = 0; k < n; k++)
				res[k].status == RTE_FLOW_OP_SUCCESS ? done++ : failed++;
			i--;
			continue;
		}
		retry = 0;
		enqueued++;
		if ((i % BURST) == BURST - 1)
			rte_flow_push(port, FLOW_QUEUE, &err);
	}
	rte_flow_push(port, FLOW_QUEUE, &err);
	while (done + failed < enqueued) {
		int n = rte_flow_pull(port, FLOW_QUEUE, res, BURST, &err);
		if (n < 0)
			break;
		for (int k = 0; k < n; k++)
			res[k].status == RTE_FLOW_OP_SUCCESS ? done++ : failed++;
	}
	printf("inserted %u rules, %u failed\n", done, failed);
out:
	/* Teardown in reverse order. A table may be destroyed only when no
	 * rule references it: flush removes every rule of the port (or keep
	 * the handles and call rte_flow_async_destroy() on each). */
	if (jump != NULL || done > 0)
		rte_flow_flush(port, &err);
	if (tbl != NULL)
		rte_flow_template_table_destroy(port, tbl, &err);
	if (atmpl != NULL)
		rte_flow_actions_template_destroy(port, atmpl, &err);
	if (ptmpl != NULL)
		rte_flow_pattern_template_destroy(port, ptmpl, &err);
	/* 26.11: rte_eth_dev_close() refuses a started port (-EINVAL). */
	if (started)
		rte_eth_dev_stop(port);
	rte_eth_dev_close(port);
	rte_eal_cleanup();
	return 0;
}
