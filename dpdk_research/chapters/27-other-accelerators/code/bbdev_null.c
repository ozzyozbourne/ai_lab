/* SPDX-License-Identifier: BSD-3-Clause
 *
 * bbdev_null.c - Chapter 27: the bbdev (wireless baseband) lifecycle on the
 * baseband_null driver, which is a pure loopback: every op you enqueue is put
 * on a per-queue rte_ring and handed back unchanged by the next dequeue.
 *
 * Steps:
 *   1. info: driver name, max queues, queue size limit, capability list
 *      (empty for null: it implements no LDPC/turbo/FFT processing).
 *   2. setup_queues(2) and queue_configure: ask for an LDPC_DEC queue first
 *      (the real error is printed), then two RTE_BBDEV_OP_NONE queues.
 *   3. start, enqueue/dequeue encode ops on queue 0 and decode ops on
 *      queue 1, with opaque_data tags to check ordering.
 *   4. overflow queue 1 (queue_size 16, enqueue 24) to see the
 *      enqueue_err_count grow.
 *   5. device stats (rte_bbdev_stats_get) and per-queue stats
 *      (rte_bbdev_queue_stats_get, experimental, new in 26.07).
 *
 * Run: ./bbdev_null -l 0 --no-pci --no-huge -m 128 \
 *          --file-prefix=ch27-bb --vdev=baseband_null0,max_nb_queues=2
 */
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_mempool.h>
#include <rte_bbdev.h>
#include <rte_bbdev_op.h>

static void print_stats(const char *who, const struct rte_bbdev_stats *s)
{
	printf("  %-8s enqueued=%" PRIu64 " dequeued=%" PRIu64 " enq_err=%" PRIu64
	       " deq_err=%" PRIu64 "\n", who, s->enqueued_count, s->dequeued_count,
	       s->enqueue_err_count, s->dequeue_err_count);
}

