/* SPDX-License-Identifier: BSD-3-Clause
 *
 * event_sw_atomic.c - ATOMIC vs ORDERED vs PARALLEL on the event_sw
 * software scheduler, measured.
 *
 *   producer (port 0) --NEW--> queue Q [type under test]
 *        --> worker ports 1..N (random 0..3 us of "work" per event)
 *        --FORWARD--> queue 3 [ATOMIC] --> sink port N+1 (checks order)
 *
 * The device is configured ONCE with one queue per type:
 *   queue 0 = ATOMIC, queue 1 = ORDERED, queue 2 = PARALLEL, queue 3 = sink
 * and every worker port is linked to queues 0, 1 and 2 (event_sw has
 * MULTIPLE_QUEUE_PORT). A test just picks which queue the producer feeds.
 * One configuration, three queues: simpler than reconfiguring per test.
 *
 * The main lcore is the producer AND drives the event_sw scheduler
 * service by hand (rte_service_run_iter_on_app_lcore) AND drains the sink.
 * The worker lcores only dequeue, "work", and forward.
 *
 * Each type is run REPS times with NB_EVENTS events over NB_FLOWS flows.
 * We print the flow->worker matrix of the first repetition and the
 * median (min..max) of:
 *   - collisions : times two workers were inside the SAME flow at once
 *   - migrations : times a flow's next event went to a different worker
 *                  (the first placement of each flow is not counted)
 *   - reordered  : events that reached the sink out of per-flow order
 *   - time       : wall time for the run, in ms
 *
 * Run:  ./event_sw_atomic -l 0-2 --no-pci --no-huge -m 128 \
 *           --file-prefix=ch25-ev --vdev=event_sw0 [-- atomic|ordered|parallel]
 *       (no argument = all three types)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_lcore.h>
#include <rte_eventdev.h>
#include <rte_service.h>
#include <rte_cycles.h>
#include <rte_random.h>
#include <rte_stdatomic.h>

#define NB_FLOWS  8
#define NB_EVENTS 20000
#define MAXW      4
#define REPS      5
#define BURST     16
#define SINK_Q    3

static const uint8_t dev = 0;
static uint32_t sched_sid;              /* event_sw scheduler service id */
static int nw;                          /* number of workers */

/* --- per-run state (reset before each run) --- */
static RTE_ATOMIC(int) done;
static uint64_t matrix[NB_FLOWS][MAXW];         /* flow x worker counts */
static RTE_ATOMIC(uint8_t) in_flow[NB_FLOWS];   /* 1 while a worker is inside */
static RTE_ATOMIC(int) last_worker[NB_FLOWS];   /* who handled it last */
static RTE_ATOMIC(uint64_t) collisions, migrations;
static uint64_t sink_count, sink_reordered;
static uint32_t sink_last[NB_FLOWS];

struct result { double ms; uint64_t coll, migr, reord; };

/* Worker: dequeue from whichever of Q0..Q2 the test feeds, do variable
 * "work", FORWARD to the ATOMIC sink queue 3 (SINK_Q).
 * Implicit release is ON (the default): the next dequeue releases the
 * atomic/ordered context of the events we forwarded. */
static int worker(void *arg)
{
	const uint8_t port = (uint8_t)(uintptr_t)arg;   /* 1..nw */
	const int w = port - 1;
	struct rte_event ev[BURST];

	while (!rte_atomic_load_explicit(&done, rte_memory_order_relaxed)) {
		uint16_t n = rte_event_dequeue_burst(dev, port, ev, BURST, 0);

		for (uint16_t i = 0; i < n; i++) {
			uint32_t f = ev[i].flow_id % NB_FLOWS;

			/* Is another worker inside this flow right now? */
			if (rte_atomic_exchange_explicit(&in_flow[f], 1,
					rte_memory_order_acquire))
				rte_atomic_fetch_add_explicit(&collisions, 1,
					rte_memory_order_relaxed);
			/* -1 = first event of this flow in this run: that is
			 * the initial placement, not a migration. */
			int prev = rte_atomic_exchange_explicit(&last_worker[f], w,
					rte_memory_order_relaxed);
			if (prev != -1 && prev != w)
				rte_atomic_fetch_add_explicit(&migrations, 1,
					rte_memory_order_relaxed);
			matrix[f][w]++;
			rte_delay_us(rte_rand() % 4);   /* 0..3 us of "work" */
			rte_atomic_store_explicit(&in_flow[f], 0,
					rte_memory_order_release);

			/* Stage 2: forward the SAME event to the sink queue. */
			ev[i].op = RTE_EVENT_OP_FORWARD;
			ev[i].queue_id = SINK_Q;
			ev[i].sched_type = RTE_SCHED_TYPE_ATOMIC;
		}
		uint16_t s = 0;
		while (s < n)   /* never drop a forwarded event */
			s += rte_event_enqueue_burst(dev, port, ev + s, n - s);
	}
	return 0;
}

