/* SPDX-License-Identifier: BSD-3-Clause
 *
 * graph_mini.c - a small but complete rte_graph program (chapter 28).
 *
 * Topology (a "fan-out then converge" graph, like eth -> mpls -> ipv4):
 *
 *            +--> decap --+
 *   gen --> classify      +--> ip4 --> sink
 *            +------------+
 *
 *   gen       source node: allocates 32 real mbufs per walk and writes an
 *             Ethernet/IPv4/UDP header; every 4th packet uses UDP port 4789
 *             (pretend it is a tunnel that must be decapsulated first)
 *   classify  per-object decision with rte_node_enqueue_x1(): edge 0 =
 *             decap (port 4789), edge 1 = ip4 (everything else)
 *   decap     "removes" the tunnel (here: just counts) and hands its whole
 *             stream on with rte_node_next_stream_move()
 *   ip4       decrements TTL, then moves its whole stream to sink
 *   sink      frees the mbufs and counts them
 *
 * What it shows:
 *   - RTE_NODE_REGISTER, struct rte_node_register, next_nodes[] edges
 *   - rte_graph_create() from node name patterns, rte_graph_lookup()
 *   - rte_graph_worker_model_set()/get() (run-to-completion model)
 *   - rte_graph_walk(): the 26.11 topological pending-bitmap walk visits ip4
 *     ONCE per walk although it receives packets from two upstream nodes
 *   - per-object enqueue vs stream move ("home run")
 *   - rte_graph_cluster_stats_*: calls, objs, objs/call, cycles/call
 *   - rte_graph_export(): Graphviz dot file
 *   - graph pcap capture (rte_graph_param.pcap_enable) into a pcapng file
 *
 * Run (see run.sh):
 *   ./graph_mini -l 0 --no-pci --no-huge -m 128 --file-prefix=ch28-graph \
 *       --vdev=net_null0 [-- -p]
 * With "-- -p" the graph is created with pcap_enable and writes the first
 * 12 packets seen by any node to graph_mini_trace_XXXXXX.pcapng.
 * The net_null port only exists so that the pcapng file has an interface
 * block for mbuf->port 0; the program never configures or polls it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <rte_eal.h>
#include <rte_lcore.h>
#include <rte_mbuf.h>
#include <rte_ether.h>
#include <rte_ip.h>
#include <rte_udp.h>
#include <rte_byteorder.h>
#include <rte_graph.h>
#include <rte_graph_worker.h>

#define WALKS     1000
#define GEN_BURST 32
#define TUNNEL_PORT 4789

static struct rte_mempool *pool;   /* gen allocates from here */
static uint64_t generated, sunk, decapped, ttl_done;
static bool want_pcap;             /* app option -p: graph pcap capture */

/* ---------- node: gen (source) ---------- */
static uint16_t
gen_process(struct rte_graph *g, struct rte_node *node, void **objs, uint16_t n)
{
	RTE_SET_USED(objs);   /* a source node gets no input objects */
	RTE_SET_USED(n);

	/* Ask for room for GEN_BURST pointers on edge 0 (classify). */
	void **to = rte_node_next_stream_get(g, node, 0, GEN_BURST);
	struct rte_mbuf *m[GEN_BURST];

	if (rte_pktmbuf_alloc_bulk(pool, m, GEN_BURST) != 0)
		return 0;   /* pool empty: produce nothing this walk */

	for (int i = 0; i < GEN_BURST; i++) {
		const uint16_t len = sizeof(struct rte_ether_hdr) +
			sizeof(struct rte_ipv4_hdr) + sizeof(struct rte_udp_hdr) + 18;
		char *p = rte_pktmbuf_append(m[i], len);
		if (p == NULL)   /* cannot happen with 2 KB data rooms */
			rte_panic("append failed\n");
		struct rte_ether_hdr *eth = (struct rte_ether_hdr *)p;
		struct rte_ipv4_hdr *ip = (struct rte_ipv4_hdr *)(eth + 1);
		struct rte_udp_hdr *udp = (struct rte_udp_hdr *)(ip + 1);

		memset(p, 0, len);
		eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);
		eth->src_addr.addr_bytes[0] = 0x02;
		eth->dst_addr.addr_bytes[0] = 0x02;
		eth->dst_addr.addr_bytes[5] = 0x01;
		ip->version_ihl = RTE_IPV4_VHL_DEF;
		ip->time_to_live = 64;
		ip->next_proto_id = IPPROTO_UDP;
		ip->total_length = rte_cpu_to_be_16(len - sizeof(*eth));
		ip->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 28, 0, 1));
		ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(10, 28, 1, 1));
		ip->hdr_checksum = rte_ipv4_cksum(ip);
		udp->src_port = rte_cpu_to_be_16(1024);
		udp->dst_port = rte_cpu_to_be_16((generated % 4) == 3 ? TUNNEL_PORT : 2000);
		udp->dgram_len = rte_cpu_to_be_16(len - sizeof(*eth) - sizeof(*ip));
		m[i]->port = 0;
		to[i] = m[i];
		generated++;
	}
	/* Publish them: sets classify's bit in the pending bitmap. */
	rte_node_next_stream_put(g, node, 0, GEN_BURST);
	return GEN_BURST;
}

