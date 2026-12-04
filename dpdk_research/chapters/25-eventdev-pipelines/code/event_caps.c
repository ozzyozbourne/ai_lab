/* SPDX-License-Identifier: BSD-3-Clause
 *
 * event_caps.c - "capabilities shape your app"
 *
 * For every event device found (event_sw0, event_skeleton0 in run.sh) this
 * program prints:
 *   1. the limits from rte_event_dev_info (queues, ports, flows, depths,
 *      events in flight, profiles per port),
 *   2. every RTE_EVENT_DEV_CAP_* bit, set or not, and the CODE CONSEQUENCE
 *      for your worker loop (run a service? call rte_event_maintain()?
 *      may you send explicit RELEASE? ...),
 *   3. the adapter capabilities toward every ethdev port (Rx and Tx
 *      adapters) plus the timer and vector adapter caps: they decide
 *      whether an adapter is "internal port" (hardware moves the events)
 *      or a software service that needs a service lcore,
 *   4. a few runtime probes on a configured and started device:
 *      link profiles, preschedule_modify and rte_event_maintain, so you
 *      see the real return codes instead of guessing.
 *
 * Run (see run.sh):
 *   ./event_caps -l 0 --no-pci --no-huge -m 128 --file-prefix=ch25-caps \
 *       --vdev=event_sw0 --vdev=event_skeleton0 --vdev=net_null0
 */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_eventdev.h>
#include <rte_event_eth_rx_adapter.h>
#include <rte_event_eth_tx_adapter.h>
#include <rte_event_timer_adapter.h>
#include <rte_event_vector_adapter.h>
#include <rte_service.h>

/* One row per capability bit: the name, and what your code must do
 * when the bit is set and when it is clear. */
struct cap_row {
	uint32_t bit;
	const char *name;
	const char *if_set;
	const char *if_clear;
};

static const struct cap_row caps[] = {
	{ RTE_EVENT_DEV_CAP_QUEUE_QOS, "QUEUE_QOS",
	  "queue priority/weight/affinity are honoured",
	  "queue priority is ignored" },
	{ RTE_EVENT_DEV_CAP_EVENT_QOS, "EVENT_QOS",
	  "per-event priority field is honoured",
	  "ev.priority is ignored" },
	{ RTE_EVENT_DEV_CAP_DISTRIBUTED_SCHED, "DISTRIBUTED_SCHED",
	  "scheduling happens inside enqueue/dequeue (or HW): no service",
	  "CENTRAL scheduler: map rte_event_dev_service_id_get() to a service lcore" },
	{ RTE_EVENT_DEV_CAP_QUEUE_ALL_TYPES, "QUEUE_ALL_TYPES",
	  "RTE_EVENT_QUEUE_CFG_ALL_TYPES allowed: sched_type per event",
	  "one sched type per queue: a stage needs its own queue" },
	{ RTE_EVENT_DEV_CAP_BURST_MODE, "BURST_MODE",
	  "dequeue/enqueue really move bursts",
	  "PMD moves 1 event per call: loop on enqueue return value" },
	{ RTE_EVENT_DEV_CAP_IMPLICIT_RELEASE_DISABLE, "IMPLICIT_RELEASE_DISABLE",
	  "may set RTE_EVENT_PORT_CFG_DISABLE_IMPL_REL: then MUST send RELEASE",
	  "next dequeue always releases the previous burst" },
	{ RTE_EVENT_DEV_CAP_NONSEQ_MODE, "NONSEQ_MODE",
	  "events may jump to any queue",
	  "events must go queue 0 -> 1 -> 2 ... in order" },
	{ RTE_EVENT_DEV_CAP_RUNTIME_PORT_LINK, "RUNTIME_PORT_LINK",
	  "rte_event_port_link/unlink while running",
	  "link only while stopped" },
	{ RTE_EVENT_DEV_CAP_MULTIPLE_QUEUE_PORT, "MULTIPLE_QUEUE_PORT",
	  "one port may be linked to many queues (stages)",
	  "one queue per port: one worker loop per stage" },
	{ RTE_EVENT_DEV_CAP_CARRY_FLOW_ID, "CARRY_FLOW_ID",
	  "flow_id survives enqueue -> dequeue",
	  "flow_id on dequeue is garbage: keep it in the mbuf" },
	{ RTE_EVENT_DEV_CAP_MAINTENANCE_FREE, "MAINTENANCE_FREE",
	  "rte_event_maintain() is a no-op (safe to call)",
	  "idle ports MUST call rte_event_maintain()" },
	{ RTE_EVENT_DEV_CAP_RUNTIME_QUEUE_ATTR, "RUNTIME_QUEUE_ATTR",
	  "rte_event_queue_attr_set() after start",
	  "queue attrs fixed at setup" },
	{ RTE_EVENT_DEV_CAP_PROFILE_LINK, "PROFILE_LINK",
	  "several link profiles per port + rte_event_port_profile_switch()",
	  "only profile 0; never call rte_event_port_profile_switch()" },
	{ RTE_EVENT_DEV_CAP_ATOMIC, "ATOMIC", "RTE_SCHED_TYPE_ATOMIC queues", "no atomic queues" },
	{ RTE_EVENT_DEV_CAP_ORDERED, "ORDERED", "RTE_SCHED_TYPE_ORDERED queues", "no ordered queues" },
	{ RTE_EVENT_DEV_CAP_PARALLEL, "PARALLEL", "RTE_SCHED_TYPE_PARALLEL queues", "no parallel queues" },
	{ RTE_EVENT_DEV_CAP_INDEPENDENT_ENQ, "INDEPENDENT_ENQ",
	  "RTE_EVENT_PORT_CFG_INDEPENDENT_ENQ: enqueue FWD/REL in any order",
	  "enqueue FORWARD/RELEASE in dequeue order" },
	{ RTE_EVENT_DEV_CAP_EVENT_PRESCHEDULE, "EVENT_PRESCHEDULE",
	  "dev_conf.preschedule_type = RTE_EVENT_PRESCHEDULE",
	  "preschedule_type must stay NONE" },
	{ RTE_EVENT_DEV_CAP_EVENT_PRESCHEDULE_ADAPTIVE, "EVENT_PRESCHEDULE_ADAPTIVE",
	  "RTE_EVENT_PRESCHEDULE_ADAPTIVE allowed", "no adaptive preschedule" },
	{ RTE_EVENT_DEV_CAP_PER_PORT_PRESCHEDULE, "PER_PORT_PRESCHEDULE",
	  "rte_event_port_preschedule_modify() per port",
	  "preschedule_modify() returns -ENOTSUP" },
	{ RTE_EVENT_DEV_CAP_PRESCHEDULE_EXPLICIT, "PRESCHEDULE_EXPLICIT",
	  "rte_event_port_preschedule() hint works",
	  "rte_event_port_preschedule() is silently ignored" },
};