/* Sink: check per-flow sequence numbers, then RELEASE each event so the
 * credit goes back to the device (the event leaves the pipeline here). */
static void drain(uint8_t sink)
{
	struct rte_event ev[32];
	uint16_t n = rte_event_dequeue_burst(dev, sink, ev, 32, 0);

	for (uint16_t i = 0; i < n; i++) {
		uint32_t f = ev[i].flow_id % NB_FLOWS;
		uint32_t seq = (uint32_t)ev[i].u64;

		if (sink_count && seq < sink_last[f])
			sink_reordered++;
		if (seq > sink_last[f])
			sink_last[f] = seq;
		sink_count++;
		ev[i].op = RTE_EVENT_OP_RELEASE;
	}
	/* RELEASE must not be lost: a lost RELEASE leaks a credit (and the
	 * ATOMIC flow lock). event_sw accepts it unless the port ring is full,
	 * so retry the remainder. */
	for (uint16_t s = 0; s < n; )
		s += rte_event_enqueue_burst(dev, sink, ev + s, n - s);
}

static void setup(void)
{
	struct rte_event_dev_info info;
	struct rte_event_dev_config cfg;
	struct rte_event_queue_conf qc = {
		.priority = RTE_EVENT_DEV_PRIORITY_NORMAL,
		.nb_atomic_flows = 1024,
		.nb_atomic_order_sequences = 1024,
	};
	const uint8_t types[4] = { RTE_SCHED_TYPE_ATOMIC, RTE_SCHED_TYPE_ORDERED,
				   RTE_SCHED_TYPE_PARALLEL, RTE_SCHED_TYPE_ATOMIC };
	const uint8_t work_q[3] = { 0, 1, 2 }, sink_q = SINK_Q;
	struct rte_event_port_conf pc;

	if (rte_event_dev_info_get(dev, &info))
		rte_exit(1, "event_dev_info_get failed\n");
	cfg = (struct rte_event_dev_config){
		.nb_event_queues = 4,
		.nb_event_ports = nw + 2,          /* producer + workers + sink */
		.nb_events_limit = 4096,           /* credits in flight */
		.nb_event_queue_flows = 1024,
		.nb_event_port_dequeue_depth = BURST,
		.nb_event_port_enqueue_depth = BURST,
		.dequeue_timeout_ns = info.min_dequeue_timeout_ns,
	};
	if (rte_event_dev_configure(dev, &cfg))
		rte_exit(1, "configure\n");
	for (uint8_t q = 0; q < 4; q++) {
		qc.schedule_type = types[q];
		if (rte_event_queue_setup(dev, q, &qc))
			rte_exit(1, "queue %u\n", q);
	}

	rte_event_port_default_conf_get(dev, 0, &pc);
	for (int p = 0; p <= nw + 1; p++)
		if (rte_event_port_setup(dev, p, &pc))
			rte_exit(1, "port %d\n", p);
	/* port 0 = producer: linked to nothing (it only enqueues NEW). */
	for (int p = 1; p <= nw; p++)
		if (rte_event_port_link(dev, p, work_q, NULL, 3) != 3)
			rte_exit(1, "link %d\n", p);
	if (rte_event_port_link(dev, nw + 1, &sink_q, NULL, 1) != 1)
		rte_exit(1, "link sink\n");
	if (rte_event_dev_start(dev))
		rte_exit(1, "start\n");
}

static struct result run_once(uint8_t qid, uint8_t sched)
{
	struct result r;
	const uint8_t sink = nw + 1;
	unsigned int lc;
	uintptr_t port = 1;

	memset(matrix, 0, sizeof(matrix));
	memset(sink_last, 0, sizeof(sink_last));
	for (int f = 0; f < NB_FLOWS; f++) {
		in_flow[f] = 0;
		last_worker[f] = -1;
	}
	collisions = migrations = 0;
	sink_count = sink_reordered = 0;
	done = 0;

	RTE_LCORE_FOREACH_WORKER(lc)
		rte_eal_remote_launch(worker, (void *)port++, lc);

