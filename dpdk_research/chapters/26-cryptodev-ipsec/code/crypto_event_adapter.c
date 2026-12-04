/* SPDX-License-Identifier: BSD-3-Clause
 *
 * crypto_event_adapter.c - Chapter 26, example 8.
 *
 * The event crypto adapter in OP_NEW mode, all in software:
 *   lcore 0 (main)    allocates crypto ops and enqueues them DIRECTLY to the
 *                     cryptodev queue pair (that is what OP_NEW means);
 *   lcore 2 (-S 2)    service lcore: runs the adapter service, which dequeues
 *                     completed ops from the cryptodev and turns each one into
 *                     a NEW event, plus the event_sw scheduler service;
 *   lcore 1 (worker)  only dequeues events: completions arrive like any other
 *                     event, already load-balanced and ordered by flow.
 * Where should a completion go? The adapter reads that from per-session
 * "event metadata" (response_info: queue, sched type, flow id), set with
 * rte_cryptodev_session_event_mdata_set(). With a software adapter that
 * metadata is stored in the session's user data, so the session pool needs
 * user_data_size >= sizeof(union rte_event_crypto_metadata); the program
 * shows the error you get without it.
 *
 * Run:
 *   ./crypto_event_adapter -l 0-2 -S 2 --no-pci --no-huge -m 128 \
 *       --file-prefix=ch26-cea --vdev=event_sw0 --vdev=crypto_null0
 */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_lcore.h>
#include <rte_launch.h>
#include <rte_cycles.h>
#include <rte_mbuf.h>
#include <rte_cryptodev.h>
#include <rte_eventdev.h>
#include <rte_event_crypto_adapter.h>
#include <rte_service.h>
#include <rte_pause.h>

#define NOPS       64
#define ADAPTER_ID 0
#define WORKER     1
#define SVC_LCORE  2
#define FLOW_ID    26

static uint8_t evdev, cdev;
static volatile int worker_done;
static unsigned worker_events, worker_ok;

/* The worker never touches the cryptodev: it just dequeues events. */
static int
worker(void *arg)
{
	RTE_SET_USED(arg);
	uint64_t deadline = rte_get_timer_cycles() + 2 * rte_get_timer_hz();
	int first = 1;

	while (worker_events < NOPS && rte_get_timer_cycles() < deadline) {
		struct rte_event ev[16];
		uint16_t n = rte_event_dequeue_burst(evdev, 0, ev, 16, 0);
		for (uint16_t i = 0; i < n; i++) {
			struct rte_crypto_op *op = ev[i].event_ptr;
			if (first) {
				printf("lcore %u: first event: event_type=%u (CRYPTODEV=%u) "
				       "queue=%u flow_id=%u sched=%s\n", rte_lcore_id(),
				       ev[i].event_type, RTE_EVENT_TYPE_CRYPTODEV,
				       ev[i].queue_id, ev[i].flow_id,
				       ev[i].sched_type == RTE_SCHED_TYPE_ATOMIC ? "ATOMIC" : "other");
				first = 0;
			}
			worker_ok += op->status == RTE_CRYPTO_OP_STATUS_SUCCESS;
			rte_pktmbuf_free(op->sym->m_src);
			rte_crypto_op_free(op);
			worker_events++;
		}
	}
	worker_done = 1;
	return 0;
}

static void
map_service(uint32_t id)
{
	if (rte_service_map_lcore_set(id, SVC_LCORE, 1) < 0 ||
	    rte_service_runstate_set(id, 1) < 0)
		rte_exit(EXIT_FAILURE, "cannot map service %u\n", id);
	printf("  service %-24s -> lcore %d\n", rte_service_get_name(id), SVC_LCORE);
}

/* Undo map_service(): disable the service, wait until the service lcore
 * has noticed (it clears its "active" bit on its next pass over a disabled
 * service), then take it off the lcore. Unmapping first would leave the bit
 * set forever and rte_service_may_be_active() would never return 0. */
