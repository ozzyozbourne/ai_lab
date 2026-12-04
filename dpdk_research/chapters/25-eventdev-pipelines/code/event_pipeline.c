/* SPDX-License-Identifier: BSD-3-Clause
 *
 * event_pipeline.c - a packet pipeline built on eventdev + adapters.
 *
 *  ethdev port 0 --[Rx adapter]--> Q0 stage 1 "classify"  (ATOMIC)
 *                                  Q1 stage 2 "MAC swap"  (ATOMIC)
 *                                 [Q2 stage 3 "TTL--"     (ORDERED or PARALLEL)]
 *                                  QTX single-link --[Tx adapter]--> port 0
 *
 *  lcore 0     : main: setup, monitoring, statistics, teardown
 *  lcores 1..N : workers. ONE loop handles every stage: the event's
 *                queue_id says which stage it is in
 *  lcore 3 (-S): service lcore. The event_sw scheduler, the Rx adapter and
 *                the Tx adapter are all software SERVICES and are mapped
 *                to it explicitly (rte_service_map_lcore_set)
 *
 * Options after "--":
 *   --vector          no Rx adapter: the main lcore polls the port and feeds
 *                     the EVENT VECTOR ADAPTER, which packs up to 16 mbufs
 *                     (or whatever arrived within 100 us) into one event
 *   --rx-vector       ask the Rx adapter itself to build vectors. On 26.11.0
 *                     this delivers broken events after the first flush (see
 *                     the chapter); the workers detect and count them
 *   --stages 3        add stage 3 (exercise 1)
 *   --third TYPE      ordered (default) or parallel: stage 3 schedule type
 *   --work US         busy-work per packet in stage 1 (default 0)
 *   --duration MS     run at most MS milliseconds (default 3000)
 *   --no-map          "forget" to map the adapter services: nothing flows
 *                     (the scheduler service is mapped by EAL defaults anyway)
 *
 * Shutdown follows the 26.11 rules: workers quiesce their ports, the
 * service lcore stops, adapters stop, and rte_event_dev_stop() flushes
 * whatever is still in flight into our stop-flush callback, which frees
 * the mbufs. At the end the mempool must be full again: no leaks.
 *
 * Run (pcap in -> pcap out):
 *   ./event_pipeline -l 0-3 -S 3 --no-pci --no-huge -m 256 \
 *       --file-prefix=ch25-pipe --vdev=event_sw0 \
 *       --vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=out.pcap
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_lcore.h>
#include <rte_cycles.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_ether.h>
#include <rte_ip.h>
#include <rte_eventdev.h>
#include <rte_event_eth_rx_adapter.h>
#include <rte_event_eth_tx_adapter.h>
#include <rte_event_vector_adapter.h>
#include <rte_service.h>
#include <rte_stdatomic.h>
#include <rte_random.h>
#include <rte_errno.h>

#define NB_MBUFS   8191
#define BURST      16
#define MAX_FLOWS  64
#define RXA_ID     0
#define TXA_ID     0
#define SVC_LCORE  3
#define ADAPTER_ENQ_DEPTH 256

static const uint8_t evdev = 0;
static const uint16_t eth_port = 0;
static int nb_stages = 2;
static uint8_t third_type = RTE_SCHED_TYPE_ORDERED;
static int use_vector, rx_vector, no_map;
static struct rte_event_vector_adapter *vadapter;
static unsigned int work_us, duration_ms = 3000;
static uint8_t q_tx;                  /* queue id of the Tx stage */
static struct rte_mempool *mbuf_pool, *vec_pool;

static RTE_ATOMIC(int) quit;
static uint64_t stage_pkts[4][RTE_MAX_LCORE];   /* [stage][lcore] */
static uint64_t stage_events[4][RTE_MAX_LCORE];
static uint64_t flow_pkts[MAX_FLOWS];           /* touched only in ATOMIC stage 1 */
static uint64_t idle_polls[RTE_MAX_LCORE];
static RTE_ATOMIC(uint64_t) quiesce_flushed, stop_flushed, bad_events;

/* ------------------------------------------------------------------ */
/* Per-packet work for each stage                                       */
/* ------------------------------------------------------------------ */
static void stage1_classify(struct rte_mbuf *m)
{
	struct rte_ether_hdr *eth = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);

	if (eth->ether_type == rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4)) {
		struct rte_ipv4_hdr *ip = (struct rte_ipv4_hdr *)(eth + 1);
		/* ATOMIC stage: no other core is inside this flow, so this
		 * per-flow counter needs no lock and no atomic op. */
		flow_pkts[(rte_be_to_cpu_32(ip->src_addr) - 1) % MAX_FLOWS]++;
	}
	if (work_us)
		rte_delay_us_block(work_us);
}