	uint64_t t0 = rte_rdtsc();
	for (uint32_t i = 0; i < NB_EVENTS; ) {
		struct rte_event ev = {
			.op = RTE_EVENT_OP_NEW,     /* consumes one credit */
			.queue_id = qid,
			.sched_type = sched,        /* must match the queue */
			.flow_id = i % NB_FLOWS,
			.event_type = RTE_EVENT_TYPE_CPU,
			.u64 = i,                   /* sequence number */
		};
		if (rte_event_enqueue_burst(dev, 0, &ev, 1) == 1)
			i++;
		rte_service_run_iter_on_app_lcore(sched_sid, 0); /* schedule */
		drain(sink);
	}
	while (sink_count < NB_EVENTS &&
	       rte_rdtsc() - t0 < 5 * rte_get_tsc_hz()) {
		rte_service_run_iter_on_app_lcore(sched_sid, 0);
		drain(sink);
	}
	r.ms = (rte_rdtsc() - t0) * 1000.0 / rte_get_tsc_hz();
	rte_atomic_store_explicit(&done, 1, rte_memory_order_relaxed);
	rte_eal_mp_wait_lcore();
	r.coll = collisions;
	r.migr = migrations;
	r.reord = sink_reordered;
	if (sink_count != NB_EVENTS)
		printf("WARNING: sink got %" PRIu64 " of %d events\n",
		       sink_count, NB_EVENTS);
	return r;
}

static int cmp_d(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

/* print "median (min..max)" of REPS values */
static void stat(const char *label, double *v, int prec)
{
	qsort(v, REPS, sizeof(*v), cmp_d);
	printf("  %-11s median %8.*f  (min %.*f .. max %.*f)\n", label,
	       prec, v[REPS / 2], prec, v[0], prec, v[REPS - 1]);
}

static void test_type(uint8_t qid, uint8_t sched, const char *name)
{
	double ms[REPS], coll[REPS], migr[REPS], reord[REPS];

	for (int k = 0; k < REPS; k++) {
		struct result r = run_once(qid, sched);

		ms[k] = r.ms;
		coll[k] = r.coll;
		migr[k] = r.migr;
		reord[k] = r.reord;
		if (k == 0) {   /* matrix of the first repetition */
			printf("\n=== queue %u = %s, %d workers, %d events, %d flows ===\n",
			       qid, name, nw, NB_EVENTS, NB_FLOWS);
			printf("flow ");
			for (int w = 0; w < nw; w++)
				printf("  worker%d", w);
			printf("\n");
			for (int f = 0; f < NB_FLOWS; f++) {
				printf("f%-4d", f);
				for (int w = 0; w < nw; w++)
					printf(" %8" PRIu64, matrix[f][w]);
				printf("\n");
			}
		}
	}
	printf("%s over %d runs:\n", name, REPS);
	stat("collisions", coll, 0);
	stat("migrations", migr, 0);
	stat("reordered", reord, 0);
	stat("time ms", ms, 1);
}

int main(int argc, char **argv)
{
	int r = rte_eal_init(argc, argv);

	if (r < 0)
		rte_exit(1, "EAL init failed\n");
	setvbuf(stdout, NULL, _IOLBF, 0);
	argc -= r;
	argv += r;
	nw = rte_lcore_count() - 1;
	if (nw < 1 || nw > MAXW)
		rte_exit(1, "need 2..5 lcores (-l 0-2 = 2 workers)\n");
	if (rte_event_dev_count() == 0)
		rte_exit(1, "no event device: add --vdev=event_sw0\n");

	/* event_sw is a CENTRALIZED scheduler (no DISTRIBUTED_SCHED cap):
	 * somebody must run its service. Here: the main lcore, by hand. */
	if (rte_event_dev_service_id_get(dev, &sched_sid))
		rte_exit(1, "device has no scheduler service\n");
	rte_service_runstate_set(sched_sid, 1);
	rte_service_set_runstate_mapped_check(sched_sid, 0);

	setup();
	const char *only = argc > 1 ? argv[1] : NULL;
	if (!only || !strcmp(only, "atomic"))
		test_type(0, RTE_SCHED_TYPE_ATOMIC, "ATOMIC");
	if (!only || !strcmp(only, "ordered"))
		test_type(1, RTE_SCHED_TYPE_ORDERED, "ORDERED");
	if (!only || !strcmp(only, "parallel"))
		test_type(2, RTE_SCHED_TYPE_PARALLEL, "PARALLEL");

	/* A few event_sw xstats: how hard did the scheduler work? */
	const char *names[] = { "dev_rx", "dev_tx", "dev_drop", "dev_sched_calls",
				"dev_sched_no_iq_enq", "dev_sched_no_cq_enq" };
	printf("\nevent_sw xstats after all runs:\n");
	for (unsigned int i = 0; i < RTE_DIM(names); i++)
		printf("  %-20s %" PRIu64 "\n", names[i],
		       rte_event_dev_xstats_by_name_get(dev, names[i], NULL));

	/* Each worker lcore owned one port: quiesce them before stop. */
	for (int p = 1; p <= nw; p++)
		rte_event_port_quiesce(dev, p, NULL, NULL);
	rte_event_dev_stop(dev);
	rte_event_dev_close(dev);
	rte_eal_cleanup();
	return 0;
}
