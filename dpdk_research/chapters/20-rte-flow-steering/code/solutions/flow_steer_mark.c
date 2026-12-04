/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 20 - solution to exercise 2: implement the MARK action in the
 * software matcher, so that the mark reaches the application exactly where
 * a NIC would put it:
 *
 *   m->hash.fdir.hi = mark id
 *   m->ol_flags    |= RTE_MBUF_F_RX_FDIR | RTE_MBUF_F_RX_FDIR_ID
 *
 * (FLAG sets only RTE_MBUF_F_RX_FDIR.) On a real port the application must
 * also call rte_eth_rx_metadata_negotiate(port, &features) with
 * RTE_ETH_RX_METADATA_USER_MARK BEFORE rte_eth_dev_configure(), or the
 * PMD may not deliver marks at all (see flow_caps.c).
 *
 * This file defines SW_MARK_IMPLEMENTED and its own sw_mark(), then pulls in
 * the unchanged main program. Build: make flow_steer_mark
 */
#include <rte_mbuf.h>
#include <rte_flow.h>

#define SW_MARK_IMPLEMENTED
static void
sw_mark(struct rte_mbuf *m, const struct rte_flow_action_mark *mark)
{
	m->hash.fdir.hi = mark->id;
	m->ol_flags |= RTE_MBUF_F_RX_FDIR | RTE_MBUF_F_RX_FDIR_ID;
}

#include "flow_steer_sw.c"