static void stage2_macswap(struct rte_mbuf *m)
{
	struct rte_ether_hdr *eth = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);
	struct rte_ether_addr tmp = eth->dst_addr;

	eth->dst_addr = eth->src_addr;
	eth->src_addr = tmp;
}

static void stage3_ttl(struct rte_mbuf *m)
{
	struct rte_ether_hdr *eth = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);

	if (eth->ether_type == rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4)) {
		struct rte_ipv4_hdr *ip = (struct rte_ipv4_hdr *)(eth + 1);
		ip->time_to_live--;
		ip->hdr_checksum = 0;
		ip->hdr_checksum = rte_ipv4_cksum(ip);
	}
	rte_delay_us_block(rte_rand() % 3);  /* uneven cost: tempts reordering */
}

static void do_stage(int stage, struct rte_mbuf *m)
{
	switch (stage) {
	case 0: stage1_classify(m); break;
	case 1: stage2_macswap(m); break;
	case 2: stage3_ttl(m); break;
	}
}

/* ------------------------------------------------------------------ */
/* Worker: one loop for all stages. Implicit release is on (default):  */
/* forwarding an event releases its atomic/ordered context.             */
/* ------------------------------------------------------------------ */
static void free_event(struct rte_event ev)
{
	if (ev.u64 == 0)        /* broken event: nothing to free */
		return;
	if (ev.event_type & RTE_EVENT_TYPE_VECTOR) {
		struct rte_event_vector *vec = ev.vec;
		rte_pktmbuf_free_bulk(&vec->mbufs[vec->elem_offset], vec->nb_elem);
		rte_mempool_put(rte_mempool_from_obj(vec), vec);
	} else {
		rte_pktmbuf_free(ev.mbuf);
	}
}

static void quiesce_cb(uint8_t dev_id, struct rte_event ev, void *arg)
{
	RTE_SET_USED(dev_id); RTE_SET_USED(arg);
	free_event(ev);
	rte_atomic_fetch_add_explicit(&quiesce_flushed, 1, rte_memory_order_relaxed);
}

static int worker(void *arg)
{
	const uint8_t port = (uint8_t)(uintptr_t)arg;
	const unsigned int lc = rte_lcore_id();
	struct rte_event ev[BURST];

	while (!rte_atomic_load_explicit(&quit, rte_memory_order_relaxed)) {
		uint16_t n = rte_event_dequeue_burst(evdev, port, ev, BURST, 0);

		if (n == 0) {
			/* No-op on event_sw (MAINTENANCE_FREE) but required on
			 * devices without that capability. Cheap: keep it. */
			rte_event_maintain(evdev, port, 0);
			idle_polls[lc]++;
			continue;
		}
		for (uint16_t i = 0; i < n; i++) {
			int stage = ev[i].queue_id;          /* Q0=stage1 ... */

			if (unlikely(ev[i].u64 == 0)) {
				/* An event without payload: never trust input
				 * blindly. Drop it, but RELEASE it so its
				 * credit and its atomic context come back. */
				rte_atomic_fetch_add_explicit(&bad_events, 1,
						rte_memory_order_relaxed);
				ev[i].op = RTE_EVENT_OP_RELEASE;
				continue;
			}
			if (ev[i].event_type & RTE_EVENT_TYPE_VECTOR) {
				struct rte_event_vector *vec = ev[i].vec;
				for (uint16_t k = 0; k < vec->nb_elem; k++)
					do_stage(stage, vec->mbufs[vec->elem_offset + k]);
				stage_pkts[stage][lc] += vec->nb_elem;
			} else {
				do_stage(stage, ev[i].mbuf);
				stage_pkts[stage][lc]++;
			}
			stage_events[stage][lc]++;

			ev[i].op = RTE_EVENT_OP_FORWARD;
			if (stage + 1 < nb_stages) {
				ev[i].queue_id = stage + 1;
				ev[i].sched_type = (stage + 1 == 2) ? third_type
								    : RTE_SCHED_TYPE_ATOMIC;
			} else {
				/* last stage: to the single-link Tx queue. The
				 * Tx adapter reads the Tx queue from each mbuf
				 * (or from vec->queue if vec->attr_valid). */
				if (!(ev[i].event_type & RTE_EVENT_TYPE_VECTOR))
					rte_event_eth_tx_adapter_txq_set(ev[i].mbuf, 0);
				else if (!ev[i].vec->attr_valid)
					for (uint16_t k = 0; k < ev[i].vec->nb_elem; k++)
						rte_event_eth_tx_adapter_txq_set(
						    ev[i].vec->mbufs[ev[i].vec->elem_offset + k], 0);
				ev[i].queue_id = q_tx;
				ev[i].sched_type = RTE_SCHED_TYPE_ATOMIC;
			}
		}
		uint16_t sent = 0;
		while (sent < n) {
			sent += rte_event_enqueue_burst(evdev, port, ev + sent, n - sent);
			if (rte_atomic_load_explicit(&quit, rte_memory_order_relaxed))
				break;
		}
		for (uint16_t i = sent; i < n; i++)   /* only on shutdown */
			free_event(ev[i]);
	}
	/* This lcore is done with its port: hand back anything the port
	 * still holds (prefetched / pre-scheduled events). */
	rte_event_port_quiesce(evdev, port, quiesce_cb, NULL);
	return 0;
}

