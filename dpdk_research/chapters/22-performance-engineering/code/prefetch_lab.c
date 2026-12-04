/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 22: prefetch_lab.c - how far ahead should you prefetch?
 *
 * The loop mimics a packet-processing fast path: for packet i we read one
 * 64-byte table entry at a random index (a flow record, a next hop...),
 * then do a short chain of dependent arithmetic on it (the "work").
 *
 *     for i in 0..N-1:
 *         if d > 0: rte_prefetch0(&table[idx[i + d]])   <- ask for a future line
 *         x = table[idx[i]]                             <- the real load
 *         x = work(x)                                   <- ~30 dependent cycles
 *
 * With d = 0 every load misses and the core waits; the out-of-order window
 * hides only a few misses because 'work' fills it. With a good distance
 * the line is already in L1 when we need it. With a huge distance the
 * prefetched line is evicted again before use (the right arm of the "U").
 *
 * Run it twice: --no-huge (4 KB pages: every random access also misses the
 * TLB) and with hugepages (2 MB pages: the table fits in a few TLB entries).
 *
 *   ./prefetch_lab -l 0 --no-pci --no-huge -m 256 --file-prefix=ch22-pf  -- [--mb 64] [--work 8]
 *   ./prefetch_lab -l 0 --no-pci -m 128         --file-prefix=ch22-pf2 -- [--mb 64]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <getopt.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_common.h>
#include <rte_cycles.h>
#include <rte_malloc.h>
#include <rte_random.h>
#include <rte_prefetch.h>
#include <rte_memory.h>

#include "ch22_stats.h"

struct elem {
	uint64_t v[8];                     /* exactly one cache line */
} __rte_cache_aligned;

enum pf_kind { PF0, PF1, PF2, PFNT };
static const char *const pf_name[] = {
	"rte_prefetch0", "rte_prefetch1", "rte_prefetch2", "prefetch_non_temporal"
};

static unsigned int work_iters = 8;

/* A dependent chain: each step needs the previous result (~4 cycles each). */
static inline uint64_t
work(uint64_t x)
{
	unsigned int k;

	for (k = 0; k < work_iters; k++)
		x = (x * 0x9E3779B97F4A7C15ULL) ^ (x >> 29);
	return x;
}

static inline void
prefetch(enum pf_kind k, const void *p)
{
	switch (k) {
	case PF0: rte_prefetch0(p); break;          /* into all cache levels */
	case PF1: rte_prefetch1(p); break;          /* L2 and below */
	case PF2: rte_prefetch2(p); break;          /* L3 and below */
	case PFNT: rte_prefetch_non_temporal(p); break; /* minimise pollution */
	}
}

/* Returns cycles per element. 'n' indices, prefetch distance 'd'. */
static double
gather(const struct elem *tab, const uint32_t *idx, uint32_t n,
       uint32_t d, enum pf_kind kind)
{
	uint64_t acc = 0, t0 = rte_rdtsc_precise();
	uint32_t i;

	if (d == 0) {
		for (i = 0; i < n; i++)
			acc += work(tab[idx[i]].v[i & 7]);
	} else {
		for (i = 0; i < n; i++) {
			if (likely(i + d < n))
				prefetch(kind, &tab[idx[i + d]]);
			acc += work(tab[idx[i]].v[i & 7]);
		}
	}
	keep(acc);
	return (double)(rte_rdtsc_precise() - t0) / n;
}

static struct stat5
measure(const struct elem *tab, const uint32_t *idx, uint32_t n,
	uint32_t d, enum pf_kind kind)
{
	double v[NRUNS];
	int r;

	gather(tab, idx, n / 4, d, kind);           /* warm-up */
	for (r = 0; r < NRUNS; r++)
		v[r] = gather(tab, idx, n, d, kind);
	return stats5(v, NRUNS);
}

int
main(int argc, char **argv)
{
	static const struct option lopts[] = {
		{"mb", required_argument, NULL, 'm'},
		{"work", required_argument, NULL, 'w'},
		{NULL, 0, NULL, 0}
	};
	static const uint32_t dist[] = {0, 1, 2, 4, 8, 12, 16, 24, 32, 64,
					256, 1024, 4096, 16384, 65536};
	uint64_t mb = 64, nel, i;
	uint32_t n = 2u << 20, *idx, best_d = 0;
	double best = 1e18, base = 0;
	struct elem *tab;
	int ret, opt;
	unsigned int k;

	ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	while ((opt = getopt_long(argc, argv, "", lopts, NULL)) != -1) {
		if (opt == 'm')
			mb = strtoull(optarg, NULL, 0);
		else if (opt == 'w')
			work_iters = atoi(optarg);
		else
			rte_exit(EXIT_FAILURE, "usage: [--mb N] [--work N]\n");
	}

	nel = (mb << 20) / sizeof(struct elem);
	tab = rte_malloc("pf_table", nel * sizeof(struct elem), RTE_CACHE_LINE_SIZE);
	idx = malloc(sizeof(*idx) * n);            /* read sequentially: libc is fine */
	if (tab == NULL || idx == NULL)
		rte_exit(EXIT_FAILURE, "cannot allocate %" PRIu64 " MB table\n", mb);
	for (i = 0; i < nel; i++)
		tab[i].v[0] = i;                    /* touch every page */
	for (i = 0; i < n; i++)
		idx[i] = (uint32_t)rte_rand_max(nel);

	printf("prefetch_lab: table %" PRIu64 " MB (%" PRIu64 " lines), %u random reads, "
	       "work=%u dependent steps, pages: %s\n", mb, nel, n, work_iters,
	       rte_eal_has_hugepages() ? "hugepages (2 MB)" : "4 KB (--no-huge)");
	printf("%9s %10s %8s %8s %9s  %s\n", "distance", "cyc/elem", "min", "max",
	       "vs d=0", "(median of 5)");
	for (k = 0; k < RTE_DIM(dist); k++) {
		struct stat5 s = measure(tab, idx, n, dist[k], PF0);
		int bar;

		if (k == 0)
			base = s.med;
		if (s.med < best) {
			best = s.med;
			best_d = dist[k];
		}
		printf("%9u %10.1f %8.1f %8.1f %8.2fx  ", dist[k], s.med, s.min,
		       s.max, base / s.med);
		for (bar = 0; bar < (int)(s.med / 4) && bar < 50; bar++)
			putchar('#');
		putchar('\n');
	}
	printf("best distance %u: %.1f cycles/elem (%.2fx faster than no prefetch)\n",
	       best_d, best, base / best);

	printf("\nprefetch flavours at distance %u:\n", best_d ? best_d : 16);
	for (k = PF0; k <= PFNT; k++) {
		struct stat5 s = measure(tab, idx, n, best_d ? best_d : 16, k);

		printf("  %-22s %8.1f cyc/elem (min %.1f, max %.1f)\n", pf_name[k],
		       s.med, s.min, s.max);
	}

	rte_free(tab);
	free(idx);
	rte_eal_cleanup();
	return 0;
}
