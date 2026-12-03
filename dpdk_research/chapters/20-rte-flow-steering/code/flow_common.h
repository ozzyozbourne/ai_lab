/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 20 - helpers shared by the rte_flow examples.
 *
 *   flow_port_init()      configure + start a port with N Rx/Tx queues
 *   flow_error_type_str() name of an enum rte_flow_error_type value
 *   flow_print_error()    print a struct rte_flow_error, and turn its
 *                         'cause' pointer back into "pattern[i]" or
 *                         "actions[i]" when it points into our arrays
 */
#ifndef CH20_FLOW_COMMON_H
#define CH20_FLOW_COMMON_H

#include <stdio.h>
#include <string.h>
#include <rte_ethdev.h>
#include <rte_flow.h>
#include <rte_mbuf.h>

static __rte_unused const char *
flow_error_type_str(enum rte_flow_error_type t)
{
	/* Order matches enum rte_flow_error_type in lib/ethdev/rte_flow.h */
	static const char *const names[] = {
		[RTE_FLOW_ERROR_TYPE_NONE]           = "NONE",
		[RTE_FLOW_ERROR_TYPE_UNSPECIFIED]    = "UNSPECIFIED",
		[RTE_FLOW_ERROR_TYPE_HANDLE]         = "HANDLE",
		[RTE_FLOW_ERROR_TYPE_ATTR_GROUP]     = "ATTR_GROUP",
		[RTE_FLOW_ERROR_TYPE_ATTR_PRIORITY]  = "ATTR_PRIORITY",
		[RTE_FLOW_ERROR_TYPE_ATTR_INGRESS]   = "ATTR_INGRESS",
		[RTE_FLOW_ERROR_TYPE_ATTR_EGRESS]    = "ATTR_EGRESS",
		[RTE_FLOW_ERROR_TYPE_ATTR_TRANSFER]  = "ATTR_TRANSFER",
		[RTE_FLOW_ERROR_TYPE_ATTR]           = "ATTR",
		[RTE_FLOW_ERROR_TYPE_ITEM_NUM]       = "ITEM_NUM",
		[RTE_FLOW_ERROR_TYPE_ITEM_SPEC]      = "ITEM_SPEC",
		[RTE_FLOW_ERROR_TYPE_ITEM_LAST]      = "ITEM_LAST",
		[RTE_FLOW_ERROR_TYPE_ITEM_MASK]      = "ITEM_MASK",
		[RTE_FLOW_ERROR_TYPE_ITEM]           = "ITEM",
		[RTE_FLOW_ERROR_TYPE_ACTION_NUM]     = "ACTION_NUM",
		[RTE_FLOW_ERROR_TYPE_ACTION_CONF]    = "ACTION_CONF",
		[RTE_FLOW_ERROR_TYPE_ACTION]         = "ACTION",
		[RTE_FLOW_ERROR_TYPE_STATE]          = "STATE",
	};
	if ((unsigned int)t < RTE_DIM(names) && names[t] != NULL)
		return names[t];
	return "?";
}

/*
 * error.cause is "the object responsible for the error". Most PMDs point it
 * at the offending element of the arrays YOU passed in, so pointer
 * arithmetic gives the index. Always range-check: it may also point at the
 * attr, at a PMD-internal object, or be NULL.
 */
static __rte_unused void
flow_print_error(int ret, const struct rte_flow_error *err,
		 const struct rte_flow_item *pattern, int n_items,
		 const struct rte_flow_action *actions, int n_actions)
{
	char where[32] = "-";
	const char *cause = err->cause;

	if (cause != NULL && pattern != NULL &&
	    cause >= (const char *)pattern &&
	    cause < (const char *)(pattern + n_items))
		snprintf(where, sizeof(where), "pattern[%d]",
			 (int)((const struct rte_flow_item *)err->cause - pattern));
	else if (cause != NULL && actions != NULL &&
		 cause >= (const char *)actions &&
		 cause < (const char *)(actions + n_actions))
		snprintf(where, sizeof(where), "actions[%d]",
			 (int)((const struct rte_flow_action *)err->cause - actions));
	else if (cause != NULL)
		snprintf(where, sizeof(where), "other object");

	printf("FAIL ret=%d (%s)\n", ret, rte_strerror(-ret));
	printf("      error.type=%d %s, cause=%s, message=\"%s\"\n",
	       err->type, flow_error_type_str(err->type), where,
	       err->message ? err->message : "(none)");
}

/* Configure a port with nb_q Rx and Tx queues, no RSS, and start it. */
static __rte_unused int
flow_port_init(uint16_t port, uint16_t nb_q, struct rte_mempool *mp,
	       int start)
{
	struct rte_eth_conf conf;
	uint16_t q;
	int ret;

	memset(&conf, 0, sizeof(conf));
	ret = rte_eth_dev_configure(port, nb_q, nb_q, &conf);
	if (ret < 0)
		return ret;
	for (q = 0; q < nb_q; q++) {
		ret = rte_eth_rx_queue_setup(port, q, 256,
				rte_eth_dev_socket_id(port), NULL, mp);
		if (ret < 0)
			return ret;
		ret = rte_eth_tx_queue_setup(port, q, 256,
				rte_eth_dev_socket_id(port), NULL);
		if (ret < 0)
			return ret;
	}
	return start ? rte_eth_dev_start(port) : 0;
}

#endif /* CH20_FLOW_COMMON_H */
