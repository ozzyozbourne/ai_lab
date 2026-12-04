/* SPDX-License-Identifier: BSD-3-Clause
 *
 * route_update_rcu.c - change routes while another lcore is looking them up.
 *
 * Writer (main lcore): forever add and delete 10.0.k.128/25 (k = 0..63) on
 *   top of the permanent routes 10.0.k.0/24. Every /25 add allocates a tbl8
 *   group, every delete frees it. The LPM has only 4 tbl8 groups, so a freed
 *   group is reused for a different k almost immediately.
 * Reader (lcore 1): looks up 10.0.k.x (x >= 128). The only correct answers
 *   are 1000+k (the /24) or 2000+k (the /25). Anything else is a lookup that
 *   followed tbl24 into a tbl8 group which was freed and reused meanwhile.
 *
 * To make the race visible in a short run, the reader performs the same two
 * reads as rte_lpm_lookup() (tbl24, then tbl8) with a short pause in
 * between: the "slow reader". Real lookups have the same window, only
 * narrower.
 *
 * Modes (application argument after "--"):
 *   none : no RCU. tbl8 groups are freed at once.        -> wrong answers
 *   none-real : no RCU, and the reader calls the real rte_lpm_lookup()
 *   dq   : rte_lpm_rcu_qsbr_add(), RTE_LPM_QSBR_MODE_DQ:  freed groups wait
 *          in a defer queue until the reader reports quiescent.
 *   sync : RTE_LPM_QSBR_MODE_SYNC: delete blocks until the reader is
 *          quiescent (rte_rcu_qsbr_synchronize).
 *   fib-dq : the same workload on an rte_fib (DIR24_8, 4 tbl8 groups) with
 *          rte_fib_rcu_qsbr_add(), RTE_FIB_QSBR_MODE_DQ; the reader calls
 *          the real rte_fib_lookup_bulk(). rte_fib_rcu_qsbr_add() is an
 *          experimental API in 26.11, hence -DALLOW_EXPERIMENTAL_API.
 *
 * Run: ./route_update_rcu -l 0-1 --no-pci --no-huge -m 256 --file-prefix=ch18-rcu -- dq
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_lcore.h>
#include <rte_launch.h>
#include <rte_ip.h>
#include <rte_lpm.h>
#include <rte_fib.h>
#include <rte_errno.h>
#include <rte_rcu_qsbr.h>
#include <rte_malloc.h>
#include <rte_cycles.h>
#include <rte_random.h>
#include <rte_pause.h>
#include <rte_stdatomic.h>

#define NB_K       64
#define RUN_SEC    2
#define BATCH      64         /* lookups between two quiescent reports */
#define SLOW_PAUSE 64         /* rte_pause() calls between the two reads */

static struct rte_lpm *lpm;
static struct rte_rcu_qsbr *qsv;          /* NULL in mode "none" */
static RTE_ATOMIC(int) stop;
static int real_lookup;                   /* mode "none-real": rte_lpm_lookup() */
static struct rte_fib *fib;              /* mode "fib-dq" only */

struct reader_stats { uint64_t lookups, ok24, ok25, wrong, miss; };
static struct reader_stats rs;

/* rte_lpm_lookup(), split into its two loads, with a pause in between. */
static int slow_lookup(uint32_t ip, uint32_t *nh)
{
	struct rte_lpm_tbl_entry e;
	e.val = rte_atomic_load_explicit(&lpm->tbl24[ip >> 8].val,
					 rte_memory_order_relaxed);
	if (e.valid && e.valid_group) {
		for (int i = 0; i < SLOW_PAUSE; i++)   /* widen the race window */
			rte_pause();
		uint32_t idx = e.next_hop * RTE_LPM_TBL8_GROUP_NUM_ENTRIES + (ip & 0xff);
		e.val = rte_atomic_load_explicit(&lpm->tbl8[idx].val,
						 rte_memory_order_relaxed);
	}
	*nh = e.next_hop;
	return e.valid ? 0 : -ENOENT;
}

