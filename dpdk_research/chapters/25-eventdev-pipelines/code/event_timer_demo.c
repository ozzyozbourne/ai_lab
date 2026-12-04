/* SPDX-License-Identifier: BSD-3-Clause
 *
 * event_timer_demo.c - timers that expire as EVENTS, delivered through the
 * dispatcher library.
 *
 *   lcore 0 (main)    : arms / cancels timers, injects two CPU events
 *                       through its OWN event port 1 (producer only, no
 *                       links): ports are not thread safe, so the main
 *                       lcore must not touch the dispatcher's port 0
 *   lcore 1 (worker)  : runs the DISPATCHER service, which dequeues from
 *                       event port 0 and calls the handler whose match
 *                       callback accepts the event (timer vs CPU)
 *   lcore 2 (-S 2)    : service lcore running event_sw's scheduler and
 *                       both timer adapters' services (explicit mapping)
 *
 * Two timer adapters, both with a 10 ms tick:
 *   adapter 0 one-shot : timers at 50, 100, 150 ms; the 100 ms one is
 *                        cancelled before it fires
 *   adapter 1 periodic : one timer with a 30 ms period, cancelled by the
 *                        main lcore after it fired 5 times
 *
 * Run: ./event_timer_demo -l 0-2 -S 2 --no-pci --no-huge -m 128 \
 *          --file-prefix=ch25-tim --vdev=event_sw0
 */
#include <stdio.h>
#include <inttypes.h>
#include <string.h>

#include <rte_eal.h>
#include <rte_lcore.h>
#include <rte_cycles.h>
#include <rte_eventdev.h>
#include <rte_event_timer_adapter.h>
#include <rte_dispatcher.h>
#include <rte_service.h>
#include <rte_stdatomic.h>

#define TICK_NS   UINT64_C(10000000)          /* 10 ms */
#define DISP_LCORE 1
#define SVC_LCORE  2
#define DISP_PORT  0                          /* dequeued by lcore 1 */
#define INJ_PORT   1                          /* main lcore's producer port */

static const uint8_t dev = 0;
static uint64_t t0, hz;
static RTE_ATOMIC(int) stop;
static RTE_ATOMIC(uint32_t) periodic_fires, oneshot_fires, cpu_events;

static double now_ms(void)
{
	return (rte_get_timer_cycles() - t0) * 1000.0 / hz;
}

/* ---- dispatcher handlers: match + process, one pair per "module" ---- */
static bool match_timer(const struct rte_event *ev, void *cb_data)
{
	RTE_SET_USED(cb_data);
	return ev->event_type == RTE_EVENT_TYPE_TIMER;
}

static void process_timer(uint8_t dev_id, uint8_t port_id,
			  struct rte_event *evs, uint16_t n, void *cb_data)
{
	RTE_SET_USED(dev_id); RTE_SET_USED(port_id); RTE_SET_USED(cb_data);
	for (uint16_t i = 0; i < n; i++) {
		struct rte_event_timer *tim = evs[i].event_ptr;
		/* sub_event_type was set at arm time: 0 one-shot, 1 periodic */
		if (evs[i].sub_event_type == 1) {
			uint32_t k = rte_atomic_fetch_add_explicit(&periodic_fires, 1,
					rte_memory_order_relaxed) + 1;
			printf("  [timer]  periodic tick #%u   at %6.1f ms\n", k, now_ms());
		} else {
			rte_atomic_fetch_add_explicit(&oneshot_fires, 1,
					rte_memory_order_relaxed);
			printf("  [timer]  one-shot %3" PRIu64 " ms fired at %6.1f ms\n",
			       tim->timeout_ticks * TICK_NS / 1000000, now_ms());
		}
	}
}

static bool match_cpu(const struct rte_event *ev, void *cb_data)
{
	RTE_SET_USED(cb_data);
	return ev->event_type == RTE_EVENT_TYPE_CPU;
}

static void process_cpu(uint8_t dev_id, uint8_t port_id,
			struct rte_event *evs, uint16_t n, void *cb_data)
{
	RTE_SET_USED(dev_id); RTE_SET_USED(port_id);
	for (uint16_t i = 0; i < n; i++) {
		rte_atomic_fetch_add_explicit(&cpu_events, 1, rte_memory_order_relaxed);
		printf("  [%s] CPU event u64=%" PRIu64 " at %6.1f ms\n",
		       (const char *)cb_data, evs[i].u64, now_ms());
	}
}

