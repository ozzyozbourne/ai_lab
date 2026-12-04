/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 22: layout_lab.c - struct layout and working-set size.
 *
 * Part 1, hot/cold layout. A flow table holds one 128-byte record per flow
 * (two cache lines). Per packet the fast path touches only five "hot" fields
 * (pkts, bytes, last_seen, next_hop, flags); the rest (a description string,
 * creation time, debugging counters) is "cold". Two layouts of the SAME
 * fields are compared:
 *
 *   struct flow_mixed  hot fields scattered over both cache lines
 *   struct flow_hot    hot fields packed into the first 64 bytes
 *
 * For each layout we run two loops over a random sequence of flows:
 *   "hash+update"  rte_hash_lookup_bulk() of the 5-tuple, then update the record
 *   "update only"  the record index is already known (isolates the layout)
 * and we do it for a small table (16 Ki flows, records fit in L2) and a big
 * one (1 Mi flows, 128 MB of records, far bigger than L2).
 *
 * Part 2, working-set sweep. A random pointer chase (every load depends on
 * the previous one, so nothing overlaps) over buffers from 32 KB to 256 MB
 * shows the latency ladder: L1 -> L2 -> LLC -> DRAM (+ TLB misses: this run
 * uses 4 KB pages because of --no-huge).
 *
 * Every number is the median of 5 runs with min and max.
 *
 *   ./layout_lab -l 0 --no-pci --no-huge -m 512 --file-prefix=ch22-lay [-- --quick]
 *   (run.sh prints both layouts with: gdb -batch -ex 'ptype /o struct flow_mixed')
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <math.h>

#include <rte_eal.h>
#include <rte_common.h>
#include <rte_cycles.h>
#include <rte_malloc.h>
#include <rte_random.h>
#include <rte_hash.h>
#include <rte_hash_crc.h>
#include <rte_lcore.h>
#include <rte_errno.h>

#include "ch22_stats.h"

/* ---- the two layouts: same fields, different order -------------------- */

/* Fields in "declaration order of whoever added them": hot ones end up on
 * both cache lines, so every update touches 2 lines. */
struct flow_mixed {
	uint64_t pkts;            /* HOT  line 0 */
	char     descr[40];       /* cold */
	uint64_t created_tsc;     /* cold */
	uint32_t owner_id;        /* cold */
	uint32_t flags;           /* HOT  line 0 (offset 60) */
	uint64_t bytes;           /* HOT  line 1 (offset 64) */
	uint64_t dbg_counters[4]; /* cold */
	uint64_t dbg_last;        /* cold */
	uint32_t next_hop;        /* HOT  line 1 */
	uint32_t pad;
	uint64_t last_seen;       /* HOT  line 1 */
} __rte_cache_aligned;

/* Hot fields first, all in line 0; cold fields after them in line 1. */
struct flow_hot {
	/* --- cache line 0: everything the fast path touches --- */
	uint64_t pkts;
	uint64_t bytes;
	uint64_t last_seen;
	uint32_t next_hop;
	uint32_t flags;
	uint64_t dbg_counters[4]; /* cold, but it fills line 0 exactly */
	/* --- cache line 1: slow path / debugging only --- */
	char     descr[40] __rte_cache_aligned;
	uint64_t created_tsc;
	uint32_t owner_id;
	uint32_t pad;
	uint64_t dbg_last;
} __rte_cache_aligned;

/* Both layouts must have the same size, or the comparison is unfair. */
_Static_assert(sizeof(struct flow_mixed) == 128, "flow_mixed is 2 lines");
_Static_assert(sizeof(struct flow_hot) == 128, "flow_hot is 2 lines");

struct flow_key {            /* IPv4 5-tuple padded to 16 bytes */
	uint32_t sip, dip;
	uint16_t sport, dport;
	uint8_t  proto, pad[3];
};

#define BURST 32

static struct rte_hash *
make_hash(uint32_t n, uint32_t cap, struct flow_key *keys, int32_t *pos_of)
{
	struct rte_hash_parameters p = {
		.name = "ch22_flows",
		.entries = cap,  /* 25% headroom: cuckoo buckets fill unevenly */
		.key_len = sizeof(struct flow_key),
		.hash_func = rte_hash_crc,
		.socket_id = (int)rte_socket_id(),
	};
	struct rte_hash *h = rte_hash_create(&p);
	uint32_t i;

	if (h == NULL)
		rte_exit(EXIT_FAILURE, "rte_hash_create(%u): %s\n", n,
			 rte_strerror(rte_errno));
	for (i = 0; i < n; i++) {
		keys[i] = (struct flow_key){
			.sip = (uint32_t)rte_rand(), .dip = (uint32_t)rte_rand(),
			.sport = (uint16_t)i, .dport = (uint16_t)(i >> 16),
			.proto = 17,
		};
		/* the returned position is a unique index < n: use it to
		 * index the record array (no pointer stored in the hash) */
		pos_of[i] = rte_hash_add_key(h, &keys[i]);
		if (pos_of[i] < 0)
			rte_exit(EXIT_FAILURE, "add_key %u failed\n", i);
	}
	return h;
}

