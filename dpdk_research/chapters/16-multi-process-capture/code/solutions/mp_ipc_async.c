/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * solutions/mp_ipc_async.c - Chapter 16, exercise 2 (medium).
 *
 * An ASYNCHRONOUS IPC client. It is a secondary only: start ../mp_ipc as the
 * primary (it answers "ch16_ping"), then run this program. It sends:
 *   1. rte_mp_request_async("ch16_ping", 1 s)    -> callback with 1 reply
 *   2. rte_mp_request_async("ch16_nobody", 0.3 s) -> callback on TIMEOUT,
 *      nb_sent=1 nb_received=0, called from the interrupt thread
 * and keeps doing "useful work" (counting loop iterations) while it waits.
 * Finally it sets the primary's "done" flag so ../mp_ipc can finish.
 *
 * Rules shown here:
 *   - the callback gets the original request, so one callback can serve
 *     several requests (we switch on request->name);
 *   - the EAL frees reply->msgs after the callback: do NOT free them;
 *   - no malloc, no alarms, no new sync requests inside the callback.
 *
 * Run:
 *   ../mp_ipc -l 0 -m 64 --no-pci --file-prefix=ch16-async --proc-type=primary &
 *   ./mp_ipc_async -l 1 --no-pci --file-prefix=ch16-async --proc-type=secondary
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <time.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_lcore.h>
#include <rte_memzone.h>
#include <rte_cycles.h>
#include <rte_stdatomic.h>

/* must match struct shared in ../mp_ipc.c (same layout, same memzone) */
struct shared {
	char   text[64];
	void  *self, *dpdk_buf, *heap_buf, *func;
	RTE_ATOMIC(uint32_t) pings;
	RTE_ATOMIC(uint32_t) done;
};

static RTE_ATOMIC(uint32_t) completed;   /* callbacks that have run */

static int on_reply(const struct rte_mp_msg *request,
		    const struct rte_mp_reply *reply)
{
	/* Runs in the IPC thread (reply arrived) or in the interrupt thread
	 * (timeout). Only print and count: no allocation, no blocking. */
	if (reply->nb_received > 0)
		printf("[A] callback for '%s': nb_sent=%d nb_received=%d reply='%s'\n",
		       request->name, reply->nb_sent, reply->nb_received,
		       (const char *)reply->msgs[0].param);
	else
		printf("[A] callback for '%s': nb_sent=%d nb_received=%d -> TIMED OUT\n",
		       request->name, reply->nb_sent, reply->nb_received);
	fflush(stdout);
	rte_atomic_fetch_add_explicit(&completed, 1, rte_memory_order_release);
	return 0;   /* the EAL frees reply->msgs after we return */
}

static int send_async(const char *name, const char *text, long ns)
{
	struct rte_mp_msg req;
	struct timespec ts = { .tv_sec = ns / 1000000000L, .tv_nsec = ns % 1000000000L };

	memset(&req, 0, sizeof(req));
	snprintf(req.name, sizeof(req.name), "%s", name);
	req.len_param = snprintf((char *)req.param, sizeof(req.param), "%s", text) + 1;
	if (rte_mp_request_async(&req, &ts, on_reply) < 0) {
		printf("[A] request_async('%s') failed: %s\n", name, rte_strerror(rte_errno));
		return -1;
	}
	printf("[A] request_async('%s', timeout %ld ms) returned at once\n",
	       name, ns / 1000000);
	return 0;
}

int main(int argc, char **argv)
{
	const struct rte_memzone *mz;
	uint64_t spins = 0, t0;
	int expected = 0;

	if (rte_eal_init(argc, argv) < 0) {
		fprintf(stderr, "rte_eal_init failed (is ../mp_ipc running as primary?)\n");
		return 1;
	}
	if (rte_eal_process_type() != RTE_PROC_SECONDARY)
		rte_exit(EXIT_FAILURE, "run me as --proc-type=secondary\n");

	t0 = rte_get_timer_cycles();
	expected += send_async("ch16_ping", "async ping", 1000000000L) == 0;
	expected += send_async("ch16_nobody", "anyone?", 300000000L) == 0;

	/* The caller is free to work while the replies are in flight. */
	while ((int)rte_atomic_load_explicit(&completed, rte_memory_order_acquire) < expected &&
	       rte_get_timer_cycles() - t0 < 3 * rte_get_timer_hz())
		spins++;
	printf("[A] both callbacks done after %.0f ms; the main loop ran %s "
	       "iterations meanwhile\n",
	       (double)(rte_get_timer_cycles() - t0) * 1000 / rte_get_timer_hz(),
	       spins > 1000000 ? "millions of" : "some");

	mz = rte_memzone_lookup("ch16_shared");
	if (mz != NULL) {
		struct shared *sh = mz->addr;
		rte_atomic_store_explicit(&sh->done, 1, rte_memory_order_release);
	}
	sleep(1);          /* the primary broadcasts "ch16_bye"; nobody handles it here */
	rte_eal_cleanup();
	return 0;
}
