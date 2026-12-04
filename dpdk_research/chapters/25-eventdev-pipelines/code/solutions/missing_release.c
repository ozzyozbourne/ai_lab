/* SPDX-License-Identifier: BSD-3-Clause
 *
 * solutions/missing_release.c - Exercise 2: "forget a RELEASE" and watch
 * the pipeline stall.
 *
 * One lcore does everything, so the run is deterministic:
 *   - producer port 0 enqueues NEW events alternating flow 7 and flow 3
 *     into ATOMIC queue 0,
 *   - port 1 (worker A) is linked FIRST, so the scheduler pins flow 7 to it,
 *   - port 2 (worker B) is linked a moment later (runtime link) and
 *     releases everything it gets,
 *   - the main lcore runs the event_sw scheduler service by hand.
 *
 * Worker A is configured three ways (argument after --):
 *   implicit : default port: the next dequeue releases the previous burst
 *   release  : RTE_EVENT_PORT_CFG_DISABLE_IMPL_REL + explicit RELEASE
 *   forget   : RTE_EVENT_PORT_CFG_DISABLE_IMPL_REL and NO release (the bug)
 *
 * nb_events_limit is only 256, so leaked credits show up fast.
 *
 * Run: ./solutions/missing_release -l 0 --no-pci --no-huge -m 128 \
 *          --file-prefix=ch25-rel --vdev=event_sw0 -- forget
 */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_eventdev.h>
#include <rte_service.h>

#define LIMIT   256     /* nb_events_limit: total credits */
#define ITERS   2000
static const uint8_t dev = 0;

static uint64_t xs(const char *name)
{
	return rte_event_dev_xstats_by_name_get(dev, name, NULL);
}

int main(int argc, char **argv)
{
	int ret = rte_eal_init(argc, argv);
	const char *mode;
	struct rte_event_dev_info info;
	struct rte_event_port_conf pc;
	uint32_t sid;
	uint8_t q = 0;
	uint64_t got[3][8] = { { 0 } };   /* [port][flow] */
	uint64_t new_ok = 0, new_fail = 0;

	if (ret < 0)
		rte_exit(1, "EAL init failed\n");
	setvbuf(stdout, NULL, _IOLBF, 0);
	argc -= ret;
	argv += ret;
	mode = argc > 1 ? argv[1] : "forget";

	rte_event_dev_info_get(dev, &info);
	struct rte_event_dev_config cfg = {
		.nb_event_queues = 1, .nb_event_ports = 3,
		.nb_events_limit = LIMIT, .nb_event_queue_flows = 64,
		.nb_event_port_dequeue_depth = 8, .nb_event_port_enqueue_depth = 8,
	};
	if (rte_event_dev_configure(dev, &cfg))
		rte_exit(1, "configure\n");
	struct rte_event_queue_conf qc = {
		.schedule_type = RTE_SCHED_TYPE_ATOMIC,
		.priority = RTE_EVENT_DEV_PRIORITY_NORMAL,
		.nb_atomic_flows = 64, .nb_atomic_order_sequences = 64,
	};
	if (rte_event_queue_setup(dev, 0, &qc))
		rte_exit(1, "queue setup\n");

	rte_event_port_default_conf_get(dev, 0, &pc);
	pc.new_event_threshold = LIMIT;
	pc.dequeue_depth = 8;
	pc.enqueue_depth = 8;
	if (rte_event_port_setup(dev, 0, &pc) ||        /* producer */
	    rte_event_port_setup(dev, 2, &pc))          /* worker B */
		rte_exit(1, "port setup\n");
	if (strcmp(mode, "implicit") != 0)
		pc.event_port_cfg |= RTE_EVENT_PORT_CFG_DISABLE_IMPL_REL;
	if (rte_event_port_setup(dev, 1, &pc))          /* worker A */
		rte_exit(1, "port 1 setup\n");
	if (rte_event_port_link(dev, 1, &q, NULL, 1) != 1) /* A first ... */
		rte_exit(1, "link port 1\n");

	if (rte_event_dev_service_id_get(dev, &sid))
		rte_exit(1, "no scheduler service\n");
	rte_service_runstate_set(sid, 1);
	rte_service_set_runstate_mapped_check(sid, 0);
	if (rte_event_dev_start(dev))
		rte_exit(1, "start\n");

	printf("mode=%s: worker A %s\n", mode,
	       !strcmp(mode, "implicit") ? "uses implicit release" :
	       !strcmp(mode, "release") ? "has implicit release OFF and sends RELEASE" :
	       "has implicit release OFF and FORGETS to release");

	for (int it = 0; it < ITERS; it++) {
		struct rte_event ev[8];
		uint16_t n;

		/* producer: one NEW event per iteration, flows 7,3,7,3... */
		struct rte_event e = {
			.op = RTE_EVENT_OP_NEW, .queue_id = 0,
			.sched_type = RTE_SCHED_TYPE_ATOMIC,
			.event_type = RTE_EVENT_TYPE_CPU,
			.flow_id = (it & 1) ? 3 : 7, .u64 = it,
		};
		if (rte_event_enqueue_new_burst(dev, 0, &e, 1) == 1)
			new_ok++;
		else
			new_fail++;     /* no credit left: back-pressure */

		rte_service_run_iter_on_app_lcore(sid, 0);
		if (it == 4 &&  /* ... and B a little later (runtime link) */
		    rte_event_port_link(dev, 2, &q, NULL, 1) != 1)
			rte_exit(1, "link port 2\n");

		/* worker A */
		n = rte_event_dequeue_burst(dev, 1, ev, 8, 0);
		for (uint16_t i = 0; i < n; i++)
			got[1][ev[i].flow_id & 7]++;
		if (n && !strcmp(mode, "release")) {
			for (uint16_t i = 0; i < n; i++)
				ev[i].op = RTE_EVENT_OP_RELEASE;
			rte_event_enqueue_burst(dev, 1, ev, n);
		}
		/* "forget": nothing. "implicit": next dequeue releases. */

		/* worker B: always releases */
		n = rte_event_dequeue_burst(dev, 2, ev, 8, 0);
		for (uint16_t i = 0; i < n; i++) {
			got[2][ev[i].flow_id & 7]++;
			ev[i].op = RTE_EVENT_OP_RELEASE;
		}
		if (n)
			rte_event_enqueue_burst(dev, 2, ev, n);

		if (it == 99 || it == ITERS - 1)
			printf("  iter %4d: A got flow7=%" PRIu64 " flow3=%" PRIu64
			       " | B got flow7=%" PRIu64 " flow3=%" PRIu64
			       " | NEW ok=%" PRIu64 " refused=%" PRIu64
			       " | qid_0_inflight=%" PRIu64 " port_1_inflight=%" PRIu64 "\n",
			       it, got[1][7], got[1][3], got[2][7], got[2][3],
			       new_ok, new_fail, xs("qid_0_inflight"),
			       xs("port_1_inflight"));
	}
	printf("  pinned flows: port1=%" PRIu64 " port2=%" PRIu64 "\n",
	       xs("qid_0_port_1_pinned_flows"), xs("qid_0_port_2_pinned_flows"));

	rte_event_dev_stop(dev);
	rte_event_dev_close(dev);
	rte_eal_cleanup();
	return 0;
}
