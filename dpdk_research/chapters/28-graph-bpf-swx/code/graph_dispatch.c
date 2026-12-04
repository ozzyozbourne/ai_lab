/* SPDX-License-Identifier: BSD-3-Clause
 *
 * graph_dispatch.c - the mcore dispatch worker model (chapter 28).
 *
 * The same three-node graph  gen -> work -> sink  is run so that each node
 * is pinned to an lcore. In the run-to-completion (RTC) model one lcore
 * walks the whole graph; in the mcore dispatch model every node has an
 * lcore affinity and a walk that reaches a node owned by another lcore
 * hands the node's stream over to that lcore through a work queue.
 *
 *   lcore 1:  gen    (source)
 *   lcore 2:  work -> sink
 *
 * Steps (mirrors examples/l3fwd-graph/main.c graph_config_mcore_dispatch()):
 *   1. rte_graph_model_mcore_dispatch_node_lcore_affinity_set() per node
 *   2. rte_graph_create() a parent graph, rte_graph_worker_model_set()
 *   3. rte_graph_clone() once per worker lcore and
 *      rte_graph_model_mcore_dispatch_core_bind() the clone to it
 *   4. each worker lcore loops on rte_graph_walk(its clone)
 * The objects are plain integers cast to void *, so no mempool is needed.
 *
 * Run:  ./graph_dispatch -l 0-2 --no-pci --no-huge -m 128 --file-prefix=ch28-disp
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <rte_eal.h>
#include <rte_lcore.h>
#include <rte_launch.h>
#include <rte_cycles.h>
#include <rte_graph.h>
#include <rte_graph_worker.h>

#define TOTAL 64000          /* objects the source produces in total */
#define BURST 32

static RTE_ATOMIC(uint64_t) produced;   /* written by gen only */
static RTE_ATOMIC(uint64_t) consumed;   /* written by sink only */
static RTE_ATOMIC(int) quit;
/* which lcore ran each node, and how many objects it saw there */
static uint64_t ran_on[3][RTE_MAX_LCORE];

static uint16_t
gen_process(struct rte_graph *g, struct rte_node *node, void **objs, uint16_t n)
{
	RTE_SET_USED(objs);
	RTE_SET_USED(n);
	uint64_t p = rte_atomic_load_explicit(&produced, rte_memory_order_relaxed);
	if (p >= TOTAL)
		return 0;
	void **to = rte_node_next_stream_get(g, node, 0, BURST);
	for (int i = 0; i < BURST; i++)
		to[i] = (void *)(uintptr_t)(p + i + 1);
	rte_node_next_stream_put(g, node, 0, BURST);
	rte_atomic_store_explicit(&produced, p + BURST, rte_memory_order_relaxed);
	ran_on[0][rte_lcore_id()] += BURST;
	return BURST;
}

static uint16_t
work_process(struct rte_graph *g, struct rte_node *node, void **objs, uint16_t n)
{
	RTE_SET_USED(objs);
	ran_on[1][rte_lcore_id()] += n;
	rte_node_next_stream_move(g, node, 0);
	return n;
}

static uint16_t
sink_process(struct rte_graph *g, struct rte_node *node, void **objs, uint16_t n)
{
	RTE_SET_USED(g);
	RTE_SET_USED(node);
	RTE_SET_USED(objs);
	ran_on[2][rte_lcore_id()] += n;
	rte_atomic_fetch_add_explicit(&consumed, n, rte_memory_order_release);
	return n;
}

static struct rte_node_register gen_node = {
	.name = "d_gen", .flags = RTE_NODE_SOURCE_F, .process = gen_process,
	.nb_edges = 1, .next_nodes = { "d_work" },
};
static struct rte_node_register work_node = {
	.name = "d_work", .process = work_process,
	.nb_edges = 1, .next_nodes = { "d_sink" },
};
static struct rte_node_register sink_node = {
	.name = "d_sink", .process = sink_process,
};
RTE_NODE_REGISTER(gen_node);
RTE_NODE_REGISTER(work_node);
RTE_NODE_REGISTER(sink_node);

static struct rte_graph *lcore_graph[RTE_MAX_LCORE];

