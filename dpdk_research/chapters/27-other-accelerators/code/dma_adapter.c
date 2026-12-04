/* SPDX-License-Identifier: BSD-3-Clause
 *
 * dma_adapter.c - Chapter 27: the eventdev DMA adapter, all in software:
 * event_sw (scheduler) + dma_skeleton (copy engine) + the adapter running
 * as an EAL service.
 *
 * Mode: RTE_EVENT_DMA_ADAPTER_OP_FORWARD. The application never calls
 * rte_dma_copy() or rte_dma_completed(). It wraps each copy in a
 * struct rte_dma_op, puts the op pointer in an event and enqueues the event
 * to queue 0. Queue 0 is linked to the adapter's own event port; the adapter
 * service dequeues it, calls rte_dma_copy() for us, polls rte_dma_completed(),
 * and enqueues a completion event (type RTE_EVENT_TYPE_DMADEV) built from
 * op->event_meta: here, queue 1, which the application port listens to.
 *
 *     lcore 0 (app) --ev(q0)--> [event_sw] --> adapter port --> rte_dma_copy
 *                                                               (skeleton, lcore 2)
 *     lcore 0 (app) <--ev(q1)-- [event_sw] <-- adapter <-- rte_dma_completed
 *
 * Services (event_sw scheduler and the adapter) run on service lcore 1. It is
 * turned into a service lcore at run time with rte_service_lcore_add(), and
 * started only after every device the services poll has been started (with
 * -S 1 the service lcore runs from rte_eal_init() on, and the adapter
 * service would poll the event device while it is still being configured).
 *
 * Run: ./dma_adapter -l 0-2 --no-pci --no-huge -m 128 \
 *        --file-prefix=ch27-dmaev --vdev=event_sw0 --vdev=dma_skeleton0,lcore=2
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_cycles.h>
#include <rte_malloc.h>
#include <rte_mempool.h>
#include <rte_service.h>
#include <rte_dmadev.h>
#include <rte_eventdev.h>
#include <rte_event_dma_adapter.h>

#define NOPS     64
#define SZ       1024
#define ADPT_ID  0
#define Q_TO_DMA 0
#define Q_DONE   1

static void run_on_service_lcore(uint32_t sid, unsigned lcore)
{
	rte_service_map_lcore_set(sid, lcore, 1);
	rte_service_runstate_set(sid, 1);
}

int main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	const unsigned svc_lcore = 1;
	if (rte_service_lcore_add(svc_lcore) < 0)
		rte_exit(EXIT_FAILURE, "lcore 1 must be in -l (use -l 0-2)\n");

	uint8_t evdev = 0;
	int16_t dma = rte_dma_get_dev_id_by_name("dma_skeleton0");
	if (dma < 0 || rte_event_dev_count() == 0)
		rte_exit(EXIT_FAILURE, "need --vdev=event_sw0 --vdev=dma_skeleton0,lcore=2\n");

	/* ---- eventdev: 2 queues, 1 application port ---------------------- */
	struct rte_event_dev_info ei;
	rte_event_dev_info_get(evdev, &ei);
	struct rte_event_dev_config ec = {
		.nb_event_queues = 2, .nb_event_ports = 1, .nb_events_limit = 1024,
		.nb_event_queue_flows = 4096, .nb_event_port_dequeue_depth = 32,
		.nb_event_port_enqueue_depth = 32, .dequeue_timeout_ns = ei.min_dequeue_timeout_ns,
	};
	if (rte_event_dev_configure(evdev, &ec) < 0)
		rte_exit(EXIT_FAILURE, "event_dev_configure\n");
	struct rte_event_queue_conf qc;
	for (uint8_t q = 0; q < 2; q++) {
		rte_event_queue_default_conf_get(evdev, q, &qc);
		rte_event_queue_setup(evdev, q, &qc);
	}
	struct rte_event_port_conf pc;
	rte_event_port_default_conf_get(evdev, 0, &pc);
	rte_event_port_setup(evdev, 0, &pc);
	uint8_t qdone = Q_DONE;
	rte_event_port_link(evdev, 0, &qdone, NULL, 1);      /* app hears q1 */

	/* ---- dmadev ------------------------------------------------------- */
	struct rte_dma_conf dc = { .nb_vchans = 1 };
	struct rte_dma_vchan_conf vc = { .direction = RTE_DMA_DIR_MEM_TO_MEM, .nb_desc = 128 };
	if (rte_dma_configure(dma, &dc) < 0 || rte_dma_vchan_setup(dma, 0, &vc) < 0)
		rte_exit(EXIT_FAILURE, "dma setup\n");

	/* ---- adapter ------------------------------------------------------ */
	uint32_t caps = 0;
	rte_event_dma_adapter_caps_get(evdev, dma, &caps);
	printf("DMA adapter caps=0x%x: OP_NEW internal port=%s, OP_FWD internal port=%s, "
	       "VCHAN_EV_BIND=%s -> software service adapter\n", caps,
	       (caps & RTE_EVENT_DMA_ADAPTER_CAP_INTERNAL_PORT_OP_NEW) ? "yes" : "no",
	       (caps & RTE_EVENT_DMA_ADAPTER_CAP_INTERNAL_PORT_OP_FWD) ? "yes" : "no",
	       (caps & RTE_EVENT_DMA_ADAPTER_CAP_INTERNAL_PORT_VCHAN_EV_BIND) ? "yes" : "no");
	/* create() reconfigures the event device with one extra port for the
	 * adapter (the default conf callback), using our port config. */
	if (rte_event_dma_adapter_create(ADPT_ID, evdev, &pc, RTE_EVENT_DMA_ADAPTER_OP_FORWARD) < 0)
		rte_exit(EXIT_FAILURE, "adapter create\n");
	if (rte_event_dma_adapter_vchan_add(ADPT_ID, dma, 0, NULL) < 0)
		rte_exit(EXIT_FAILURE, "vchan_add\n");
	uint8_t aport;
	rte_event_dma_adapter_event_port_get(ADPT_ID, &aport);
	uint8_t qto = Q_TO_DMA;
	rte_event_port_link(evdev, aport, &qto, NULL, 1);     /* adapter hears q0 */
	printf("adapter event port = %u (linked to queue %u); app port 0 linked to queue %u\n",
	       aport, Q_TO_DMA, Q_DONE);

	uint32_t sid;
	if (rte_event_dma_adapter_service_id_get(ADPT_ID, &sid) == 0)
		run_on_service_lcore(sid, svc_lcore);
	if (rte_event_dev_service_id_get(evdev, &sid) == 0)
		run_on_service_lcore(sid, svc_lcore);
	if (rte_dma_start(dma) < 0 || rte_event_dev_start(evdev) < 0 ||
	    rte_event_dma_adapter_start(ADPT_ID) < 0)
		rte_exit(EXIT_FAILURE, "start\n");
	rte_service_lcore_start(svc_lcore);

	/* ---- the work: NOPS copies, each one an event --------------------- */
	struct rte_mempool *opp = rte_mempool_create("ch27_dmaops", 128,
		sizeof(struct rte_dma_op) + 2 * sizeof(struct rte_dma_sge), 0, 0,
		NULL, NULL, NULL, NULL, rte_socket_id(), 0);
	uint8_t *src = rte_malloc(NULL, NOPS * SZ, 64), *dst = rte_zmalloc(NULL, NOPS * SZ, 64);
	if (opp == NULL || src == NULL || dst == NULL)
		rte_exit(EXIT_FAILURE, "alloc\n");
	for (int i = 0; i < NOPS; i++)
		memset(src + i * SZ, i + 1, SZ);
	/* rte_malloc_virt2iova() only accepts the pointer rte_malloc() returned
	 * (it reads the allocation header just before it). For a slice of the
	 * buffer, translate the base once and add the offset. Passing
	 * src + i * SZ directly crashed this program with SIGSEGV. */
	rte_iova_t src_io = rte_malloc_virt2iova(src), dst_io = rte_malloc_virt2iova(dst);

	struct rte_event ev[NOPS];
	for (int i = 0; i < NOPS; i++) {
		struct rte_dma_op *op;
		if (rte_mempool_get(opp, (void **)&op) < 0)
			rte_exit(EXIT_FAILURE, "op get\n");
		memset(op, 0, sizeof(*op));
		op->op_mp = opp;
		op->dma_dev_id = dma;
		op->vchan = 0;
		op->flags = RTE_DMA_OP_FLAG_SUBMIT;
		op->nb_src = 1;
		op->nb_dst = 1;
		op->src_dst_seg[0].addr = src_io + i * SZ;
		op->src_dst_seg[0].length = SZ;
		op->src_dst_seg[1].addr = dst_io + i * SZ;
		op->src_dst_seg[1].length = SZ;
		op->user_meta = i;                       /* our own tag */
		/* Response info: the adapter copies this 64-bit event header
		 * VERBATIM into the completion event (it overwrites the
		 * event_type it set a line earlier), so fill in every field you
		 * want to see on the way back, event_type included. Leaving
		 * event_type out gave event_type=0 (CPU) in a first run. */
		struct rte_event resp = { .queue_id = Q_DONE, .sched_type = RTE_SCHED_TYPE_ATOMIC,
					  .flow_id = i % 4, .event_type = RTE_EVENT_TYPE_DMADEV };
		op->event_meta = resp.event;

		memset(&ev[i], 0, sizeof(ev[i]));
		ev[i].op = RTE_EVENT_OP_NEW;
		ev[i].queue_id = Q_TO_DMA;
		ev[i].sched_type = RTE_SCHED_TYPE_ATOMIC;
		ev[i].event_type = RTE_EVENT_TYPE_CPU;
		ev[i].flow_id = i % 4;
		ev[i].event_ptr = op;
	}
	/* No INTERNAL_PORT_OP_FWD capability: plain rte_event_enqueue_burst()
	 * to the queue the adapter port is linked to. (With that capability,
	 * rte_event_dma_adapter_enqueue() is used instead.) */
	uint16_t sent = 0;
	for (int tries = 0; sent < NOPS && tries < 1000000; tries++)
		sent += rte_event_enqueue_burst(evdev, 0, ev + sent, NOPS - sent);
	printf("app enqueued %u DMA-request events to queue %u\n", sent, Q_TO_DMA);

	int got = 0, ok = 0, ordered = 1, first = 1;
	int64_t last_tag[4] = { -1, -1, -1, -1 };
	uint64_t t0 = rte_get_timer_cycles();
	while (got < NOPS && rte_get_timer_cycles() - t0 < 2 * rte_get_timer_hz()) {
		struct rte_event out[16];
		uint16_t n = rte_event_dequeue_burst(evdev, 0, out, 16, 0);
		for (uint16_t k = 0; k < n; k++) {
			struct rte_dma_op *op = out[k].event_ptr;
			if (first) {
				printf("first completion event: event_type=%u (DMADEV=%u) queue=%u "
				       "flow=%u op status=%d tag=%" PRIu64 "\n", out[k].event_type,
				       RTE_EVENT_TYPE_DMADEV, out[k].queue_id, out[k].flow_id,
				       op->status, op->user_meta);
				first = 0;
			}
			int tag = (int)op->user_meta;
			if (last_tag[tag % 4] > tag)
				ordered = 0;      /* per flow, completions must ascend */
			last_tag[tag % 4] = tag;
			ok += op->status == RTE_DMA_STATUS_SUCCESSFUL &&
			      memcmp(src + tag * SZ, dst + tag * SZ, SZ) == 0;
			rte_mempool_put(opp, op);
			got++;
		}
	}
	printf("received %d completion events, %d copies verified, per-flow order %s, %.0f us\n",
	       got, ok, ordered ? "kept" : "BROKEN",
	       (rte_get_timer_cycles() - t0) * 1e6 / rte_get_timer_hz());

	struct rte_event_dma_adapter_stats st;
	rte_event_dma_adapter_stats_get(ADPT_ID, &st);
	printf("adapter stats: event_deq=%" PRIu64 " dma_enq=%" PRIu64 " dma_deq=%" PRIu64
	       " event_enq=%" PRIu64 " event_enq_fail=%" PRIu64 "\n", st.event_deq_count,
	       st.dma_enq_count, st.dma_deq_count, st.event_enq_count, st.event_enq_fail_count);

	/* teardown: services first, then adapter, then devices */
	rte_service_lcore_stop(svc_lcore);
	rte_event_dma_adapter_stop(ADPT_ID);
	rte_event_dma_adapter_vchan_del(ADPT_ID, dma, 0);
	rte_event_dma_adapter_free(ADPT_ID);
	rte_event_dev_stop(evdev);
	rte_event_dev_close(evdev);
	rte_dma_stop(dma);
	rte_dma_close(dma);
	rte_free(src);
	rte_free(dst);
	rte_eal_cleanup();
	return 0;
}