/* ---------- node: classify (per-object fan-out) ---------- */
static uint16_t
cls_process(struct rte_graph *g, struct rte_node *node, void **objs, uint16_t n)
{
	for (uint16_t i = 0; i < n; i++) {
		struct rte_mbuf *m = objs[i];
		struct rte_udp_hdr *udp = rte_pktmbuf_mtod_offset(m, struct rte_udp_hdr *,
			sizeof(struct rte_ether_hdr) + sizeof(struct rte_ipv4_hdr));
		rte_edge_t next = udp->dst_port == rte_cpu_to_be_16(TUNNEL_PORT) ? 0 : 1;

		/* One pointer copied into the chosen next node's stream. */
		rte_node_enqueue_x1(g, node, next, m);
	}
	return n;
}

/* ---------- node: decap (whole-stream hand-off) ---------- */
static uint16_t
decap_process(struct rte_graph *g, struct rte_node *node, void **objs, uint16_t n)
{
	RTE_SET_USED(objs);
	decapped += n;
	/* Home run: give the whole stream to edge 0 (ip4). If ip4's stream is
	 * empty the two stream buffers are swapped (no copy); here ip4 already
	 * holds packets from classify, so the library falls back to a copy. */
	rte_node_next_stream_move(g, node, 0);
	return n;
}

/* ---------- node: ip4 (the converge node) ---------- */
static uint16_t
ip4_process(struct rte_graph *g, struct rte_node *node, void **objs, uint16_t n)
{
	for (uint16_t i = 0; i < n; i++) {
		struct rte_ipv4_hdr *ip = rte_pktmbuf_mtod_offset((struct rte_mbuf *)objs[i],
			struct rte_ipv4_hdr *, sizeof(struct rte_ether_hdr));
		ip->time_to_live--;
		ip->hdr_checksum = 0;
		ip->hdr_checksum = rte_ipv4_cksum(ip);
	}
	ttl_done += n;
	rte_node_next_stream_move(g, node, 0);   /* sink is empty: pointer swap */
	return n;
}

/* ---------- node: sink ---------- */
static uint16_t
sink_process(struct rte_graph *g, struct rte_node *node, void **objs, uint16_t n)
{
	RTE_SET_USED(g);
	RTE_SET_USED(node);
	rte_pktmbuf_free_bulk((struct rte_mbuf **)objs, n);
	sunk += n;
	return n;
}

/* Registration: RTE_NODE_REGISTER() expands to an RTE_INIT constructor that
 * calls __rte_node_register() before main(). Edges are given by NAME and
 * resolved when a graph is created, so the order of these blocks is free. */
static struct rte_node_register gen_node = {
	.name = "gen", .flags = RTE_NODE_SOURCE_F, .process = gen_process,
	.nb_edges = 1, .next_nodes = { "classify" },
};
static struct rte_node_register cls_node = {
	.name = "classify", .process = cls_process,
	.nb_edges = 2, .next_nodes = { "decap", "ip4" },
};
static struct rte_node_register decap_node = {
	.name = "decap", .process = decap_process,
	.nb_edges = 1, .next_nodes = { "ip4" },
};
static struct rte_node_register ip4_node = {
	.name = "ip4", .process = ip4_process,
	.nb_edges = 1, .next_nodes = { "sink" },
};
static struct rte_node_register sink_node = {
	.name = "sink", .process = sink_process,
};
RTE_NODE_REGISTER(gen_node);
RTE_NODE_REGISTER(cls_node);
RTE_NODE_REGISTER(decap_node);
RTE_NODE_REGISTER(ip4_node);
RTE_NODE_REGISTER(sink_node);