static int
worker(void *arg)
{
	RTE_SET_USED(arg);
	struct rte_graph *g = lcore_graph[rte_lcore_id()];
	uint64_t walks = 0;

	if (g == NULL)
		return 0;
	while (!rte_atomic_load_explicit(&quit, rte_memory_order_acquire)) {
		rte_graph_walk(g);
		walks++;
	}
	printf("lcore %u walked graph %s %lu times\n", rte_lcore_id(), g->name,
	       (unsigned long)walks);
	return 0;
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	if (rte_lcore_count() < 3)
		rte_exit(EXIT_FAILURE, "need 3 lcores: -l 0-2\n");

	unsigned int l1 = rte_get_next_lcore(rte_get_main_lcore(), 1, 0);
	unsigned int l2 = rte_get_next_lcore(l1, 1, 0);

	/* 1. pin every node to an lcore BEFORE the graph is created/cloned */
	rte_graph_model_mcore_dispatch_node_lcore_affinity_set("d_gen", l1);
	rte_graph_model_mcore_dispatch_node_lcore_affinity_set("d_work", l2);
	rte_graph_model_mcore_dispatch_node_lcore_affinity_set("d_sink", l2);

	/* 2. the parent graph; it is never walked itself */
	const char *patterns[] = { "d_gen", "d_work", "d_sink" };
	struct rte_graph_param prm = {
		.socket_id = SOCKET_ID_ANY,
		.nb_node_patterns = RTE_DIM(patterns),
		.node_patterns = patterns,
	};
	rte_graph_t parent = rte_graph_create("disp", &prm);
	if (parent == RTE_GRAPH_ID_INVALID)
		rte_exit(EXIT_FAILURE, "rte_graph_create failed\n");
	if (rte_graph_worker_model_set(RTE_GRAPH_MODEL_MCORE_DISPATCH) != 0)
		rte_exit(EXIT_FAILURE, "model set failed\n");

	/* 3. one clone per worker lcore, bound to it */
	unsigned int lc[2] = { l1, l2 };
	rte_graph_t clone_id[2];
	for (int i = 0; i < 2; i++) {
		char sfx[16];
		snprintf(sfx, sizeof(sfx), "lc%u", lc[i]);
		rte_graph_t id = rte_graph_clone(parent, sfx, &prm);
		if (id == RTE_GRAPH_ID_INVALID)
			rte_exit(EXIT_FAILURE, "rte_graph_clone failed\n");
		clone_id[i] = id;
		int ret = rte_graph_model_mcore_dispatch_core_bind(id, lc[i]);
		lcore_graph[lc[i]] = rte_graph_lookup(rte_graph_id_to_name(id));
		printf("clone %-10s id=%u bound to lcore %u (ret=%d) model=%s\n",
		       rte_graph_id_to_name(id), id, lc[i], ret,
		       rte_graph_worker_model_get(lcore_graph[lc[i]]) ==
			       RTE_GRAPH_MODEL_MCORE_DISPATCH ? "mcore-dispatch" : "RTC");
	}

	/* 4. walk on the two workers until the sink has everything */
	rte_eal_mp_remote_launch(worker, NULL, SKIP_MAIN);
	uint64_t deadline = rte_get_timer_cycles() + 5 * rte_get_timer_hz();
	while (rte_atomic_load_explicit(&consumed, rte_memory_order_acquire) < TOTAL &&
	       rte_get_timer_cycles() < deadline)
		rte_delay_us_sleep(1000);
	rte_atomic_store_explicit(&quit, 1, rte_memory_order_release);
	rte_eal_mp_wait_lcore();

	printf("produced=%lu consumed=%lu\n",
	       (unsigned long)rte_atomic_load_explicit(&produced, rte_memory_order_relaxed),
	       (unsigned long)rte_atomic_load_explicit(&consumed, rte_memory_order_relaxed));
	const char *nn[3] = { "d_gen", "d_work", "d_sink" };
	for (int n = 0; n < 3; n++)
		for (int i = 0; i < 2; i++)
			printf("node %-6s on lcore %u: %6lu objs\n", nn[n], lc[i],
			       (unsigned long)ran_on[n][lc[i]]);

	const char *gp[] = { "disp*" };
	struct rte_graph_cluster_stats_param sp = {
		.socket_id = SOCKET_ID_ANY, .f = stdout,
		.nb_graph_patterns = 1, .graph_patterns = gp,
	};
	struct rte_graph_cluster_stats *st = rte_graph_cluster_stats_create(&sp);
	if (st != NULL) {
		rte_graph_cluster_stats_get(st, 0);
		rte_graph_cluster_stats_destroy(st);
	}
	/* teardown: clones first (frees their dispatch work-queue rings and
	 * mempools), then the parent graph, then EAL */
	for (int i = 0; i < 2; i++)
		rte_graph_destroy(clone_id[i]);
	rte_graph_destroy(parent);
	rte_eal_cleanup();
	return 0;
}
