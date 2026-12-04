/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * mp_pipeline.c - Chapter 16: a two-process pipeline over shared objects.
 *
 *   PRIMARY  (producer, lcore 0): creates the pktmbuf pool "ch16_pool", the
 *            ring "ch16_ring" and the memzone "ch16_ctl"; allocates mbufs,
 *            stamps a sequence number into each and enqueues them.
 *   SECONDARY (consumer, lcore 1): finds all three BY NAME, dequeues the
 *            mbufs, checks the sequence numbers and frees the mbufs back into
 *            the SAME pool (the free goes into the shared pool's ring).
 *
 * Usage:  mp_pipeline <EAL args> -- <seconds> [leak]
 *   seconds  how long to run (primary: produce; secondary: consume)
 *   leak     (secondary only) exit while still holding one burst of mbufs,
 *            to show what a leak looks like from the primary's side
 *
 * Primary death: the secondary checks rte_eal_primary_proc_alive() every
 * 100 ms. When the primary is gone (run.sh kills it with SIGKILL) it reports
 * it, stops and exits cleanly. It can never attach to a new primary.
 *
 * At the end the primary drains the ring and prints how many mbufs are still
 * "in use": 0 means nothing leaked.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>
#include <unistd.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_lcore.h>
#include <rte_memzone.h>
#include <rte_ring.h>
#include <rte_mempool.h>
#include <rte_mbuf.h>
#include <rte_cycles.h>
#include <rte_stdatomic.h>

#define POOL_NAME "ch16_pool"
#define RING_NAME "ch16_ring"
#define CTL_NAME  "ch16_ctl"
#define NB_MBUF   4095            /* 2^n - 1 is the most efficient size */
#define CACHE     64
#define RING_SZ   1024
#define BURST     32

/* Control block shared through a memzone. */
struct ctl {
	RTE_ATOMIC(uint32_t) stop;         /* primary asks the consumer to stop */
	RTE_ATOMIC(uint32_t) consumers;    /* number of running secondaries */
	RTE_ATOMIC(uint64_t) produced;
	RTE_ATOMIC(uint64_t) consumed;
};

static void pool_report(const char *who, struct rte_mempool *mp)
{
	printf("%s pool '%s': size=%u avail=%u in_use=%u\n", who, mp->name,
	       mp->size, rte_mempool_avail_count(mp), rte_mempool_in_use_count(mp));
}

static void run_primary(double secs)
{
	struct rte_mempool *mp;
	struct rte_ring *r;
	const struct rte_memzone *mz;
	struct ctl *c;
	struct rte_mbuf *m[BURST];
	uint64_t seq = 0, hz = rte_get_tsc_hz();
	uint64_t start = rte_get_tsc_cycles(), next = start + hz;
	uint64_t end = start + (uint64_t)(secs * hz), full = 0;
	unsigned int i, n, left;

	mp = rte_pktmbuf_pool_create(POOL_NAME, NB_MBUF, CACHE, 0,
				     RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	r = rte_ring_create(RING_NAME, RING_SZ, rte_socket_id(),
			    RING_F_SP_ENQ | RING_F_SC_DEQ);
	mz = rte_memzone_reserve(CTL_NAME, sizeof(*c), rte_socket_id(), 0);
	if (mp == NULL || r == NULL || mz == NULL)
		rte_exit(EXIT_FAILURE, "create: %s\n", rte_strerror(rte_errno));
	c = mz->addr;
	memset(c, 0, sizeof(*c));
	printf("[P] pid %d created pool=%p ring=%p ctl=%p, producing for %.0f s\n",
	       getpid(), (void *)mp, (void *)r, (void *)c, secs);
	fflush(stdout);

	while (rte_get_tsc_cycles() < end) {
		if (rte_pktmbuf_alloc_bulk(mp, m, BURST) != 0) {
			rte_pause();          /* pool empty: consumer is behind */
			continue;
		}
		for (i = 0; i < BURST; i++) {
			uint64_t *p = (uint64_t *)rte_pktmbuf_append(m[i], 64);
			*p = seq++;            /* payload = sequence number */
		}
		n = rte_ring_enqueue_burst(r, (void **)m, BURST, NULL);
		if (n < BURST) {               /* ring full: give back the rest */
			rte_pktmbuf_free_bulk(&m[n], BURST - n);
			seq -= BURST - n;
			full++;
		}
		rte_atomic_fetch_add_explicit(&c->produced, n, rte_memory_order_relaxed);
		if (rte_get_tsc_cycles() >= next) {
			next += hz;
			printf("[P] produced=%" PRIu64 " ring_count=%u consumers=%u\n",
			       rte_atomic_load_explicit(&c->produced, rte_memory_order_relaxed),
			       rte_ring_count(r),
			       rte_atomic_load_explicit(&c->consumers, rte_memory_order_relaxed));
			fflush(stdout);
		}
		if (n < BURST)
			rte_delay_us_sleep(50);    /* do not spin at 100% on a full ring */
	}

	/* Stop the consumer, wait up to 1 s for it to leave, then drain. */
	rte_atomic_store_explicit(&c->stop, 1, rte_memory_order_release);
	for (i = 0; i < 100 && rte_atomic_load_explicit(&c->consumers,
			rte_memory_order_acquire) > 0; i++)
		rte_delay_us_sleep(10000);
	left = 0;
	while ((n = rte_ring_dequeue_burst(r, (void **)m, BURST, NULL)) > 0) {
		rte_pktmbuf_free_bulk(m, n);
		left += n;
	}
	/* our own per-lcore cache counts as "avail", flush it to be exact */
	rte_mempool_cache_flush(rte_mempool_default_cache(mp, rte_lcore_id()), mp);
	printf("[P] done: produced=%" PRIu64 " consumed=%" PRIu64
	       " drained_from_ring=%u ring_full_events=%" PRIu64 "\n",
	       rte_atomic_load_explicit(&c->produced, rte_memory_order_relaxed),
	       rte_atomic_load_explicit(&c->consumed, rte_memory_order_relaxed),
	       left, full);
	pool_report("[P]", mp);
	if (rte_mempool_in_use_count(mp) == 0)
		printf("[P] RESULT: no mbufs leaked\n");
	else
		printf("[P] RESULT: LEAK of %u mbufs (someone exited holding them)\n",
		       rte_mempool_in_use_count(mp));
}

static void run_secondary(double secs, int leak)
{
	struct rte_mempool *mp = rte_mempool_lookup(POOL_NAME);
	struct rte_ring *r = rte_ring_lookup(RING_NAME);
	const struct rte_memzone *mz = rte_memzone_lookup(CTL_NAME);
	struct ctl *c;
	struct rte_mbuf *m[BURST];
	uint64_t hz = rte_get_tsc_hz(), now;
	uint64_t start = rte_get_tsc_cycles(), next = start + hz;
	uint64_t check = start + hz / 10, end = start + (uint64_t)(secs * hz);
	uint64_t got = 0, expect = UINT64_MAX, gaps = 0;
	unsigned int i, n;
	int primary_gone = 0;

	if (mp == NULL || r == NULL || mz == NULL)
		rte_exit(EXIT_FAILURE, "lookup failed (is the primary running?)\n");
	c = mz->addr;
	printf("[S] pid %d found pool=%p ring=%p ctl=%p (same addresses as the primary)\n",
	       getpid(), (void *)mp, (void *)r, (void *)c);
	fflush(stdout);
	rte_atomic_fetch_add_explicit(&c->consumers, 1, rte_memory_order_acq_rel);

	while ((now = rte_get_tsc_cycles()) < end &&
	       !rte_atomic_load_explicit(&c->stop, rte_memory_order_acquire)) {
		n = rte_ring_dequeue_burst(r, (void **)m, BURST, NULL);
		for (i = 0; i < n; i++) {
			uint64_t s = *rte_pktmbuf_mtod(m[i], uint64_t *);
			if (expect != UINT64_MAX && s != expect)
				gaps++;
			expect = s + 1;
		}
		if (n > 0) {
			got += n;
			if (leak && got > 1000) {   /* keep this burst and walk away */
				printf("[S] leak mode: exiting while holding %u mbufs\n", n);
				break;
			}
			rte_pktmbuf_free_bulk(m, n);   /* back into the shared pool */
			rte_atomic_fetch_add_explicit(&c->consumed, n,
						      rte_memory_order_relaxed);
		}
		if (now >= check) {                /* is the primary still there? */
			check = now + hz / 10;
			if (!rte_eal_primary_proc_alive(NULL)) {
				primary_gone = 1;
				break;
			}
		}
		if (now >= next) {
			next += hz;
			printf("[S] consumed=%" PRIu64 " seq_gaps=%" PRIu64 "\n", got, gaps);
			fflush(stdout);
		}
	}
	if (primary_gone) {
		printf("[S] PRIMARY IS GONE (rte_eal_primary_proc_alive()=0): stopping."
		       " consumed=%" PRIu64 ", ring still holds %u mbufs\n",
		       got, rte_ring_count(r));
		printf("[S] shared memory is still mapped here, but nobody can "
		       "re-create the group: exit and restart everything\n");
	} else {
		printf("[S] stopping: consumed=%" PRIu64 " seq_gaps=%" PRIu64 "\n",
		       got, gaps);
	}
	/* Our lcore's mempool cache lives in the SHARED pool: flush it so the
	 * next process does not find mbufs parked in a cache slot nobody uses. */
	rte_mempool_cache_flush(rte_mempool_default_cache(mp, rte_lcore_id()), mp);
	rte_atomic_fetch_sub_explicit(&c->consumers, 1, rte_memory_order_acq_rel);
	fflush(stdout);
}

int main(int argc, char **argv)
{
	double secs = 3;
	int leak = 0, ret = rte_eal_init(argc, argv);

	if (ret < 0) {
		fprintf(stderr, "rte_eal_init failed: %s\n", rte_strerror(rte_errno));
		return 1;
	}
	argc -= ret;
	argv += ret;
	if (argc > 1)
		secs = atof(argv[1]);
	if (argc > 2 && strcmp(argv[2], "leak") == 0)
		leak = 1;

	if (rte_eal_process_type() == RTE_PROC_PRIMARY)
		run_primary(secs);
	else
		run_secondary(secs, leak);
	rte_eal_cleanup();
	return 0;
}
