/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 20 - switch_probe.c: an e-switch capability probe.
 *
 * Portable code that wants to use "transfer" rules (rules that live in the
 * NIC's embedded switch and move traffic between the wire, PFs, VFs and SFs)
 * must first find out whether the port is part of a switch domain at all.
 * For every port this program prints:
 *
 *   - dev_info.switch_info (name, domain_id, switch port id) and whether the
 *     port is itself a representor (RTE_ETH_DEV_REPRESENTOR in dev_flags)
 *   - rte_eth_representor_info_get(): how many representor ranges it has
 *   - rte_flow_pick_transfer_proxy(): which port must own transfer rules
 *   - rte_flow_validate() of two transfer rules:
 *        REPRESENTED_PORT(other) -> REPRESENTED_PORT(this)   (VF-to-wire style)
 *        REPRESENTED_PORT(other) -> PORT_REPRESENTOR(this)   (to the app)
 * and finally tries to hot-plug a vdev with a 'representor=' devarg.
 *
 * No virtual PMD built here implements an e-switch, so the interesting
 * output is the set of real error codes a portable program must handle.
 *
 * Run (see run.sh):
 *   ./switch_probe -l 0 --no-pci --no-huge -m 128 --file-prefix=ch20-sw \
 *       --vdev=net_null0 --vdev=net_tap0,iface=ch20tap3
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rte_eal.h>
#include <rte_dev.h>
#include <rte_ethdev.h>
#include <rte_flow.h>

#include "flow_common.h"

static void
probe_port(uint16_t port, uint16_t other)
{
	struct rte_eth_dev_info di;
	struct rte_flow_error err;
	uint16_t proxy = UINT16_MAX;
	int ret;

	if (rte_eth_dev_info_get(port, &di) != 0)
		return;
	printf("\n-- port %u (%s) --\n", port, di.driver_name);
	printf("  switch_info: name=%s domain_id=%s switch_port=%u\n",
	       di.switch_info.name ? di.switch_info.name : "(null)",
	       di.switch_info.domain_id == RTE_ETH_DEV_SWITCH_DOMAIN_ID_INVALID ?
	       "INVALID (no switch domain)" : "valid",
	       di.switch_info.port_id);
	printf("  is a representor: %s\n",
	       (*di.dev_flags & RTE_ETH_DEV_REPRESENTOR) ? "yes" : "no");
	printf("  dev_capa: FLOW_RULE_KEEP=%s FLOW_SHARED_OBJECT_KEEP=%s\n",
	       (di.dev_capa & RTE_ETH_DEV_CAPA_FLOW_RULE_KEEP) ? "yes" : "no",
	       (di.dev_capa & RTE_ETH_DEV_CAPA_FLOW_SHARED_OBJECT_KEEP) ?
	       "yes" : "no");

	/* NULL info: just ask how many ranges there are. */
	ret = rte_eth_representor_info_get(port, NULL);
	printf("  rte_eth_representor_info_get: %d%s%s\n", ret,
	       ret < 0 ? " " : " range(s)", ret < 0 ? rte_strerror(-ret) : "");

	memset(&err, 0, sizeof(err));
	ret = rte_flow_pick_transfer_proxy(port, &proxy, &err);
	if (ret == 0)
		printf("  rte_flow_pick_transfer_proxy: OK, proxy port = %u%s\n",
		       proxy, proxy == port ? " (itself: the PMD has no "
		       "pick_transfer_proxy op)" : "");
	else
		printf("  rte_flow_pick_transfer_proxy: %d (%s) \"%s\"\n", ret,
		       rte_strerror(-ret), err.message ? err.message : "");

	/* Two transfer rules. Note: transfer rules set ONLY attr.transfer;
	 * ingress/egress must be 0 (ethdev itself rejects the mix). */
	const struct rte_flow_attr attr = { .transfer = 1 };
	const struct rte_flow_item_ethdev from = { .port_id = other };
	const struct rte_flow_action_ethdev to = { .port_id = port };
	const struct rte_flow_item pattern[] = {
		{ .type = RTE_FLOW_ITEM_TYPE_REPRESENTED_PORT, .spec = &from },
		{ .type = RTE_FLOW_ITEM_TYPE_ETH },
		{ .type = RTE_FLOW_ITEM_TYPE_END },
	};
	const struct rte_flow_action to_entity[] = {
		{ .type = RTE_FLOW_ACTION_TYPE_REPRESENTED_PORT, .conf = &to },
		{ .type = RTE_FLOW_ACTION_TYPE_END },
	};
	const struct rte_flow_action to_app[] = {
		{ .type = RTE_FLOW_ACTION_TYPE_PORT_REPRESENTOR, .conf = &to },
		{ .type = RTE_FLOW_ACTION_TYPE_END },
	};

	printf("  validate transfer REPRESENTED_PORT(%u) -> REPRESENTED_PORT(%u): ",
	       other, port);
	memset(&err, 0, sizeof(err));
	ret = rte_flow_validate(port, &attr, pattern, to_entity, &err);
	if (ret == 0)
		printf("OK\n");
	else
		flow_print_error(ret, &err, pattern, 3, to_entity, 2);

	printf("  validate transfer REPRESENTED_PORT(%u) -> PORT_REPRESENTOR(%u): ",
	       other, port);
	memset(&err, 0, sizeof(err));
	ret = rte_flow_validate(port, &attr, pattern, to_app, &err);
	if (ret == 0)
		printf("OK\n");
	else
		flow_print_error(ret, &err, pattern, 3, to_app, 2);
}

int
main(int argc, char **argv)
{
	uint16_t port, n;
	int ret;

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	n = rte_eth_dev_count_avail();
	if (n < 2)
		rte_exit(EXIT_FAILURE, "need two ports (net_null0, net_tap0)\n");
	printf("%u ports. RTE_ETH_DEV_SWITCH_DOMAIN_ID_INVALID = %u\n", n,
	       RTE_ETH_DEV_SWITCH_DOMAIN_ID_INVALID);

	RTE_ETH_FOREACH_DEV(port)
		probe_port(port, port == 0 ? 1 : 0);

	/* Representors are created by the PF's PMD from a devarg such as
	 * -a 0000:3b:00.0,representor=vf[0-3]. A vdev PMD has no PF behind it,
	 * so the key is simply unknown to it. */
	printf("\nrte_dev_probe(\"net_null9,representor=[0-3]\"): ");
	fflush(stdout);
	ret = rte_dev_probe("net_null9,representor=[0-3]");
	/* The return value is just "failed" (-1 here); the reason is in
	 * the log lines the PMD and EAL print above. */
	printf("ret=%d\n", ret);

	RTE_ETH_FOREACH_DEV(port)
		rte_eth_dev_close(port);
	rte_eal_cleanup();
	return 0;
}
