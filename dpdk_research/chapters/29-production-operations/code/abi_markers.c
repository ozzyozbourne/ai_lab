/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 29: abi_markers.c - compile-only demo of __rte_experimental and
 * __rte_internal (lib/eal/include/rte_compat.h). abi_inspect.sh compiles it
 * three ways; it is never linked or run.
 *   default                      -> warning: experimental symbol used
 *   -DALLOW_EXPERIMENTAL_API     -> clean
 *   -DUSE_INTERNAL               -> error: internal symbol used
 */
#include <rte_ethdev.h>
#include <rte_mempool.h>

/* experimental in 26.11: may change or disappear in any release */
const char *connector_name(void)
{
	return rte_eth_link_connector_to_str(RTE_ETH_LINK_CONNECTOR_NONE);
}

#ifdef USE_INTERNAL
static void cb(enum rte_mempool_event e, struct rte_mempool *mp, void *arg)
{
	(void)e; (void)mp; (void)arg;
}
/* internal: for drivers inside the DPDK tree only, no ABI promise at all */
int hook(void)
{
	return rte_mempool_event_callback_register(cb, NULL);
}
#endif
