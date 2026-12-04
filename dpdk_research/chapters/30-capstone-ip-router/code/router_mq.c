/* SPDX-License-Identifier: BSD-3-Clause
 * router_mq.c - capstone stage 4: the stage 3 router scaled out.
 *
 * It is router.c compiled with ROUTER_MQ defined. Grep router.c for
 * "ROUTER_MQ" to see the whole diff, which is deliberately tiny:
 *   - two queues per port by default (--queues 2), one data lcore each;
 *     net_af_packet must be started with qpairs=2,fanout_mode=hash so the
 *     kernel's flow hash keeps every flow on one queue (and one lcore);
 *   - the neighbour table gets RTE_HASH_EXTRA_FLAGS_MULTI_WRITER_ADD on top
 *     of RW_CONCURRENCY_LF, because every data lcore can learn neighbours.
 * Everything else was already written for N lcores in stage 3: per-lcore
 * stats, meters, parked-packet tables and Tx buffers, LPM lookups under
 * RCU QSBR with one reader id per lcore, and queue q of every port owned
 * by exactly one lcore.
 */
#define ROUTER_MQ 1
#include "router.c"