/* Called by rte_event_dev_stop() once per event still inside the device. */
static void stop_flush_cb(uint8_t dev_id, struct rte_event ev, void *arg)
{
	RTE_SET_USED(dev_id); RTE_SET_USED(arg);
	free_event(ev);
	rte_atomic_fetch_add_explicit(&stop_flushed, 1, rte_memory_order_relaxed);
}

/* ------------------------------------------------------------------ */
/* Setup                                                               */
/* ------------------------------------------------------------------ */
static void port_init(void)
{
	struct rte_eth_conf conf = { 0 };

	if (rte_eth_dev_configure(eth_port, 1, 1, &conf) < 0 ||
	    rte_eth_rx_queue_setup(eth_port, 0, 1024, rte_socket_id(), NULL, mbuf_pool) < 0 ||
	    rte_eth_tx_queue_setup(eth_port, 0, 1024, rte_socket_id(), NULL) < 0 ||
	    rte_eth_dev_start(eth_port) < 0)
		rte_exit(1, "ethdev port %u init failed\n", eth_port);
}

static uint32_t svc_ids[4];
static int nb_svc;

static void map_service(uint32_t id, const char *what)
{
	svc_ids[nb_svc++] = id;       /* remembered for enable and teardown */
	if (no_map && strcmp(what, "scheduler") != 0) {
		/* enabled, but no lcore runs it: nothing moves, no error */
		printf("  %-10s service %-28s id=%u  NOT MAPPED (--no-map)\n",
		       what, rte_service_get_name(id), id);
		return;
	}
	/* The step this program exists to teach. We only MAP here; the
	 * runstate is switched on after the device is started. A service
	 * runs only when BOTH its app runstate and its component runstate
	 * are on. event_sw and the Rx/timer adapters set the component
	 * runstate at start, but the SW Tx adapter sets it at create, so
	 * once enabled it would poll an unstarted eventdev. Enabling
	 * services last is the simple rule that is always safe.
	 * A failed map is the silent failure this chapter warns about,
	 * so check it (e.g. -EINVAL if the lcore is not a service lcore). */
	int ret = rte_service_map_lcore_set(id, SVC_LCORE, 1);
	if (ret)
		rte_exit(1, "map %s service to lcore %d: %s\n", what,
			 SVC_LCORE, rte_strerror(-ret));
	printf("  %-10s service %-28s id=%u -> service lcore %d\n",
	       what, rte_service_get_name(id), id, SVC_LCORE);
}

static void enable_services(void)
{
	for (int i = 0; i < nb_svc; i++)
		rte_service_runstate_set(svc_ids[i], 1);
}