static void
unmap_service(uint32_t id)
{
	rte_service_runstate_set(id, 0);
	while (rte_service_may_be_active(id) == 1)
		rte_pause();
	rte_service_map_lcore_set(id, SVC_LCORE, 0);
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	if (!rte_lcore_is_enabled(WORKER) || rte_service_lcore_count() < 1)
		rte_exit(EXIT_FAILURE, "use -l 0-2 -S 2\n");
	int id = rte_cryptodev_get_dev_id("crypto_null0");
	if (id < 0 || rte_event_dev_count() == 0)
		rte_exit(EXIT_FAILURE, "add --vdev=event_sw0 --vdev=crypto_null0\n");
	cdev = id;
	evdev = 0;

	/* ---- eventdev: one atomic queue, one port for the worker ---- */
	struct rte_event_dev_info ei;
	rte_event_dev_info_get(evdev, &ei);
	struct rte_event_dev_config ec = {
		.nb_event_queues = 1, .nb_event_ports = 1, .nb_events_limit = 1024,
		.nb_event_queue_flows = 4096, .nb_event_port_dequeue_depth = 16,
		.nb_event_port_enqueue_depth = 16,
		.dequeue_timeout_ns = ei.min_dequeue_timeout_ns,
	};
	if (rte_event_dev_configure(evdev, &ec) < 0)
		rte_exit(EXIT_FAILURE, "event dev configure\n");
	struct rte_event_queue_conf qconf;
	rte_event_queue_default_conf_get(evdev, 0, &qconf);
	qconf.schedule_type = RTE_SCHED_TYPE_ATOMIC;
	if (rte_event_queue_setup(evdev, 0, &qconf) < 0)
		rte_exit(EXIT_FAILURE, "event queue setup\n");
	struct rte_event_port_conf pconf;
	rte_event_port_default_conf_get(evdev, 0, &pconf);
	if (rte_event_port_setup(evdev, 0, &pconf) < 0)
		rte_exit(EXIT_FAILURE, "event port setup\n");
	uint8_t q0 = 0;
	if (rte_event_port_link(evdev, 0, &q0, NULL, 1) != 1)
		rte_exit(EXIT_FAILURE, "event port link\n");

	/* ---- cryptodev ---- */
	struct rte_cryptodev_config cc = { .socket_id = rte_socket_id(), .nb_queue_pairs = 1 };
	if (rte_cryptodev_configure(cdev, &cc) < 0)
		rte_exit(EXIT_FAILURE, "cryptodev configure\n");
	unsigned psz = rte_cryptodev_sym_get_private_session_size(cdev);
	/* user data = room for the event metadata (needed by the SW adapter) */
	struct rte_mempool *smp = rte_cryptodev_sym_session_pool_create("ch26_csess",
			8, psz, 0, sizeof(union rte_event_crypto_metadata), rte_socket_id());
	/* the "wrong" pool, for the demonstration below */
	struct rte_mempool *smp0 = rte_cryptodev_sym_session_pool_create("ch26_csess0",
			8, psz, 0, 0, rte_socket_id());
	if (smp == NULL || smp0 == NULL)
		rte_exit(EXIT_FAILURE, "session pool: %s\n", rte_strerror(rte_errno));
	struct rte_cryptodev_qp_conf qp = { .nb_descriptors = 128, .mp_session = smp };
	if (rte_cryptodev_queue_pair_setup(cdev, 0, &qp, rte_socket_id()) < 0)
		rte_exit(EXIT_FAILURE, "qp setup\n");

	/* ---- adapter: capabilities decide HW internal port vs SW service ---- */
	uint32_t caps = 0;
	rte_event_crypto_adapter_caps_get(evdev, cdev, &caps);
	printf("adapter caps for (event_sw0, crypto_null0) = 0x%x:\n", caps);
	printf("  INTERNAL_PORT_OP_NEW %s, INTERNAL_PORT_OP_FWD %s, SESSION_PRIVATE_DATA %s\n",
	       caps & RTE_EVENT_CRYPTO_ADAPTER_CAP_INTERNAL_PORT_OP_NEW ? "yes" : "no",
	       caps & RTE_EVENT_CRYPTO_ADAPTER_CAP_INTERNAL_PORT_OP_FWD ? "yes" : "no",
	       caps & RTE_EVENT_CRYPTO_ADAPTER_CAP_SESSION_PRIVATE_DATA ? "yes" : "no");
	printf("  -> no internal port: a software service moves completions\n");

	if (rte_event_crypto_adapter_create(ADAPTER_ID, evdev, &pconf,
					    RTE_EVENT_CRYPTO_ADAPTER_OP_NEW) < 0)
		rte_exit(EXIT_FAILURE, "adapter create\n");
	/* -1 = all queue pairs of this cryptodev; no per-qp event needed */
	if (rte_event_crypto_adapter_queue_pair_add(ADAPTER_ID, cdev, -1, NULL) < 0)
		rte_exit(EXIT_FAILURE, "adapter qp add\n");

	if (rte_cryptodev_start(cdev) < 0 || rte_event_dev_start(evdev) < 0 ||
	    rte_event_crypto_adapter_start(ADAPTER_ID) < 0)
		rte_exit(EXIT_FAILURE, "start failed\n");

	/* Map the services only now: the -S lcore is already running (EAL
	 * started it), so a mapped + enabled service would immediately poll
	 * devices that are not started yet. */
	uint32_t ad_sid, ev_sid;
	int have_ad_sid = rte_event_crypto_adapter_service_id_get(ADAPTER_ID, &ad_sid) == 0;
	int have_ev_sid = rte_event_dev_service_id_get(evdev, &ev_sid) == 0;
	if (have_ad_sid)
		map_service(ad_sid);
	if (have_ev_sid)
		map_service(ev_sid);

	/* ---- session + response info ---- */
	struct rte_crypto_sym_xform x;
	memset(&x, 0, sizeof(x));
	x.type = RTE_CRYPTO_SYM_XFORM_CIPHER;
	x.cipher.op = RTE_CRYPTO_CIPHER_OP_ENCRYPT;
	x.cipher.algo = RTE_CRYPTO_CIPHER_NULL;	/* crypto_null: no real work */
	union rte_event_crypto_metadata md;
	memset(&md, 0, sizeof(md));
	md.response_info.queue_id = 0;
	md.response_info.sched_type = RTE_SCHED_TYPE_ATOMIC;
	md.response_info.flow_id = FLOW_ID;
	md.response_info.event_type = RTE_EVENT_TYPE_CRYPTODEV;	/* adapter sets it anyway */

	void *bad = rte_cryptodev_sym_session_create(cdev, &x, smp0);
	if (bad == NULL)
		rte_exit(EXIT_FAILURE, "session: %s\n", rte_strerror(rte_errno));
	int ret = rte_cryptodev_session_event_mdata_set(cdev, bad,
			RTE_CRYPTO_OP_TYPE_SYMMETRIC, RTE_CRYPTO_OP_WITH_SESSION, &md, sizeof(md));
	printf("event mdata on a session from a pool with user_data_size=0 -> %d (%s)\n",
	       ret, ret < 0 ? rte_strerror(-ret) : "ok");
	rte_cryptodev_sym_session_free(cdev, bad);

	void *sess = rte_cryptodev_sym_session_create(cdev, &x, smp);
	if (sess == NULL)
		rte_exit(EXIT_FAILURE, "session: %s\n", rte_strerror(rte_errno));
	ret = rte_cryptodev_session_event_mdata_set(cdev, sess,
			RTE_CRYPTO_OP_TYPE_SYMMETRIC, RTE_CRYPTO_OP_WITH_SESSION, &md, sizeof(md));
	printf("event mdata on a session with user data room            -> %d (%s)\n",
	       ret, ret < 0 ? rte_strerror(-ret) : "ok");
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "cannot continue\n");

	rte_eal_remote_launch(worker, NULL, WORKER);

	/* ---- producer: OP_NEW = enqueue to the cryptodev ourselves ---- */
	struct rte_mempool *mb = rte_pktmbuf_pool_create("ch26_cmb", 128, 0, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	struct rte_mempool *opmp = rte_crypto_op_pool_create("ch26_cop",
			RTE_CRYPTO_OP_TYPE_SYMMETRIC, 128, 0, 0, rte_socket_id());
	if (mb == NULL || opmp == NULL)
		rte_exit(EXIT_FAILURE, "pool create: %s\n", rte_strerror(rte_errno));
	struct rte_crypto_op *ops[NOPS];
	if (rte_crypto_op_bulk_alloc(opmp, RTE_CRYPTO_OP_TYPE_SYMMETRIC, ops, NOPS) != NOPS)
		rte_exit(EXIT_FAILURE, "op alloc\n");
	for (int i = 0; i < NOPS; i++) {
		struct rte_mbuf *m = rte_pktmbuf_alloc(mb);
		char *p = m ? rte_pktmbuf_append(m, 64) : NULL;
		if (p == NULL)
			rte_exit(EXIT_FAILURE, "mbuf alloc/append\n");
		snprintf(p, 64, "message %d", i);
		rte_crypto_op_attach_sym_session(ops[i], sess);
		ops[i]->sym->m_src = m;
		ops[i]->sym->cipher.data.length = 64;
	}
	unsigned sent = 0;
	while (sent < NOPS)
		sent += rte_cryptodev_enqueue_burst(cdev, 0, ops + sent, NOPS - sent);
	printf("lcore %u: enqueued %u ops to %s qp 0 (never dequeues them itself)\n",
	       rte_lcore_id(), sent, rte_cryptodev_name_get(cdev));

	rte_eal_wait_lcore(WORKER);
	printf("lcore %d: received %u completion events, %u with status SUCCESS\n",
	       WORKER, worker_events, worker_ok);

	struct rte_event_crypto_adapter_stats st;
	rte_event_crypto_adapter_stats_get(ADAPTER_ID, &st);
	printf("adapter stats: crypto_deq_count=%" PRIu64 " event_enq_count=%" PRIu64
	       " event_enq_retry_count=%" PRIu64 "\n",
	       st.crypto_deq_count, st.event_enq_count, st.event_enq_retry_count);

	/* teardown: stop the services' work first, then adapter, then devices.
	 * Both services (adapter and event_sw scheduler) are disabled and
	 * unmapped from the service lcore before the devices they poll stop. */
	if (have_ad_sid)
		unmap_service(ad_sid);
	if (have_ev_sid)
		unmap_service(ev_sid);
	printf("services stopped and unmapped from lcore %d before device stop\n", SVC_LCORE);
	rte_event_crypto_adapter_stop(ADAPTER_ID);
	rte_event_crypto_adapter_queue_pair_del(ADAPTER_ID, cdev, -1);
	rte_event_crypto_adapter_free(ADAPTER_ID);
	rte_event_dev_stop(evdev);
	rte_cryptodev_stop(cdev);
	rte_cryptodev_sym_session_free(cdev, sess);
	rte_event_dev_close(evdev);
	rte_cryptodev_close(cdev);
	rte_eal_cleanup();
	return 0;
}