static void print_limits(uint8_t dev, const struct rte_event_dev_info *info)
{
	printf("  driver=%s  socket=%d\n", info->driver_name,
	       rte_event_dev_socket_id(dev));
	printf("  max_event_queues=%u max_event_ports=%u max_event_port_links=%u\n",
	       info->max_event_queues, info->max_event_ports,
	       info->max_event_port_links);
	printf("  max_event_queue_flows=%" PRIu32 " max_num_events=%" PRId32
	       " (events in flight = credits)\n",
	       info->max_event_queue_flows, info->max_num_events);
	printf("  max dequeue depth=%u max enqueue depth=%" PRIu32
	       " queue prio levels=%u event prio levels=%u\n",
	       info->max_event_port_dequeue_depth,
	       info->max_event_port_enqueue_depth,
	       info->max_event_queue_priority_levels,
	       info->max_event_priority_levels);
	printf("  dequeue timeout ns: min=%" PRIu32 " max=%" PRIu32
	       "  max_profiles_per_port=%u\n",
	       info->min_dequeue_timeout_ns, info->max_dequeue_timeout_ns,
	       info->max_profiles_per_port);
}

static void print_caps(uint32_t cap)
{
	printf("  event_dev_cap = 0x%08" PRIx32 "\n", cap);
	for (unsigned int i = 0; i < RTE_DIM(caps); i++) {
		int set = !!(cap & caps[i].bit);
		printf("   [%c] %-27s -> %s\n", set ? 'x' : ' ', caps[i].name,
		       set ? caps[i].if_set : caps[i].if_clear);
	}
}