static void eventdev_init(int nb_workers)
{
	struct rte_event_dev_info info;
	struct rte_event_queue_conf qc;
	struct rte_event_port_conf pc;
	uint8_t qs[3] = { 0, 1, 2 };

	if (rte_event_dev_info_get(evdev, &info))
		rte_exit(1, "event_dev_info_get failed\n");
	q_tx = nb_stages;                 /* stages use Q0..Q(n-1); Tx = Qn */
	struct rte_event_dev_config cfg = {
		.nb_event_queues = nb_stages + 1,
		.nb_event_ports = nb_workers, /* adapters add their own ports */
		.nb_events_limit = 4096,
		.nb_event_queue_flows = 1024,
		.nb_event_port_dequeue_depth = BURST,
		.nb_event_port_enqueue_depth = ADAPTER_ENQ_DEPTH,
		.dequeue_timeout_ns = info.min_dequeue_timeout_ns,
	};
	if (rte_event_dev_configure(evdev, &cfg) < 0)
		rte_exit(1, "eventdev configure\n");

	for (int q = 0; q <= nb_stages; q++) {
		rte_event_queue_default_conf_get(evdev, q, &qc);
		qc.nb_atomic_flows = 1024;
		qc.nb_atomic_order_sequences = 1024;
		qc.schedule_type = (q == 2 && q != q_tx) ? third_type
							 : RTE_SCHED_TYPE_ATOMIC;
		if (q == q_tx)  /* exactly one port (the Tx adapter's) links it */
			qc.event_queue_cfg = RTE_EVENT_QUEUE_CFG_SINGLE_LINK;
		if (rte_event_queue_setup(evdev, q, &qc) < 0)
			rte_exit(1, "queue %d setup\n", q);
	}
	rte_event_port_default_conf_get(evdev, 0, &pc);
	for (int p = 0; p < nb_workers; p++) {
		if (rte_event_port_setup(evdev, p, &pc) < 0)
			rte_exit(1, "port %d setup\n", p);
		/* every worker port serves every stage queue */
		if (rte_event_port_link(evdev, p, qs, NULL, nb_stages) != nb_stages)
			rte_exit(1, "port %d link\n", p);
	}
	if (rte_event_dev_stop_flush_callback_register(evdev, stop_flush_cb, NULL))
		rte_exit(1, "stop flush register\n");
}

/* --vector: the event vector adapter (experimental in 26.11). It owns an
 * event port (added to the device like the other adapters) and a service
 * that flushes partly filled vectors when vector_timeout_ns expires. */
static void vector_adapter_init(void)
{
	struct rte_event_vector_adapter_info vi;
	struct rte_event_vector_adapter_conf vc;
	uint32_t caps, id;

	if (rte_event_vector_adapter_caps_get(evdev, &caps) ||
	    rte_event_vector_adapter_info_get(evdev, &vi))
		rte_exit(1, "vector adapter caps/info get failed\n");
	printf("  vector adapter: caps=0x%x size %u..%u timeout %" PRIu64 "..%" PRIu64
	       " ns, max %u adapters/queue\n", caps, vi.min_vector_sz, vi.max_vector_sz,
	       vi.min_vector_timeout_ns, vi.max_vector_timeout_ns,
	       vi.max_vector_adapters_per_event_queue);
	vec_pool = rte_event_vector_pool_create("vecs", 1024, 0, 16, rte_socket_id());
	if (vec_pool == NULL)
		rte_exit(1, "vector pool\n");
	memset(&vc, 0, sizeof(vc));
	vc.event_dev_id = evdev;
	vc.socket_id = rte_socket_id();
	vc.ev.queue_id = 0;                          /* stage 1 */
	vc.ev.sched_type = RTE_SCHED_TYPE_ATOMIC;    /* must match Q0 */
	vc.ev.event_type = RTE_EVENT_TYPE_ETHDEV_VECTOR;
	vc.ev.priority = RTE_EVENT_DEV_PRIORITY_NORMAL;
	vc.ev.flow_id = 0;          /* ONE flow id for the whole vector */
	vc.ev_fallback.event_type = RTE_EVENT_TYPE_ETHDEV;
	vc.vector_sz = 16;
	vc.vector_timeout_ns = RTE_MAX(100 * 1000ULL, vi.min_vector_timeout_ns);
	vc.vector_mp = vec_pool;
	vadapter = rte_event_vector_adapter_create(&vc);
	if (vadapter == NULL)
		rte_exit(1, "vector adapter create: %s\n", rte_strerror(rte_errno));
	if (rte_event_vector_adapter_service_id_get(vadapter, &id) == 0)
		map_service(id, "vector");
}