static int reader(void *arg __rte_unused)
{
	const unsigned int tid = 0;               /* our RCU thread id */
	if (qsv != NULL) {
		rte_rcu_qsbr_thread_register(qsv, tid);
		rte_rcu_qsbr_thread_online(qsv, tid);
	}
	while (!rte_atomic_load_explicit(&stop, rte_memory_order_relaxed)) {
		for (int i = 0; i < BATCH; i++) {
			uint32_t k = rte_rand() % NB_K, nh;
			uint32_t ip = RTE_IPV4(10, 0, k, 128 + rte_rand() % 128);
			rs.lookups++;
			int r;
			if (fib != NULL) {
				uint64_t nh64;   /* default_nh 0 = no route */
				rte_fib_lookup_bulk(fib, &ip, &nh64, 1);
				nh = (uint32_t)nh64;
				r = nh64 == 0 ? -ENOENT : 0;
			} else
				r = real_lookup ? rte_lpm_lookup(lpm, ip, &nh)
						: slow_lookup(ip, &nh);
			if (r != 0)
				rs.miss++;                    /* the /24 always exists! */
			else if (nh == 1000 + k)
				rs.ok24++;
			else if (nh == 2000 + k)
				rs.ok25++;
			else
				rs.wrong++;                   /* another k's route */
		}
		/* "I hold no references into the LPM tables right now" */
		if (qsv != NULL)
			rte_rcu_qsbr_quiescent(qsv, tid);
	}
	if (qsv != NULL) {
		rte_rcu_qsbr_thread_offline(qsv, tid);
		rte_rcu_qsbr_thread_unregister(qsv, tid);
	}
	return 0;
}