static void print_adapter_caps(uint8_t dev)
{
	uint16_t port;
	uint32_t c;

	RTE_ETH_FOREACH_DEV(port) {
		if (rte_event_eth_rx_adapter_caps_get(dev, port, &c) == 0)
			printf("  Rx adapter <- ethdev %u: caps=0x%" PRIx32 " %s%s%s%s\n",
			       port, c,
			       (c & RTE_EVENT_ETH_RX_ADAPTER_CAP_INTERNAL_PORT) ?
				 "INTERNAL_PORT (no service)" : "SW service (needs service lcore)",
			       (c & RTE_EVENT_ETH_RX_ADAPTER_CAP_MULTI_EVENTQ) ? " MULTI_EVENTQ" : "",
			       (c & RTE_EVENT_ETH_RX_ADAPTER_CAP_OVERRIDE_FLOW_ID) ? " OVERRIDE_FLOW_ID" : "",
			       (c & RTE_EVENT_ETH_RX_ADAPTER_CAP_EVENT_VECTOR) ? " EVENT_VECTOR" : "");
		if (rte_event_eth_tx_adapter_caps_get(dev, port, &c) == 0)
			printf("  Tx adapter -> ethdev %u: caps=0x%" PRIx32 " %s%s\n",
			       port, c,
			       (c & RTE_EVENT_ETH_TX_ADAPTER_CAP_INTERNAL_PORT) ?
				 "INTERNAL_PORT (use rte_event_eth_tx_adapter_enqueue)" :
				 "SW service (enqueue to the adapter's queue)",
			       (c & RTE_EVENT_ETH_TX_ADAPTER_CAP_EVENT_VECTOR) ? " EVENT_VECTOR" : "");
	}
	if (rte_event_timer_adapter_caps_get(dev, &c) == 0)
		printf("  Timer adapter: caps=0x%" PRIx32 " %s%s\n", c,
		       (c & RTE_EVENT_TIMER_ADAPTER_CAP_INTERNAL_PORT) ?
			 "INTERNAL_PORT" : "SW service",
		       (c & RTE_EVENT_TIMER_ADAPTER_CAP_PERIODIC) ? " PERIODIC" : "");
	if (rte_event_vector_adapter_caps_get(dev, &c) == 0)
		printf("  Vector adapter: caps=0x%" PRIx32 "%s\n", c,
		       (c & RTE_EVENT_VECTOR_ADAPTER_CAP_SOV_EOV) ? " SOV_EOV" : "");
}

/* Configure the smallest legal device (1 queue, 1 port), start it, and
 * poke the optional runtime APIs to show the REAL return codes. */