/* Worker lcore 1: run the dispatcher's service function by hand. */
static int dispatcher_loop(void *arg)
{
	uint32_t sid = (uint32_t)(uintptr_t)arg;

	while (!rte_atomic_load_explicit(&stop, rte_memory_order_relaxed))
		rte_service_run_iter_on_app_lcore(sid, 0);
	return 0;
}

static uint32_t svc_ids[3];
static int nb_svc;

static void map_service(uint32_t sid, const char *what)
{
	svc_ids[nb_svc++] = sid;
	/* The step that is easy to forget: map + enable, else nothing runs
	 * and nothing reports an error. */
	int ret = rte_service_map_lcore_set(sid, SVC_LCORE, 1);
	if (ret)
		rte_exit(1, "map %s service to lcore %d: %s\n", what,
			 SVC_LCORE, rte_strerror(-ret));
	/* runstate is switched on later, after the devices are started.
	 * The timer adapter only turns on its component runstate in
	 * rte_event_timer_adapter_start(), but enabling services last is
	 * the simple rule that is always safe. */
	printf("%-9s service %-20s id=%u -> lcore %d\n", what,
	       rte_service_get_name(sid), sid, SVC_LCORE);
}

static struct rte_event_timer_adapter *make_adapter(uint16_t id, uint64_t flags)
{
	struct rte_event_timer_adapter_conf tc = {
		.event_dev_id = dev,
		.timer_adapter_id = id,
		.socket_id = rte_socket_id(),
		.clk_src = RTE_EVENT_TIMER_ADAPTER_CPU_CLK,
		.timer_tick_ns = TICK_NS,
		.max_tmo_ns = 1000ULL * 1000 * 1000,   /* 1 s */
		.nb_timers = 64,
		.flags = RTE_EVENT_TIMER_ADAPTER_F_ADJUST_RES | flags,
	};
	/* With the default create(), a SW adapter ADDS an event port to the
	 * device (stop + reconfigure). So do not reserve one yourself. */
	struct rte_event_timer_adapter *ta = rte_event_timer_adapter_create(&tc);
	uint32_t sid;

	if (ta == NULL)
		rte_exit(1, "timer adapter %u create: %s\n", id, rte_strerror(rte_errno));
	if (rte_event_timer_adapter_service_id_get(ta, &sid) == 0)
		map_service(sid, "timer");
	return ta;
}

static void init_timer(struct rte_event_timer *t, uint64_t ticks, uint8_t sub)
{
	memset(t, 0, sizeof(*t));
	t->ev.op = RTE_EVENT_OP_NEW;
	t->ev.queue_id = 0;
	t->ev.sched_type = RTE_SCHED_TYPE_ATOMIC;
	t->ev.event_type = RTE_EVENT_TYPE_TIMER;
	t->ev.sub_event_type = sub;
	t->ev.event_ptr = t;          /* expiry event points back at the timer */
	t->state = RTE_EVENT_TIMER_NOT_ARMED;
	t->timeout_ticks = ticks;
}