static void adapters_init(void)
{
	struct rte_event_port_conf pc;
	struct rte_event_eth_rx_adapter_queue_conf qconf;
	uint32_t caps, id;
	uint8_t txa_port;

	rte_event_port_default_conf_get(evdev, 0, &pc);
	/* The adapters' own event ports: let the Rx adapter push its whole
	 * buffer of events in one enqueue call (see the vector pitfall). */
	pc.enqueue_depth = ADAPTER_ENQ_DEPTH;
	pc.new_event_threshold = 4096;

	if (use_vector) {
		vector_adapter_init();
		goto tx;
	}
	/* ---- Rx adapter: ethdev Rx queue -> NEW events on Q0 ---- */
	if (rte_event_eth_rx_adapter_caps_get(evdev, eth_port, &caps))
		rte_exit(1, "rx adapter caps_get\n");
	if (rte_event_eth_rx_adapter_create(RXA_ID, evdev, &pc))
		rte_exit(1, "rx adapter create\n");
	memset(&qconf, 0, sizeof(qconf));
	qconf.servicing_weight = 1;              /* WRR weight of this Rx queue */
	qconf.ev.queue_id = 0;
	qconf.ev.sched_type = RTE_SCHED_TYPE_ATOMIC;
	qconf.ev.priority = RTE_EVENT_DEV_PRIORITY_NORMAL;
	if (rx_vector) {
		struct rte_event_eth_rx_adapter_vector_limits lim;

		if (!(caps & RTE_EVENT_ETH_RX_ADAPTER_CAP_EVENT_VECTOR))
			rte_exit(1, "Rx adapter cannot build vectors here\n");
		rte_event_eth_rx_adapter_vector_limits_get(evdev, eth_port, &lim);
		printf("  vector limits: size %u..%u, timeout %" PRIu64 "..%" PRIu64 " ns\n",
		       lim.min_sz, lim.max_sz, lim.min_timeout_ns, lim.max_timeout_ns);
		vec_pool = rte_event_vector_pool_create("vecs", 1024, 0, 16,
							rte_socket_id());
		if (vec_pool == NULL)
			rte_exit(1, "vector pool\n");
		qconf.rx_queue_flags |= RTE_EVENT_ETH_RX_ADAPTER_QUEUE_EVENT_VECTOR;
		qconf.vector_sz = 16;
		qconf.vector_timeout_ns = 100 * 1000;   /* 100 us */
		qconf.vector_mp = vec_pool;
	}
	/* queue_add on a SW adapter creates the service AND adds one event
	 * port to the device (it stops and reconfigures it if needed). */
	if (rte_event_eth_rx_adapter_queue_add(RXA_ID, eth_port, -1, &qconf))
		rte_exit(1, "rx adapter queue add\n");
	if (rte_event_eth_rx_adapter_service_id_get(RXA_ID, &id) == 0)
		map_service(id, "Rx adapter");

tx:
	/* ---- Tx adapter: events on QTX -> ethdev Tx queue ---- */
	if (rte_event_eth_tx_adapter_caps_get(evdev, eth_port, &caps))
		rte_exit(1, "tx adapter caps_get\n");
	if (rte_event_eth_tx_adapter_create(TXA_ID, evdev, &pc))
		rte_exit(1, "tx adapter create\n");
	if (rte_event_eth_tx_adapter_queue_add(TXA_ID, eth_port, -1))
		rte_exit(1, "tx adapter queue add\n");
	if (!(caps & RTE_EVENT_ETH_TX_ADAPTER_CAP_INTERNAL_PORT)) {
		/* SW Tx adapter: it owns an event port; WE must link our Tx
		 * queue to it, and workers enqueue normally to QTX. */
		rte_event_eth_tx_adapter_event_port_get(TXA_ID, &txa_port);
		if (rte_event_port_link(evdev, txa_port, &q_tx, NULL, 1) != 1)
			rte_exit(1, "link Tx adapter port\n");
		printf("  Tx adapter event port %u linked to single-link queue %u\n",
		       txa_port, q_tx);
	}
	if (rte_event_eth_tx_adapter_service_id_get(TXA_ID, &id) == 0)
		map_service(id, "Tx adapter");
	if (rte_event_dev_service_id_get(evdev, &id) == 0)
		map_service(id, "scheduler");
}

static void print_xstats(void)
{
	static const char *const names[] = {
		"dev_rx", "dev_tx", "dev_drop", "dev_sched_calls",
		"qid_0_rx", "qid_0_tx", "qid_1_rx", "qid_1_tx",
		"port_0_rx", "port_1_rx", "port_0_dequeues_returning_0",
		"port_1_dequeues_returning_0",
	};
	printf("eventdev xstats (by name):\n");
	for (unsigned int i = 0; i < RTE_DIM(names); i++) {
		uint64_t id;
		uint64_t v = rte_event_dev_xstats_by_name_get(evdev, names[i], &id);
		printf("  %-30s %12" PRIu64 "\n", names[i], v);
	}
}