int main(int argc, char **argv)
{
	int ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	const char *mode = argc - ret > 1 ? argv[ret + 1] : "dq";
	if (rte_lcore_count() < 2)
		rte_exit(EXIT_FAILURE, "need 2 lcores (-l 0-1)\n");

	struct rte_lpm_config lc = { .max_rules = 256, .number_tbl8s = 4 };
	lpm = rte_lpm_create("ch18_rcu", SOCKET_ID_ANY, &lc);
	if (lpm == NULL)
		rte_exit(EXIT_FAILURE, "rte_lpm_create failed\n");
	for (uint32_t k = 0; k < NB_K; k++)
		rte_lpm_add(lpm, RTE_IPV4(10, 0, k, 0), 24, 1000 + k);

	real_lookup = strcmp(mode, "none-real") == 0;
	if (strcmp(mode, "fib-dq") == 0) {
		/* same routes in a FIB: 4-byte next hops, 4 tbl8 groups */
		struct rte_fib_conf fc = { .type = RTE_FIB_DIR24_8, .default_nh = 0,
			.max_routes = 256,
			.dir24_8 = { .nh_sz = RTE_FIB_DIR24_8_4B, .num_tbl8 = 4 } };
		fib = rte_fib_create("ch18_rcu_fib", SOCKET_ID_ANY, &fc);
		if (fib == NULL)
			rte_exit(EXIT_FAILURE, "rte_fib_create: %s\n", rte_strerror(rte_errno));
		for (uint32_t k = 0; k < NB_K; k++)
			rte_fib_add(fib, RTE_IPV4(10, 0, k, 0), 24, 1000 + k);
		size_t sz = rte_rcu_qsbr_get_memsize(1);
		qsv = rte_zmalloc("ch18_qsbr", sz, RTE_CACHE_LINE_SIZE);
		if (qsv == NULL)
			rte_exit(EXIT_FAILURE, "rte_zmalloc(qsbr) failed\n");
		rte_rcu_qsbr_init(qsv, 1);
		struct rte_fib_rcu_config frc = {
			.v = qsv,
			.mode = RTE_FIB_QSBR_MODE_DQ,
			/* dq_size, reclaim_thd, reclaim_max: 0 = library defaults */
		};
		ret = rte_fib_rcu_qsbr_add(fib, &frc);   /* experimental API */
		if (ret != 0)
			rte_exit(EXIT_FAILURE, "rte_fib_rcu_qsbr_add: %s\n", rte_strerror(-ret));
	} else if (strncmp(mode, "none", 4) != 0) {
		/* one reader thread -> QSBR variable sized for 1 thread */
		size_t sz = rte_rcu_qsbr_get_memsize(1);
		qsv = rte_zmalloc("ch18_qsbr", sz, RTE_CACHE_LINE_SIZE);
		if (qsv == NULL)
			rte_exit(EXIT_FAILURE, "rte_zmalloc(qsbr) failed\n");
		rte_rcu_qsbr_init(qsv, 1);
		struct rte_lpm_rcu_config rc = {
			.v = qsv,
			.mode = strcmp(mode, "sync") == 0 ? RTE_LPM_QSBR_MODE_SYNC
							  : RTE_LPM_QSBR_MODE_DQ,
			/* dq_size, reclaim_thd, reclaim_max: 0 = library defaults */
		};
		if (rte_lpm_rcu_qsbr_add(lpm, &rc) != 0)
			rte_exit(EXIT_FAILURE, "rte_lpm_rcu_qsbr_add failed\n");
	}
	if (fib != NULL)
		printf("mode=%s: rte_fib DIR24_8, 4 tbl8 groups, %d /24 routes, reader uses "
		       "rte_fib_lookup_bulk(), %d s\n", mode, NB_K, RUN_SEC);
	else if (real_lookup)
		printf("mode=%s: 4 tbl8 groups, %d /24 routes, reader uses rte_lpm_lookup(), %d s\n",
		       mode, NB_K, RUN_SEC);
	else
		printf("mode=%s: 4 tbl8 groups, %d /24 routes, reader pauses %d x rte_pause() "
		       "between its two reads, %d s\n", mode, NB_K, SLOW_PAUSE, RUN_SEC);

	unsigned int rd = rte_get_next_lcore(-1, 1, 0);
	rte_eal_remote_launch(reader, NULL, rd);

	uint64_t adds = 0, dels = 0, enospc = 0, k = 0;
	uint64_t end = rte_get_timer_cycles() + RUN_SEC * rte_get_timer_hz();
	uint64_t t0 = rte_rdtsc();
	while (rte_get_timer_cycles() < end) {
		uint32_t kk = k++ % NB_K;
		int r = fib != NULL ?
			rte_fib_add(fib, RTE_IPV4(10, 0, kk, 128), 25, 2000 + kk) :
			rte_lpm_add(lpm, RTE_IPV4(10, 0, kk, 128), 25, 2000 + kk);
		if (r == -ENOSPC) {        /* all groups busy or waiting for readers */
			enospc++;
			continue;
		}
		adds++;
		if ((fib != NULL ? rte_fib_delete(fib, RTE_IPV4(10, 0, kk, 128), 25) :
				   rte_lpm_delete(lpm, RTE_IPV4(10, 0, kk, 128), 25)) == 0)
			dels++;
	}
	uint64_t wcyc = rte_rdtsc() - t0;
	rte_atomic_store_explicit(&stop, 1, rte_memory_order_relaxed);
	rte_eal_mp_wait_lcore();

	printf("  writer: %" PRIu64 " add+delete pairs (%.0f cycles per pair), %" PRIu64
	       " adds refused with -ENOSPC\n", dels, (double)wcyc / (adds ? adds : 1), enospc);
	printf("  reader: %" PRIu64 " lookups: %" PRIu64 " via /24, %" PRIu64 " via /25, "
	       "%" PRIu64 " WRONG next hop, %" PRIu64 " false MISS\n",
	       rs.lookups, rs.ok24, rs.ok25, rs.wrong, rs.miss);
	printf("  verdict: %s\n", rs.wrong + rs.miss == 0 ? "every answer was correct"
		: "readers saw a recycled tbl8 group");

	rte_lpm_free(lpm);
	rte_fib_free(fib);      /* NULL-safe */
	rte_free(qsv);
	rte_eal_cleanup();
	return 0;
}
