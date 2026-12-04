/* SPDX-License-Identifier: BSD-3-Clause
 *
 * hash_rcu.c - Chapter 17: a lock-free rte_hash with one writer, two
 * readers, and RCU (QSBR, chapter 14) deciding when memory may be reused.
 *
 * The table maps a 4-byte flow id to a pointer to a 'struct flow' that the
 * application allocates with rte_malloc(). Readers on lcores 1 and 2 call
 * rte_hash_lookup_data() and then READ the struct they got back, checking
 * a magic word and the id stored inside it. The writer on the main lcore
 * keeps adding, updating (replacing the data pointer) and deleting flows.
 *
 * Two modes:
 *   rcu     (default) RTE_HASH_EXTRA_FLAGS_RW_CONCURRENCY_LF plus
 *           rte_hash_rcu_qsbr_add() with a defer queue and a
 *           free_key_data_func. The hash library frees the key slot and
 *           calls our callback for the old data only after every reader has
 *           reported a quiescent state. Since 26.03 this also covers the old
 *           pointer replaced by rte_hash_add_key_data() on an existing key.
 *   unsafe  the same lock-free table, but the writer frees (and poisons)
 *           the struct right after delete/update and recycles the key slot
 *           at once with rte_hash_free_key_with_position(). A reader that
 *           is still holding the old pointer now reads freed memory.
 *
 * Run:  ./hash_rcu -l 0-2 --no-pci --no-huge -m 128 --file-prefix=ch17-rcu [-- unsafe]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>
#include <stdbool.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_lcore.h>
#include <rte_launch.h>
#include <rte_malloc.h>
#include <rte_cycles.h>
#include <rte_random.h>
#include <rte_pause.h>
#include <rte_stdatomic.h>
#include <rte_hash.h>
#include <rte_hash_crc.h>
#include <rte_rcu_qsbr.h>

#define KEYS        1024		/* flow ids 0..1023            */
#define ENTRIES     16384	/* live keys + slots waiting in the defer queue */
#define RUN_SECONDS 2
#define MAGIC_LIVE  0x11FEC0DEu
#define MAGIC_DEAD  0xDEADDEADu

struct flow {
	uint32_t magic;		/* MAGIC_LIVE while owned by the table */
	uint32_t id;		/* the key this struct was created for */
	uint64_t version;
};

static struct rte_hash *h;
static struct rte_rcu_qsbr *qsv;
static bool unsafe_mode;
static RTE_ATOMIC(bool) stop;

/* per-reader results (each reader writes only its own slot) */
struct __rte_cache_aligned reader_stats {
	uint64_t lookups, hits, bad;
};
static struct reader_stats rstats[RTE_MAX_LCORE];
static uint64_t freed_by_rcu;	/* only the writer thread runs callbacks */

static void poison_and_free(struct flow *f)
{
	f->magic = MAGIC_DEAD;	/* make a use-after-free visible */
	rte_free(f);
}

/* Called by the hash library once no reader can still see 'key_data'. */
static void free_flow_cb(void *p, void *key_data)
{
	(void)p;
	poison_and_free(key_data);
	freed_by_rcu++;
}

static struct flow *new_flow(uint32_t id, uint64_t version)
{
	struct flow *f = rte_malloc(NULL, sizeof(*f), 0);
	if (f == NULL)
		rte_exit(EXIT_FAILURE, "rte_malloc failed\n");
	f->magic = MAGIC_LIVE;
	f->id = id;
	f->version = version;
	return f;
}

static int reader(void *arg)
{
	unsigned int me = rte_lcore_id();
	struct reader_stats *st = &rstats[me];
	(void)arg;

	/* Register with the QSBR variable and go online (ch14). */
	rte_rcu_qsbr_thread_register(qsv, me);
	rte_rcu_qsbr_thread_online(qsv, me);

	while (!rte_atomic_load_explicit(&stop, rte_memory_order_relaxed)) {
		for (int i = 0; i < 32; i++) {
			uint32_t id = (uint32_t)rte_rand_max(KEYS);
			struct flow *f;
			st->lookups++;
			if (rte_hash_lookup_data(h, &id, (void **)&f) < 0)
				continue;
			st->hits++;
			/* Use the data a little while, as real code would. */
			uint32_t m1 = f->magic;
			for (int s = 0; s < 20; s++)
				rte_pause();
			if (m1 != MAGIC_LIVE || f->magic != MAGIC_LIVE || f->id != id)
				st->bad++;
		}
		/* No references into the table are held here: tell RCU. */
		rte_rcu_qsbr_quiescent(qsv, me);
	}

	rte_rcu_qsbr_thread_offline(qsv, me);
	rte_rcu_qsbr_thread_unregister(qsv, me);
	return 0;
}