static void runtime_probes(uint8_t dev, const struct rte_event_dev_info *info)
{
	struct rte_event_dev_config cfg = {
		.nb_event_queues = 1,
		.nb_event_ports = 1,
		.nb_events_limit = info->max_num_events < 0 ? -1 :
				   RTE_MIN(info->max_num_events, 1024),
		.nb_event_queue_flows = RTE_MIN(info->max_event_queue_flows, 1024u),
		.nb_event_port_dequeue_depth = info->max_event_port_dequeue_depth,
		.nb_event_port_enqueue_depth = info->max_event_port_enqueue_depth,
		.dequeue_timeout_ns = info->min_dequeue_timeout_ns,
	};
	struct rte_event_queue_conf qc;
	struct rte_event_port_conf pc;
	uint8_t q = 0;
	uint32_t sid;
	int ret;

	if (rte_event_dev_configure(dev, &cfg) < 0) {
		printf("  configure failed\n");
		return;
	}
	rte_event_queue_default_conf_get(dev, 0, &qc);
	qc.nb_atomic_flows = cfg.nb_event_queue_flows;
	qc.nb_atomic_order_sequences = cfg.nb_event_queue_flows;
	if (rte_event_queue_setup(dev, 0, &qc) < 0) {
		printf("  queue 0 setup failed\n");
		return;
	}
	rte_event_port_default_conf_get(dev, 0, &pc);
	printf("  default port conf: new_event_threshold=%" PRId32
	       " dequeue_depth=%u enqueue_depth=%u\n",
	       pc.new_event_threshold, pc.dequeue_depth, pc.enqueue_depth);
	/* Ask for explicit release only if the device allows it. */
	if (info->event_dev_cap & RTE_EVENT_DEV_CAP_IMPLICIT_RELEASE_DISABLE)
		pc.event_port_cfg |= RTE_EVENT_PORT_CFG_DISABLE_IMPL_REL;
	ret = rte_event_port_setup(dev, 0, &pc);
	printf("  port_setup(DISABLE_IMPL_REL=%d) = %d\n",
	       !!(pc.event_port_cfg & RTE_EVENT_PORT_CFG_DISABLE_IMPL_REL), ret);
	if (ret == -EINVAL && pc.new_event_threshold > cfg.nb_events_limit) {
		/* Classic trap: the driver's DEFAULT port conf does not fit
		 * the nb_events_limit WE chose. Clamp and retry. */
		pc.new_event_threshold = cfg.nb_events_limit;
		ret = rte_event_port_setup(dev, 0, &pc);
		printf("  port_setup(new_event_threshold clamped to %" PRId32 ") = %d\n",
		       pc.new_event_threshold, ret);
	}

	/* Profile 0 is the normal link set; profile 1 needs PROFILE_LINK. */
	ret = rte_event_port_profile_links_set(dev, 0, &q, NULL, 1, 0);
	printf("  profile_links_set(profile 0) = %d (links made)\n", ret);
	ret = rte_event_port_profile_links_set(dev, 0, &q, NULL, 1, 1);
	printf("  profile_links_set(profile 1) = %d%s\n", ret,
	       ret < 0 ? " (EINVAL: max_profiles_per_port is 1)" : "");

	/* A centralized scheduler is a service. event_sw refuses to start
	 * unless that service is allowed to run: first try without. */
	if (rte_event_dev_service_id_get(dev, &sid) == 0) {
		printf("  scheduler service id=%" PRIu32 " name=%s\n", sid,
		       rte_service_get_name(sid));
		ret = rte_event_dev_start(dev);
		printf("  dev_start (service not enabled) = %d (%s)\n", ret,
		       rte_strerror(-ret));
		/* This probe never schedules anything, so we do not map the
		 * service to an lcore; we only switch it on and turn off the
		 * "must be mapped" check. A real app maps it (see
		 * event_pipeline.c) or runs it by hand (event_sw_atomic.c). */
		rte_service_runstate_set(sid, 1);
		rte_service_set_runstate_mapped_check(sid, 0);
	} else {
		printf("  no scheduler service id (driver exposes none)\n");
	}
	ret = rte_event_dev_start(dev);
	printf("  dev_start = %d\n", ret);
	if (ret < 0)
		return;

	/* Fast-path calls: only legal on a started device. */
	ret = rte_event_maintain(dev, 0, 0);
	printf("  rte_event_maintain() = %d\n", ret);
	ret = rte_event_port_preschedule_modify(dev, 0, RTE_EVENT_PRESCHEDULE);
	printf("  rte_event_port_preschedule_modify(PRESCHEDULE) = %d (%s)\n",
	       ret, ret == -ENOTSUP ? "-ENOTSUP" : rte_strerror(-ret));
	/* rte_event_port_preschedule() returns void: on a device without
	 * PRESCHEDULE_EXPLICIT it is a silent no-op. */
	rte_event_port_preschedule(dev, 0, RTE_EVENT_PRESCHEDULE);
	printf("  rte_event_port_preschedule() returned (void, hint only)\n");
	/* rte_event_port_profile_switch() calls the driver op directly:
	 * on a driver without PROFILE_LINK that op is NULL, so we only
	 * call it when the capability is advertised. */
	if (info->event_dev_cap & RTE_EVENT_DEV_CAP_PROFILE_LINK)
		printf("  profile_switch(0) = %d\n",
		       rte_event_port_profile_switch(dev, 0, 0));
	else
		printf("  profile_switch() skipped: PROFILE_LINK not advertised\n");

	rte_event_dev_stop(dev);
	rte_event_dev_close(dev);
	if (rte_event_dev_service_id_get(dev, &sid) == 0)
		rte_service_runstate_set(sid, 0);
}

int main(int argc, char **argv)
{
	struct rte_event_dev_info info;
	uint8_t ndev, dev;

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	setvbuf(stdout, NULL, _IOLBF, 0); /* keep stdout and EAL logs in order */

	printf("sizeof(struct rte_event)=%zu sizeof(struct rte_event_vector)=%zu\n",
	       sizeof(struct rte_event), sizeof(struct rte_event_vector));
	ndev = rte_event_dev_count();
	printf("event devices: %u, ethdev ports: %u\n", ndev,
	       rte_eth_dev_count_avail());

	for (dev = 0; dev < ndev; dev++) {
		if (rte_event_dev_info_get(dev, &info) < 0)
			continue;
		printf("\n=== eventdev %u (%s) ===\n", dev, info.dev ?
		       rte_dev_name(info.dev) : "?");
		print_limits(dev, &info);
		print_caps(info.event_dev_cap);
		printf("  -- adapters --\n");
		print_adapter_caps(dev);
		printf("  -- runtime probes --\n");
		runtime_probes(dev, &info);
	}
	rte_eal_cleanup();
	return 0;
}