/* The per-packet work, identical for both layouts (macro = same code). */
#define UPDATE(r, len, now, acc) do {          \
	(r)->pkts++;                           \
	(r)->bytes += (len);                   \
	(r)->last_seen = (now);                \
	(acc) += (r)->next_hop ^ (r)->flags;   \
} while (0)

#define DEFINE_RUN(T)                                                        \
/* hash lookup (bulk of 32) + record update; returns cycles per packet */    \
static double                                                                \
run_hash_##T(struct rte_hash *h, const struct flow_key *q, uint32_t nq,     \
	     struct T *rec)                                                  \
{                                                                            \
	const void *kp[BURST];                                               \
	int32_t pos[BURST];                                                  \
	uint64_t acc = 0, t0 = rte_rdtsc_precise();                          \
	uint32_t i, j;                                                       \
	for (i = 0; i + BURST <= nq; i += BURST) {                           \
		for (j = 0; j < BURST; j++)                                  \
			kp[j] = &q[i + j];                                   \
		rte_hash_lookup_bulk(h, kp, BURST, pos);                     \
		for (j = 0; j < BURST; j++)                                  \
			UPDATE(&rec[pos[j]], 64 + j, t0, acc);               \
	}                                                                    \
	keep(acc);                                                           \
	return (double)(rte_rdtsc_precise() - t0) / nq;                      \
}                                                                            \
/* the index is already known: only the record access is measured */       \
static double                                                                \
run_idx_##T(const uint32_t *idx, uint32_t nq, struct T *rec)                 \
{                                                                            \
	uint64_t acc = 0, t0 = rte_rdtsc_precise();                          \
	uint32_t i;                                                          \
	for (i = 0; i < nq; i++)                                             \
		UPDATE(&rec[idx[i]], 64, t0, acc);                           \
	keep(acc);                                                           \
	return (double)(rte_rdtsc_precise() - t0) / nq;                      \
}

DEFINE_RUN(flow_mixed)
DEFINE_RUN(flow_hot)

static void
print_row(const char *what, const char *layout, const double *v)
{
	struct stat5 s = stats5(v, NRUNS);

	printf("  %-12s %-11s %8.1f %8.1f %8.1f   %6.1f ns\n", what, layout,
	       s.med, s.min, s.max, cyc2ns(s.med));
}

static void
layout_experiment(uint32_t nflows, uint32_t nq)
{
	struct flow_key *keys = malloc(sizeof(*keys) * nflows);
	struct flow_key *q = malloc(sizeof(*q) * nq);
	int32_t *pos_of = malloc(sizeof(*pos_of) * nflows);
	uint32_t *idx = malloc(sizeof(*idx) * nq);
	uint32_t cap = nflows + nflows / 4;    /* positions are < cap */
	struct rte_hash *h;
	double v[4][NRUNS];
	uint32_t i;
	int r;

	if (keys == NULL || q == NULL || pos_of == NULL || idx == NULL)
		rte_exit(EXIT_FAILURE, "layout_experiment: out of memory\n");
	h = make_hash(nflows, cap, keys, pos_of);
	/* query stream: random flows, stored contiguously (sequential reads) */
	for (i = 0; i < nq; i++) {
		uint32_t k = (uint32_t)rte_rand_max(nflows);
		q[i] = keys[k];
		idx[i] = (uint32_t)pos_of[k];
	}

	printf("\n%u flows, records %u KB per layout, %u lookups per run\n",
	       nflows, (unsigned int)(cap * 128ULL / 1024), nq);
	printf("  %-12s %-11s %8s %8s %8s   (median)\n", "loop", "layout",
	       "cyc/pkt", "min", "max");

	/* one layout allocated at a time keeps the -m 512 budget */
	{
		struct flow_mixed *m = rte_zmalloc("mixed", sizeof(*m) * cap,
						   RTE_CACHE_LINE_SIZE);
		if (m == NULL)
			rte_exit(EXIT_FAILURE, "no memory for flow_mixed\n");
		run_idx_flow_mixed(idx, nq, m);                 /* warm-up */
		for (r = 0; r < NRUNS; r++) {
			v[0][r] = run_hash_flow_mixed(h, q, nq, m);
			v[1][r] = run_idx_flow_mixed(idx, nq, m);
		}
		rte_free(m);
	}
	{
		struct flow_hot *m = rte_zmalloc("hot", sizeof(*m) * cap,
						 RTE_CACHE_LINE_SIZE);
		if (m == NULL)
			rte_exit(EXIT_FAILURE, "no memory for flow_hot\n");
		run_idx_flow_hot(idx, nq, m);                   /* warm-up */
		for (r = 0; r < NRUNS; r++) {
			v[2][r] = run_hash_flow_hot(h, q, nq, m);
			v[3][r] = run_idx_flow_hot(idx, nq, m);
		}
		rte_free(m);
	}
	print_row("hash+update", "flow_mixed", v[0]);
	print_row("hash+update", "flow_hot", v[2]);
	print_row("update only", "flow_mixed", v[1]);
	print_row("update only", "flow_hot", v[3]);

	rte_hash_free(h);
	free(keys); free(q); free(pos_of); free(idx);
}