int main(int argc, char **argv)
{
	struct rte_event_dev_info info;
	struct rte_event_queue_conf qc;
	struct rte_event_port_conf pc;
	uint32_t sid, caps;
	uint8_t q = 0;

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(1, "EAL init failed\n");
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (!rte_lcore_is_enabled(DISP_LCORE) ||
	    rte_eal_lcore_role(SVC_LCORE) != ROLE_SERVICE)
		rte_exit(1, "run with -l 0-2 -S 2\n");
	hz = rte_get_timer_hz();

	if (rte_event_dev_info_get(dev, &info))
		rte_exit(1, "event_dev_info_get failed\n");
	struct rte_event_dev_config cfg = {
		.nb_event_queues = 1, .nb_event_ports = 2,   /* dispatcher + injector */
		.nb_events_limit = 1024, .nb_event_queue_flows = 1024,
		.nb_event_port_dequeue_depth = 16, .nb_event_port_enqueue_depth = 16,
		.dequeue_timeout_ns = info.min_dequeue_timeout_ns,
	};
	if (rte_event_dev_configure(dev, &cfg))
		rte_exit(1, "configure\n");
	rte_event_queue_default_conf_get(dev, 0, &qc);
	qc.schedule_type = RTE_SCHED_TYPE_ATOMIC;
	qc.nb_atomic_flows = 1024;               /* must fit the dev config */
	qc.nb_atomic_order_sequences = 1024;
	if (rte_event_queue_setup(dev, 0, &qc))
		rte_exit(1, "queue setup\n");
	rte_event_port_default_conf_get(dev, DISP_PORT, &pc);
	if (rte_event_port_setup(dev, DISP_PORT, &pc) ||
	    rte_event_port_setup(dev, INJ_PORT, &pc))
		rte_exit(1, "port setup\n");
	/* Only the dispatcher's port is linked; INJ_PORT just enqueues NEW. */
	if (rte_event_port_link(dev, DISP_PORT, &q, NULL, 1) != 1)
		rte_exit(1, "port link\n");

	if (rte_event_timer_adapter_caps_get(dev, &caps))
		rte_exit(1, "timer adapter caps_get\n");
	printf("timer adapter caps=0x%x: %s%s\n", caps,
	       (caps & RTE_EVENT_TIMER_ADAPTER_CAP_INTERNAL_PORT) ?
		 "internal port" : "software, runs as a service",
	       (caps & RTE_EVENT_TIMER_ADAPTER_CAP_PERIODIC) ? ", periodic supported" : "");

	struct rte_event_timer_adapter *oneshot = make_adapter(0, 0);
	struct rte_event_timer_adapter *periodic =
		make_adapter(1, RTE_EVENT_TIMER_ADAPTER_F_PERIODIC);
	uint32_t nports;
	rte_event_dev_attr_get(dev, RTE_EVENT_DEV_ATTR_PORT_COUNT, &nports);
	printf("event ports after creating 2 adapters: %u (we configured 2)\n", nports);

	if (rte_event_dev_service_id_get(dev, &sid) == 0)
		map_service(sid, "scheduler");

	/* Dispatcher: one per event device, bound to port 0 on lcore 1. */
	struct rte_dispatcher *disp = rte_dispatcher_create(dev);
	if (disp == NULL)
		rte_exit(1, "dispatcher create\n");
	rte_dispatcher_bind_port_to_lcore(disp, DISP_PORT, 16, 0, DISP_LCORE);
	int h1 = rte_dispatcher_register(disp, match_timer, NULL, process_timer, NULL);
	int h2 = rte_dispatcher_register(disp, match_cpu, NULL, process_cpu, "cpu  ");
	printf("dispatcher handlers: timer=%d cpu=%d\n", h1, h2);
	uint32_t dsid = rte_dispatcher_service_id_get(disp);
	rte_service_runstate_set(dsid, 1);
	rte_service_set_runstate_mapped_check(dsid, 0);

	/* Order matters: start devices/adapters BEFORE enabling services. */
	if (rte_event_dev_start(dev))
		rte_exit(1, "dev start\n");
	if (rte_event_timer_adapter_start(oneshot) ||
	    rte_event_timer_adapter_start(periodic))
		rte_exit(1, "timer adapter start\n");
	rte_dispatcher_start(disp);
	for (int i = 0; i < nb_svc; i++)
		rte_service_runstate_set(svc_ids[i], 1);
	/* -EALREADY: EAL's rte_service_start_with_defaults() started it */
	printf("rte_service_lcore_start(%d) = %d\n", SVC_LCORE,
	       rte_service_lcore_start(SVC_LCORE));
	rte_eal_remote_launch(dispatcher_loop, (void *)(uintptr_t)dsid, DISP_LCORE);

	/* ---- arm ---- */
	struct rte_event_timer tim[3], ptim;
	struct rte_event_timer *tp[3] = { &tim[0], &tim[1], &tim[2] };
	init_timer(&tim[0], 5, 0);     /*  50 ms */
	init_timer(&tim[1], 10, 0);    /* 100 ms */
	init_timer(&tim[2], 15, 0);    /* 150 ms */
	init_timer(&ptim, 3, 1);       /* period 30 ms */

	t0 = rte_get_timer_cycles();
	uint16_t armed = rte_event_timer_arm_burst(oneshot, tp, 3);
	struct rte_event_timer *pp = &ptim;
	armed += rte_event_timer_arm_burst(periodic, &pp, 1);
	printf("armed %u timers at t=0; state of 100 ms timer=%d (1=ARMED)\n",
	       armed, tim[1].state);

	struct rte_event_timer *c = &tim[1];
	uint16_t nc = rte_event_timer_cancel_burst(oneshot, &c, 1);
	/* read state AFTER the call (not in the same printf argument list) */
	enum rte_event_timer_state st = tim[1].state;
	printf("cancelled %u timer (100 ms), state now=%d (2=CANCELED)\n", nc, st);

	/* two plain CPU events into the same queue, same dispatcher, but
	 * through the main lcore's own port: lcore 1 owns port 0. */
	for (uint64_t k = 1; k <= 2; k++) {
		struct rte_event ev = { .op = RTE_EVENT_OP_NEW, .queue_id = 0,
			.sched_type = RTE_SCHED_TYPE_ATOMIC,
			.event_type = RTE_EVENT_TYPE_CPU, .flow_id = 1, .u64 = k };
		while (rte_event_enqueue_burst(dev, INJ_PORT, &ev, 1) != 1)
			;
		rte_delay_ms(20);
	}

	/* wait for 5 periodic ticks, then cancel the periodic timer */
	while (rte_atomic_load_explicit(&periodic_fires, rte_memory_order_relaxed) < 5 &&
	       now_ms() < 2000)
		rte_pause();
	nc = rte_event_timer_cancel_burst(periodic, &pp, 1);
	printf("main: cancelled periodic timer at %.1f ms (%u)\n", now_ms(), nc);
	rte_delay_ms(250);  /* let the 150 ms one-shot (and nothing else) fire */

	rte_atomic_store_explicit(&stop, 1, rte_memory_order_relaxed);
	rte_eal_wait_lcore(DISP_LCORE);

	struct rte_event_timer_adapter_stats ts;
	rte_event_timer_adapter_stats_get(oneshot, &ts);
	printf("one-shot adapter: expired=%" PRIu64 " ev_enq=%" PRIu64 " ticks=%" PRIu64 "\n",
	       ts.evtim_exp_count, ts.ev_enq_count, ts.adapter_tick_count);
	rte_event_timer_adapter_stats_get(periodic, &ts);
	printf("periodic adapter: expired=%" PRIu64 " ev_enq=%" PRIu64 " ticks=%" PRIu64 "\n",
	       ts.evtim_exp_count, ts.ev_enq_count, ts.adapter_tick_count);
	struct rte_dispatcher_stats ds;
	rte_dispatcher_stats_get(disp, &ds);
	printf("dispatcher: polls=%" PRIu64 " ev_batches=%" PRIu64 " ev_dispatched=%" PRIu64
	       " ev_drop=%" PRIu64 "\n", ds.poll_count, ds.ev_batch_count,
	       ds.ev_dispatch_count, ds.ev_drop_count);
	printf("totals: one-shot=%u periodic=%u cpu=%u\n", oneshot_fires,
	       periodic_fires, cpu_events);

	/* Teardown order: stop services first, then what they poll.
	 * rte_service_lcore_stop() returns -EBUSY while an enabled service
	 * runs only on that lcore, so disable the services first. */
	rte_dispatcher_stop(disp);
	for (int i = 0; i < nb_svc; i++) {
		rte_service_runstate_set(svc_ids[i], 0);
		while (rte_service_may_be_active(svc_ids[i]) == 1)
			rte_pause();
	}
	printf("rte_service_lcore_stop(%d) = %d\n", SVC_LCORE,
	       rte_service_lcore_stop(SVC_LCORE));
	rte_event_timer_adapter_stop(oneshot);
	rte_event_timer_adapter_stop(periodic);
	rte_event_timer_adapter_free(oneshot);
	rte_event_timer_adapter_free(periodic);
	rte_dispatcher_free(disp);
	rte_event_dev_stop(dev);
	rte_event_dev_close(dev);
	rte_eal_cleanup();
	return 0;
}