static void parse_args(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--vector"))
			use_vector = 1;
		else if (!strcmp(argv[i], "--rx-vector"))
			rx_vector = 1;
		else if (!strcmp(argv[i], "--no-map"))
			no_map = 1;
		else if (!strcmp(argv[i], "--stages") && i + 1 < argc)
			nb_stages = atoi(argv[++i]) == 3 ? 3 : 2;
		else if (!strcmp(argv[i], "--third") && i + 1 < argc)
			third_type = !strcmp(argv[++i], "parallel") ?
				RTE_SCHED_TYPE_PARALLEL : RTE_SCHED_TYPE_ORDERED;
		else if (!strcmp(argv[i], "--work") && i + 1 < argc)
			work_us = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--duration") && i + 1 < argc)
			duration_ms = atoi(argv[++i]);
		else
			rte_exit(1, "unknown option %s\n", argv[i]);
	}
}

int main(int argc, char **argv)
{
	int ret = rte_eal_init(argc, argv);
	unsigned int lc;
	int nb_workers = 0;
	uintptr_t port = 0;

	if (ret < 0)
		rte_exit(1, "EAL init failed\n");
	setvbuf(stdout, NULL, _IOLBF, 0);
	parse_args(argc - ret, argv + ret);
	if (rte_eal_lcore_role(SVC_LCORE) != ROLE_SERVICE)
		rte_exit(1, "lcore %d must be a service lcore: use -l 0-3 -S 3\n", SVC_LCORE);
	if (rte_eth_dev_count_avail() < 1 || rte_event_dev_count() < 1)
		rte_exit(1, "need one ethdev and one eventdev (--vdev)\n");
	RTE_LCORE_FOREACH_WORKER(lc)      /* service lcores are not listed */
		nb_workers++;

	/* Services that exist at rte_eal_init() time (event_sw's scheduler:
	 * it is created when the vdev is probed) were already mapped and
	 * enabled by EAL's rte_service_start_with_defaults(). Adapter
	 * services are created later, so nobody maps those but you. */
	uint32_t sched_id;
	if (rte_event_dev_service_id_get(evdev, &sched_id) == 0)
		printf("after rte_eal_init: %s mapped to lcore %d: %d (rte_service_runstate_get=%d until the device starts)\n",
		       rte_service_get_name(sched_id), SVC_LCORE,
		       rte_service_map_lcore_get(sched_id, SVC_LCORE),
		       rte_service_runstate_get(sched_id));

	printf("pipeline: %d stages%s, %d workers, vector=%s\n", nb_stages,
	       nb_stages == 3 ? (third_type == RTE_SCHED_TYPE_ORDERED ?
				 " (stage 3 ORDERED)" : " (stage 3 PARALLEL)") : "",
	       nb_workers, use_vector ? "vector adapter" : rx_vector ?
	       "Rx adapter vectors" : "off");

	mbuf_pool = rte_pktmbuf_pool_create("mbufs", NB_MBUFS, 256, 0,
					    RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mbuf_pool == NULL)
		rte_exit(1, "mbuf pool\n");
	port_init();
	eventdev_init(nb_workers);
	adapters_init();

	uint32_t nports;
	rte_event_dev_attr_get(evdev, RTE_EVENT_DEV_ATTR_PORT_COUNT, &nports);
	printf("  event ports: %u (%d workers + adapters)\n", nports, nb_workers);

	/* Start order: devices and adapters first, services last, so no
	 * service ever polls a device that is not started. */
	if (rte_event_dev_start(evdev) < 0)
		rte_exit(1, "eventdev start\n");
	if (!use_vector && rte_event_eth_rx_adapter_start(RXA_ID))
		rte_exit(1, "rx adapter start\n");
	if (rte_event_eth_tx_adapter_start(TXA_ID))
		rte_exit(1, "tx adapter start\n");
	enable_services();                       /* only now may they run */
	ret = rte_service_lcore_start(SVC_LCORE);
	printf("  rte_service_lcore_start(%d) = %d%s\n", SVC_LCORE, ret,
	       ret == -EALREADY ? " (-EALREADY: EAL started it at init)" : "");
	RTE_LCORE_FOREACH_WORKER(lc)
		rte_eal_remote_launch(worker, (void *)port++, lc);

	/* Monitor: stop when everything received has been sent and nothing
	 * moved for 300 ms, or when the duration expires. */
	struct rte_event_eth_rx_adapter_stats rxs;
	struct rte_event_eth_tx_adapter_stats txs;
	uint64_t hz = rte_get_timer_hz(), t0 = rte_get_timer_cycles();
	uint64_t last_tx = UINT64_MAX, still = 0;

	uint64_t vec_rx = 0, vec_drop = 0;
	memset(&rxs, 0, sizeof(rxs));
	for (;;) {
		if (use_vector) {
			/* We are the "Rx adapter": poll for 100 ms. */
			uint64_t until = rte_get_timer_cycles() + hz / 10;
			while (rte_get_timer_cycles() < until) {
				struct rte_mbuf *pk[32];
				uint16_t nb = rte_eth_rx_burst(eth_port, 0, pk, 32);
				uint16_t done = 0;
				/* Bounded retry: a full vec_pool or an adapter
				 * error must not hang the main lcore. */
				for (int tries = 0; done < nb && tries < 1000; tries++) {
					int r = rte_event_vector_adapter_enqueue(vadapter,
						(uint64_t *)(pk + done), nb - done, 0);
					if (r > 0)
						done += r;
					else
						rte_pause();
				}
				if (done < nb) {        /* give up: free the rest */
					rte_pktmbuf_free_bulk(pk + done, nb - done);
					vec_drop += nb - done;
				}
				vec_rx += done;
			}
			rxs.rx_packets = vec_rx;
		} else {
			rte_delay_ms(100);
			rte_event_eth_rx_adapter_stats_get(RXA_ID, &rxs);
		}
		rte_event_eth_tx_adapter_stats_get(TXA_ID, &txs);
		uint64_t ms = (rte_get_timer_cycles() - t0) * 1000 / hz;
		if (txs.tx_packets == last_tx && rxs.rx_packets > 0 &&
		    txs.tx_packets + txs.tx_dropped >= rxs.rx_packets)
			still++;
		else
			still = 0;
		last_tx = txs.tx_packets;
		if (still >= 3 || ms >= duration_ms)
			break;
	}
	printf("ran %.0f ms\n", (rte_get_timer_cycles() - t0) * 1000.0 / hz);

	/* ---- statistics while everything is still configured ---- */
	if (use_vector) {
		struct rte_event_vector_adapter_stats vs;
		rte_event_vector_adapter_stats_get(vadapter, &vs);
		printf("Vector adapter: packets in=%" PRIu64 " vectorized=%" PRIu64
		       " vectors_flushed=%" PRIu64 " vectors_timedout=%" PRIu64
		       " alloc_failures=%" PRIu64 "\n", vec_rx, vs.vectorized,
		       vs.vectors_flushed, vs.vectors_timedout, vs.alloc_failures);
		if (vec_drop)
			printf("Vector adapter: gave up on %" PRIu64 " mbufs (freed)\n",
			       vec_drop);
	} else {
	rte_event_eth_rx_adapter_stats_get(RXA_ID, &rxs);
	rte_event_eth_tx_adapter_stats_get(TXA_ID, &txs);
	printf("Rx adapter: rx_packets=%" PRIu64 " rx_enq_count=%" PRIu64
	       " rx_enq_retry=%" PRIu64 " rx_dropped=%" PRIu64 " rx_poll_count=%" PRIu64 "\n",
	       rxs.rx_packets, rxs.rx_enq_count, rxs.rx_enq_retry, rxs.rx_dropped,
	       rxs.rx_poll_count);
	}
	printf("Tx adapter: tx_packets=%" PRIu64 " tx_dropped=%" PRIu64
	       " tx_retry=%" PRIu64 "\n", txs.tx_packets, txs.tx_dropped, txs.tx_retry);
	print_xstats();

	/* ---- drain: stop the SOURCE first and let the pipeline empty ----
	 * The Rx adapter keeps an internal buffer of events it could not
	 * enqueue yet (rx_packets - rx_enq_count). rte_event_eth_rx_adapter_free()
	 * frees that buffer WITHOUT freeing the mbufs in it, so stop the
	 * ethdev Rx queue, keep services and workers running, and wait until
	 * the adapter has pushed everything into the eventdev. */
	ret = rte_eth_dev_rx_queue_stop(eth_port, 0);
	printf("drain: rte_eth_dev_rx_queue_stop() = %d%s\n", ret,
	       ret == -ENOTSUP ? " (-ENOTSUP: this PMD cannot stop Rx alone)" : "");
	if (ret == 0 && !use_vector && !rx_vector) {
		/* (with Rx vectors rx_enq_count counts vectors, not mbufs) */
		uint64_t until = rte_get_timer_cycles() + hz / 2;
		do {
			rte_delay_ms(10);
			rte_event_eth_rx_adapter_stats_get(RXA_ID, &rxs);
		} while (rxs.rx_enq_count < rxs.rx_packets &&
			 rte_get_timer_cycles() < until);
		printf("drain: Rx adapter buffer now holds %" PRIu64 " events\n",
		       rxs.rx_packets - rxs.rx_enq_count);
	}
	rte_delay_ms(20);              /* let workers finish what is queued */

	/* ---- teardown in the safe order ---- */
	rte_atomic_store_explicit(&quit, 1, rte_memory_order_relaxed);
	rte_eal_mp_wait_lcore();                 /* workers quiesce their ports */
	/* Stopping the service lcore alone is refused while it is the only
	 * lcore running a service that is still enabled: */
	ret = rte_service_lcore_stop(SVC_LCORE);
	printf("rte_service_lcore_stop() with services still enabled = %d (%s)\n",
	       ret, ret == -EBUSY ? "-EBUSY" : "ok");
	/* Right order: disable each service, wait until it is not running,
	 * then stop the lcore. */
	for (int i = 0; i < nb_svc; i++) {
		rte_service_runstate_set(svc_ids[i], 0);
		while (rte_service_may_be_active(svc_ids[i]) == 1)
			rte_pause();
	}
	ret = rte_service_lcore_stop(SVC_LCORE);
	printf("rte_service_lcore_stop() after disabling the services = %d\n", ret);
	if (!use_vector) {
		rte_event_eth_rx_adapter_stop(RXA_ID);
		rte_event_eth_rx_adapter_stats_get(RXA_ID, &rxs);  /* final */
	}
	rte_event_eth_tx_adapter_stop(TXA_ID);
	rte_event_dev_stop(evdev);               /* -> stop_flush_cb per event */

	printf("per-stage work (packets / events) by worker lcore:\n");
	for (int s = 0; s < nb_stages; s++) {
		printf("  stage %d:", s + 1);
		RTE_LCORE_FOREACH_WORKER(lc)
			printf("  lcore%u %" PRIu64 "/%" PRIu64, lc, stage_pkts[s][lc],
			       stage_events[s][lc]);
		printf("\n");
	}
	printf("  idle polls:");
	RTE_LCORE_FOREACH_WORKER(lc)
		printf("  lcore%u %" PRIu64, lc, idle_polls[lc]);
	printf("\nper-flow packets seen by ATOMIC stage 1:");
	for (int f = 0; f < 8; f++)
		printf(" %" PRIu64, flow_pkts[f]);
	if (bad_events)
		printf("\nBROKEN events (no payload) received and released: %" PRIu64,
		       bad_events);
	printf("\nshutdown: quiesce flushed %" PRIu64 " events, stop-flush freed %"
	       PRIu64 " events\n", quiesce_flushed, stop_flushed);

	if (use_vector) {
		rte_event_vector_adapter_destroy(vadapter);
	} else {
		rte_event_eth_rx_adapter_queue_del(RXA_ID, eth_port, -1);
		rte_event_eth_rx_adapter_free(RXA_ID);
	}
	rte_event_eth_tx_adapter_queue_del(TXA_ID, eth_port, -1);
	rte_event_eth_tx_adapter_free(TXA_ID);
	rte_event_dev_close(evdev);
	rte_eth_dev_stop(eth_port);
	rte_eth_dev_close(eth_port);
	unsigned int avail = rte_mempool_avail_count(mbuf_pool);
	printf("mbuf pool: %u of %u mbufs back in the pool%s\n", avail, NB_MBUFS,
	       avail == NB_MBUFS ? " (no leak)" : " (LEAK!)");
	if (avail != NB_MBUFS && rx_vector)
		printf("  missing %u; broken vector events %" PRIu64 " x 16 mbufs = %" PRIu64
		       ": those vectors never reached a worker\n", NB_MBUFS - avail,
		       bad_events, bad_events * 16);
	else if (avail != NB_MBUFS && !use_vector)
		printf("  missing %u; still in the Rx adapter's buffer when it was freed: %"
		       PRIu64 " (rx_packets - rx_enq_count)\n", NB_MBUFS - avail,
		       rxs.rx_packets - rxs.rx_enq_count);
	rte_eal_cleanup();
	return 0;
}