/* ---- Part 2: dependent pointer chase over a buffer of 'bytes' --------- */
struct line {
	uint64_t next;                     /* index of the next line */
	uint64_t pad[7];
};

static double
chase(const struct line *buf, uint64_t steps)
{
	uint64_t i, p = 0, t0;

	t0 = rte_rdtsc_precise();
	for (i = 0; i < steps; i++)
		p = buf[p].next;           /* the next address needs this load */
	keep(p);
	return (double)(rte_rdtsc_precise() - t0) / steps;
}

static void
sweep(uint64_t max_bytes)
{
	struct line *buf = rte_malloc("sweep", max_bytes, RTE_CACHE_LINE_SIZE);
	uint64_t bytes;

	if (buf == NULL)
		rte_exit(EXIT_FAILURE, "no memory for the %" PRIu64 " MB sweep\n",
			 max_bytes >> 20);
	printf("\nWorking-set sweep: random dependent loads, 64 B lines, 4 KB pages (--no-huge)\n");
	printf("  %10s %9s %8s %8s   %s\n", "size", "ns/load", "min", "max", "(bar: log scale)");
	for (bytes = 32 << 10; bytes <= max_bytes; bytes <<= 1) {
		uint64_t n = bytes / sizeof(struct line), i;
		uint64_t steps = n * 4 < (2u << 20) ? (2u << 20) : n * 2;
		double v[NRUNS];
		struct stat5 s;
		int r;

		/* Sattolo's algorithm: one random cycle through all n lines,
		 * so the hardware prefetcher cannot guess the next address */
		for (i = 0; i < n; i++)
			buf[i].next = i;
		for (i = n - 1; i > 0; i--) {
			uint64_t j = rte_rand_max(i), t = buf[i].next;
			buf[i].next = buf[j].next;
			buf[j].next = t;
		}
		chase(buf, n);                              /* warm-up */
		for (r = 0; r < NRUNS; r++)
			v[r] = cyc2ns(chase(buf, steps));
		s = stats5(v, NRUNS);
		if (bytes < (1 << 20))
			printf("  %7" PRIu64 " KB", bytes >> 10);
		else
			printf("  %7" PRIu64 " MB", bytes >> 20);
		printf(" %9.2f %8.2f %8.2f   ", s.med, s.min, s.max);
		/* bar length ~ 8*log2(ns): each step of the ladder is visible */
		for (i = 0; i < (uint64_t)(8 * log2(s.med)) && i < 64; i++)
			putchar('#');
		putchar('\n');
	}
	rte_free(buf);
}

int
main(int argc, char **argv)
{
	int quick;

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	quick = argc > 1 && strstr(argv[argc - 1], "quick") != NULL;

	printf("layout_lab: TSC %.3f GHz, RTE_CACHE_LINE_SIZE=%d, "
	       "sizeof(flow_mixed)=%zu sizeof(flow_hot)=%zu\n",
	       rte_get_tsc_hz() / 1e9, RTE_CACHE_LINE_SIZE,
	       sizeof(struct flow_mixed), sizeof(struct flow_hot));
	printf("hot fields: mixed at offsets %zu,%zu,%zu,%zu,%zu  hot at %zu,%zu,%zu,%zu,%zu\n",
	       offsetof(struct flow_mixed, pkts), offsetof(struct flow_mixed, flags),
	       offsetof(struct flow_mixed, bytes), offsetof(struct flow_mixed, next_hop),
	       offsetof(struct flow_mixed, last_seen),
	       offsetof(struct flow_hot, pkts), offsetof(struct flow_hot, bytes),
	       offsetof(struct flow_hot, last_seen), offsetof(struct flow_hot, next_hop),
	       offsetof(struct flow_hot, flags));

	layout_experiment(16 * 1024, 2 * 1024 * 1024);
	layout_experiment(quick ? 256 * 1024 : 1024 * 1024, 2 * 1024 * 1024);
	sweep(quick ? (32ULL << 20) : (256ULL << 20));

	rte_eal_cleanup();
	return 0;
}