static void
print_stats(const char *title)
{
	const char *gp[] = { "mini" };
	struct rte_graph_cluster_stats_param sp = {
		.socket_id = SOCKET_ID_ANY, .fn = NULL, .f = stdout,
		.nb_graph_patterns = 1, .graph_patterns = gp,
	};
	struct rte_graph_cluster_stats *st = rte_graph_cluster_stats_create(&sp);

	printf("%s\n", title);
	if (st == NULL) {
		printf("stats create failed\n");
		return;
	}
	rte_graph_cluster_stats_get(st, 0);
	rte_graph_cluster_stats_destroy(st);
}

int
main(int argc, char **argv)
{
	int ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	if (argc > 1 && strcmp(argv[1], "-p") == 0)
		want_pcap = true;

	pool = rte_pktmbuf_pool_create("ch28_pool", 1024, 0, 0,
				       RTE_MBUF_DEFAULT_BUF_SIZE, SOCKET_ID_ANY);
	if (pool == NULL)
		rte_exit(EXIT_FAILURE, "mbuf pool: %s\n", rte_strerror(rte_errno));

	printf("registered nodes: ");
	for (rte_node_t id = 0; id < rte_node_max_count(); id++) {
		const char *nm = rte_node_id_to_name(id);
		if (nm != NULL && (strcmp(nm, "gen") == 0 || strcmp(nm, "classify") == 0 ||
		    strcmp(nm, "decap") == 0 || strcmp(nm, "ip4") == 0 || strcmp(nm, "sink") == 0))
			printf("%s(id %u) ", nm, id);
	}
	printf("\ntotal registered in this binary (incl. lib/node): %u\n",
	       rte_node_max_count());

	/* Patterns are shell globs over node names; the matched nodes are the
	 * starting set, and rte_graph_create() adds every node reachable
	 * through their next_nodes[] edges. */
	const char *patterns[] = { "gen", "classify", "decap", "ip4", "sink" };
	struct rte_graph_param prm = {
		.socket_id = SOCKET_ID_ANY,
		.nb_node_patterns = RTE_DIM(patterns),
		.node_patterns = patterns,
		.pcap_enable = want_pcap,         /* capture at every node ...   */
		.num_pkt_to_capture = 12,         /* ... but only 12 packets total */
		.pcap_filename = (char *)"graph_mini_trace",
	};
	rte_graph_t id = rte_graph_create("mini", &prm);
	if (id == RTE_GRAPH_ID_INVALID)
		rte_exit(EXIT_FAILURE, "rte_graph_create: %s\n", rte_strerror(rte_errno));

	struct rte_graph *g = rte_graph_lookup("mini");
	rte_graph_worker_model_set(RTE_GRAPH_MODEL_RTC);
	printf("graph 'mini' id=%u, worker model=%s\n", id,
	       rte_graph_worker_model_get(g) == RTE_GRAPH_MODEL_RTC ? "RTC" : "mcore-dispatch");

	/* One walk: seed source bits, then repeatedly run the lowest pending
	 * bit's node (bits are ordered by topological depth). */
	rte_graph_walk(g);
	printf("after 1 walk : generated=%lu decapped=%lu ip4=%lu sunk=%lu\n",
	       (unsigned long)generated, (unsigned long)decapped,
	       (unsigned long)ttl_done, (unsigned long)sunk);

	uint64_t t0 = rte_rdtsc();
	for (int i = 1; i < WALKS; i++)
		rte_graph_walk(g);
	uint64_t t1 = rte_rdtsc();

	printf("after %d walks: generated=%lu decapped=%lu ip4=%lu sunk=%lu\n", WALKS,
	       (unsigned long)generated, (unsigned long)decapped,
	       (unsigned long)ttl_done, (unsigned long)sunk);
	printf("cycles per walk (32 pkts, stats on, pcap %s): %.0f\n",
	       want_pcap ? "on" : "off", (double)(t1 - t0) / (WALKS - 1));
	printf("mbufs in use after the run: %u (expect 0: sink freed all)\n",
	       rte_mempool_in_use_count(pool));

	print_stats("cluster stats (one row per node):");

	FILE *f = fopen("graph_mini.dot", "w");
	if (f != NULL) {
		rte_graph_export("mini", f);
		fclose(f);
		printf("wrote graph_mini.dot\n");
	}

	rte_graph_destroy(id);
	rte_mempool_free(pool);
	rte_eal_cleanup();
	return 0;
}