int main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	/* ---- 1. discover ------------------------------------------------ */
	printf("bbdevs: %u\n", rte_bbdev_count());
	if (rte_bbdev_count() == 0)
		rte_exit(EXIT_FAILURE, "pass --vdev=baseband_null0\n");
	uint16_t dev = rte_bbdev_find_next(-1);
	struct rte_bbdev_info info;
	rte_bbdev_info_get(dev, &info);
	printf("dev %u %s: driver=%s max_num_queues=%u queue_size_lim=%u hw_accel=%d\n",
	       dev, info.dev_name, info.drv.driver_name, info.drv.max_num_queues,
	       info.drv.queue_size_lim, info.drv.hardware_accelerated);
	int ncap = 0;
	for (const struct rte_bbdev_op_cap *c = info.drv.capabilities;
	     c->type != RTE_BBDEV_OP_NONE; c++, ncap++)
		printf("  capability: %s\n", rte_bbdev_op_type_str(c->type));
	printf("  %d processing capabilities (null = plumbing only)\n", ncap);

	/* ---- 2. queues -------------------------------------------------- */
	if (rte_bbdev_setup_queues(dev, 2, rte_socket_id()) < 0)
		rte_exit(EXIT_FAILURE, "setup_queues\n");
	struct rte_bbdev_queue_conf qc = {
		.socket = rte_socket_id(), .queue_size = 16, .op_type = RTE_BBDEV_OP_LDPC_DEC,
	};
	/* A queue is dedicated to ONE operation type, and the type must be in
	 * the capability list. null has none, so LDPC_DEC is refused. */
	printf("queue_configure(q0, LDPC_DEC) -> %d\n", rte_bbdev_queue_configure(dev, 0, &qc));
	qc.op_type = RTE_BBDEV_OP_NONE;
	for (uint16_t q = 0; q < 2; q++)
		if (rte_bbdev_queue_configure(dev, q, &qc) < 0)
			rte_exit(EXIT_FAILURE, "queue_configure %u\n", q);
	printf("queue_configure(q0,q1, NONE, size 16) -> 0\n");
	if (rte_bbdev_start(dev) < 0)
		rte_exit(EXIT_FAILURE, "start\n");

	/* Op pools are typed: rte_bbdev_enc_op_alloc_bulk() wants a pool
	 * created for an encode type, dec_op_alloc_bulk one for a decode type.
	 * The ops below go through the TURBO enqueue/dequeue pair (the only
	 * one baseband_null implements), so the pools are created with the
	 * matching TURBO_ENC / TURBO_DEC types: one op family per path. */
	struct rte_mempool *encp = rte_bbdev_op_pool_create("ch27_enc", RTE_BBDEV_OP_TURBO_ENC,
							    64, 0, rte_socket_id());
	struct rte_mempool *decp = rte_bbdev_op_pool_create("ch27_dec", RTE_BBDEV_OP_TURBO_DEC,
							    64, 0, rte_socket_id());
	if (encp == NULL || decp == NULL)
		rte_exit(EXIT_FAILURE, "op pools\n");

	/* ---- 3. loopback ------------------------------------------------ */
	/* Each op family has its own fast-path function pointer in struct
	 * rte_bbdev: enqueue_enc_ops (turbo), enqueue_ldpc_enc_ops, ...
	 * baseband_null fills in ONLY the turbo enc/dec pair. Calling
	 * rte_bbdev_enqueue_ldpc_enc_ops() on it jumps through a NULL pointer
	 * and the process dies with SIGSEGV (tried here: it does). Match the
	 * call to what the driver supports. */
	struct rte_bbdev_enc_op *eo[8], *eo_out[8];
	if (rte_bbdev_enc_op_alloc_bulk(encp, eo, 8) < 0)
		rte_exit(EXIT_FAILURE, "enc alloc\n");
	for (int i = 0; i < 8; i++)
		eo[i]->opaque_data = (void *)(uintptr_t)(100 + i);
	uint16_t e = rte_bbdev_enqueue_enc_ops(dev, 0, eo, 8);
	uint16_t d = rte_bbdev_dequeue_enc_ops(dev, 0, eo_out, 8);
	printf("q0 enc ops: enqueued=%u dequeued=%u, tags %" PRIuPTR "..%" PRIuPTR
	       " status=%d\n", e, d, (uintptr_t)eo_out[0]->opaque_data,
	       (uintptr_t)eo_out[d - 1]->opaque_data, eo_out[0]->status);
	for (uint16_t i = 0; i < d; i++)   /* = rte_bbdev_enc_op_free_bulk() */
		rte_mempool_put(eo_out[i]->mempool, eo_out[i]);

	/* ---- 4. overflow queue 1 ---------------------------------------- */
	struct rte_bbdev_dec_op *dop[24], *dop_out[24];
	if (rte_bbdev_dec_op_alloc_bulk(decp, dop, 24) < 0)
		rte_exit(EXIT_FAILURE, "dec alloc\n");
	e = rte_bbdev_enqueue_dec_ops(dev, 1, dop, 24);
	printf("q1 dec ops: offered 24 to a size-16 queue -> enqueued=%u\n", e);
	d = rte_bbdev_dequeue_dec_ops(dev, 1, dop_out, 24);
	printf("q1 dequeued=%u\n", d);
	/* Freed one by one instead of rte_bbdev_dec_op_free_bulk(): with a
	 * run-time count, gcc -O2 -Wall reports a false -Warray-bounds inside
	 * the inlined rte_memcpy of the bulk put. */
	for (uint16_t i = 0; i < d; i++)
		rte_mempool_put(dop_out[i]->mempool, dop_out[i]);
	for (uint16_t i = e; i < 24; i++)  /* the ops the queue refused */
		rte_mempool_put(dop[i]->mempool, dop[i]);

	/* ---- 5. stats --------------------------------------------------- */
	struct rte_bbdev_stats st;
	rte_bbdev_stats_get(dev, &st);
	print_stats("device", &st);
	for (uint16_t q = 0; q < 2; q++) {
		char who[16];
		snprintf(who, sizeof(who), "queue %u", q);
		if (rte_bbdev_queue_stats_get(dev, q, &st) == 0)
			print_stats(who, &st);
	}

	rte_bbdev_stop(dev);
	rte_bbdev_close(dev);
	rte_mempool_free(encp);
	rte_mempool_free(decp);
	rte_eal_cleanup();
	return 0;
}