int main(int argc, char **argv)
{
	int ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	unsafe_mode = (argc > 1 && strcmp(argv[1], "unsafe") == 0);
	if (rte_lcore_count() < 3)
		rte_exit(EXIT_FAILURE, "need 3 lcores: -l 0-2\n");

	struct rte_hash_parameters hp = {
		.name = "rcu_flows",
		.entries = ENTRIES,
		.key_len = sizeof(uint32_t),
		.hash_func = rte_hash_crc,
		/* Non-zero seed: with seed 0, CRC of the all-zero key (flow id 0)
		 * is 0, which trips the 26.11 update bug shown by zero_key.c. */
		.hash_func_init_val = 0x9e3779b9,
		.socket_id = (int)rte_socket_id(),
		/* Lock-free readers. Implies NO_FREE_ON_DEL: a delete does
		 * not recycle the key slot by itself. */
		.extra_flag = RTE_HASH_EXTRA_FLAGS_RW_CONCURRENCY_LF,
	};
	h = rte_hash_create(&hp);
	if (h == NULL)
		rte_exit(EXIT_FAILURE, "rte_hash_create: %s\n", rte_strerror(rte_errno));

	/* The QSBR variable, sized for every possible lcore id. */
	size_t sz = rte_rcu_qsbr_get_memsize(RTE_MAX_LCORE);
	qsv = rte_zmalloc("ch17_qsbr", sz, RTE_CACHE_LINE_SIZE);
	if (qsv == NULL || rte_rcu_qsbr_init(qsv, RTE_MAX_LCORE) != 0)
		rte_exit(EXIT_FAILURE, "QSBR init failed\n");

	if (!unsafe_mode) {
		struct rte_hash_rcu_config rc = {
			.v = qsv,
			.mode = RTE_HASH_QSBR_MODE_DQ,	/* defer queue */
			.dq_size = 0,			/* default: entries + 1 */
			.trigger_reclaim_limit = 64,	/* reclaim when 64 wait */
			.max_reclaim_size = 0,		/* default */
			.key_data_ptr = NULL,
			.free_key_data_func = free_flow_cb,
		};
		if (rte_hash_rcu_qsbr_add(h, &rc) != 0)
			rte_exit(EXIT_FAILURE, "rte_hash_rcu_qsbr_add: %s\n",
				 rte_strerror(rte_errno));
	}
	printf("mode: %s\n", unsafe_mode ?
	       "UNSAFE (free immediately, no RCU)" :
	       "RCU (rte_hash_rcu_qsbr_add, defer queue)");

	/* Pre-populate half of the key space. */
	for (uint32_t id = 0; id < KEYS; id += 2)
		rte_hash_add_key_data(h, &id, new_flow(id, 0));

	rte_atomic_store_explicit(&stop, false, rte_memory_order_relaxed);
	unsigned int lc;
	RTE_LCORE_FOREACH_WORKER(lc)
		rte_eal_remote_launch(reader, NULL, lc);

	uint64_t adds = 0, updates = 0, dels = 0, enospc = 0, ver = 1;
	uint64_t end = rte_get_timer_cycles() + RUN_SECONDS * rte_get_timer_hz();
	while (rte_get_timer_cycles() < end) {
		uint32_t id = (uint32_t)rte_rand_max(KEYS);
		struct flow *old;
		int32_t p = rte_hash_lookup_data(h, &id, (void **)&old);

		if (p < 0) {			/* absent: add it */
			struct flow *f = new_flow(id, ver++);
			if (rte_hash_add_key_data(h, &id, f) < 0) {
				/* Every free slot may be parked in the defer
				 * queue, waiting for a reader to report. */
				enospc++;
				rte_free(f);
			} else {
				adds++;
			}
		} else if (rte_rand() & 1) {	/* present: replace the data */
			rte_hash_add_key_data(h, &id, new_flow(id, ver++));
			updates++;
			/* With RCU + free_key_data_func, the library deferred
			 * 'old' itself. Without it, freeing now is a bug. */
			if (unsafe_mode)
				poison_and_free(old);
		} else {			/* present: delete it */
			int32_t pos = rte_hash_del_key(h, &id);
			dels++;
			if (unsafe_mode) {
				poison_and_free(old);
				/* LF tables keep the slot until we free it */
				rte_hash_free_key_with_position(h, pos);
			}
			/* RCU mode: the slot and 'old' go to the defer queue,
			 * free_flow_cb() runs after a grace period. */
		}
	}

	rte_atomic_store_explicit(&stop, true, rte_memory_order_relaxed);
	rte_eal_mp_wait_lcore();

	unsigned int freed = 0, pending = 0, avail = 0;
	if (!unsafe_mode) {
		/* All readers are offline now: drain the defer queue. Each
		 * call frees at most max_reclaim_size entries. */
		unsigned int f1;
		do {
			if (rte_hash_rcu_qsbr_dq_reclaim(h, &f1, &pending, &avail) != 0)
				break;
			freed += f1;
		} while (pending > 0 && f1 > 0);
	}

	printf("writer: %" PRIu64 " adds, %" PRIu64 " updates, %" PRIu64
	       " deletes, %" PRIu64 " -ENOSPC, %d keys left\n",
	       adds, updates, dels, enospc, rte_hash_count(h));
	uint64_t bad = 0;
	RTE_LCORE_FOREACH_WORKER(lc) {
		printf("reader lcore %u: %" PRIu64 " lookups, %" PRIu64
		       " hits, %" PRIu64 " saw freed/reused data\n", lc,
		       rstats[lc].lookups, rstats[lc].hits, rstats[lc].bad);
		bad += rstats[lc].bad;
	}
	if (!unsafe_mode)
		printf("RCU: free_key_data_func ran %" PRIu64 " times "
		       "(final drain freed %u, %u still pending)\n",
		       freed_by_rcu, freed, pending);
	printf("result: %s\n", bad == 0 ? "0 errors" : "USE-AFTER-FREE DETECTED");

	/* free the data of the flows that are still in the table */
	uint32_t it = 0;
	const void *k;
	void *d;
	while (rte_hash_iterate(h, &k, &d, &it) >= 0)
		rte_free(d);
	rte_hash_free(h);
	rte_free(qsv);
	rte_eal_cleanup();
	return 0;
}
