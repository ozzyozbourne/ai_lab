/* SPDX-License-Identifier: BSD-3-Clause
 *
 * lpm_fib.c - one routing table, three libraries: rte_lpm, rte_fib, rte_rib.
 *
 *   1. Install the same 1000 random IPv4 routes in an LPM (DIR-24-8),
 *      a FIB (DIR24_8 with 4-byte next hops) and a RIB (binary tree), and
 *      check that 1M lookups give identical answers.
 *   2. A miss: LPM returns -ENOENT, FIB returns default_nh, RIB returns NULL.
 *   3. The FIB keeps its own RIB (rte_fib_get_rib): walk it with get_nxt.
 *   0. Memory: heap bytes used by each table type (LPM, FIB 1/2/4/8 B,
 *      LPM6, FIB6 TRIE, RIB), measured first while the heap is empty.
 *   5. Lookup cost in TSC cycles, median/min/max of 5 runs, for
 *      single, bulk, x4 and the FIB lookup variants.
 *
 * Usage (application option after "--"):
 *   ./lpm_fib -l 0 --no-pci --no-huge -m 256 --file-prefix=ch18-lpm
 *   ./lpm_fib -l 0 --no-pci --no-huge -m 256 --file-prefix=ch18-lpm \
 *             --force-max-simd-bitwidth=512 -- perf     (timings only)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_ip.h>
#include <rte_ip6.h>
#include <rte_lpm.h>
#include <rte_lpm6.h>
#include <rte_fib.h>
#include <rte_fib6.h>
#include <rte_rib.h>
#include <rte_malloc.h>
#include <rte_cycles.h>
#include <rte_random.h>
#include <rte_vect.h>
#include <rte_errno.h>

#define NB_ROUTES 1000
#define NB_LOOKUP (1 << 20)
#define BURST     32
#define RUNS      5
#define NO_ROUTE  0          /* FIB default_nh; LPM next hops start at 1 */

struct route { uint32_t ip; uint8_t depth; uint32_t nh; };
static struct route routes[NB_ROUTES];

static uint32_t ips[NB_LOOKUP];
static uint32_t nh32[NB_LOOKUP];
static uint64_t nh64[NB_LOOKUP];

static void ip_str(uint32_t ip, char *b)
{
	sprintf(b, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}

/* Bytes currently allocated from the DPDK heap (socket 0 with --no-huge). */
static size_t heap_used(void)
{
	struct rte_malloc_socket_stats s;
	rte_malloc_get_socket_stats(0, &s);
	return s.heap_allocsz_bytes;
}

/* Random routes inside 10.0.0.0/8: 55% /24, 20% /16../23, 20% /25../30,
 * 5% /32. Duplicates are skipped by asking the RIB first. */
static void make_routes(struct rte_rib *rib)
{
	int n = 0;
	rte_srand(18);
	while (n < NB_ROUTES) {
		uint32_t r = rte_rand() % 100, d;
		if (r < 55) d = 24;
		else if (r < 75) d = 16 + rte_rand() % 8;
		else if (r < 95) d = 25 + rte_rand() % 6;
		else d = 32;
		/* keep long prefixes inside 256 /24s so they share tbl8 groups */
		uint32_t ip = RTE_IPV4(10, 0, 0, 0) | (rte_rand() & 0x00ffffff);
		if (d > 24)
			ip = (ip & 0xff00ffff) | ((rte_rand() & 0xff) << 8) | (7u << 16);
		ip &= rte_rib_depth_to_mask(d);
		if (rte_rib_lookup_exact(rib, ip, d) != NULL)
			continue;
		struct rte_rib_node *node = rte_rib_insert(rib, ip, d);
		rte_rib_set_nh(node, n + 1);
		routes[n] = (struct route){ ip, d, n + 1 };
		n++;
	}
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

/* Print median/min/max of RUNS samples, in cycles per lookup. */
static void report(const char *name, uint64_t *cyc)
{
	qsort(cyc, RUNS, sizeof(cyc[0]), cmp_u64);
	printf("  %-34s %6.1f  (min %5.1f, max %5.1f)\n", name,
	       (double)cyc[RUNS / 2] / NB_LOOKUP, (double)cyc[0] / NB_LOOKUP,
	       (double)cyc[RUNS - 1] / NB_LOOKUP);
}

enum method { LPM_SINGLE, LPM_BULK, LPM_X4, FIB_BULK, RIB_TREE };

static uint64_t run_once(enum method m, struct rte_lpm *lpm, struct rte_fib *fib,
			 struct rte_rib *rib)
{
	uint64_t t0 = rte_rdtsc_precise();
	switch (m) {
	case LPM_SINGLE:                          /* one call per address */
		for (int i = 0; i < NB_LOOKUP; i++)
			rte_lpm_lookup(lpm, ips[i], &nh32[i]);
		break;
	case LPM_BULK:                            /* 32 addresses per call */
		for (int i = 0; i < NB_LOOKUP; i += BURST)
			rte_lpm_lookup_bulk(lpm, &ips[i], &nh32[i], BURST);
		break;
	case LPM_X4:                              /* 4 addresses in one SSE reg */
		for (int i = 0; i < NB_LOOKUP; i += 4) {
			xmm_t v = _mm_loadu_si128((const __m128i *)&ips[i]);
			rte_lpm_lookupx4(lpm, v, &nh32[i], UINT32_MAX);
		}
		break;
	case FIB_BULK:                            /* FIB has only a bulk API */
		for (int i = 0; i < NB_LOOKUP; i += BURST)
			rte_fib_lookup_bulk(fib, &ips[i], &nh64[i], BURST);
		break;
	case RIB_TREE:                            /* control-plane tree walk */
		for (int i = 0; i < NB_LOOKUP; i++)
			nh64[i] = (uintptr_t)rte_rib_lookup(rib, ips[i]);
		break;
	}
	return rte_rdtsc_precise() - t0;
}

static void bench(const char *name, enum method m, struct rte_lpm *lpm,
		  struct rte_fib *fib, struct rte_rib *rib)
{
	uint64_t cyc[RUNS];
	run_once(m, lpm, fib, rib);               /* warm caches and TLB */
	for (int r = 0; r < RUNS; r++)
		cyc[r] = run_once(m, lpm, fib, rib);
	report(name, cyc);
}

static void perf(struct rte_lpm *lpm, struct rte_fib *fib, struct rte_rib *rib)
{
	static const struct { const char *name; enum rte_fib_lookup_type t; } ft[] = {
		{ "fib bulk  DIR24_8_SCALAR_MACRO", RTE_FIB_LOOKUP_DIR24_8_SCALAR_MACRO },
		{ "fib bulk  DIR24_8_SCALAR_INLINE", RTE_FIB_LOOKUP_DIR24_8_SCALAR_INLINE },
		{ "fib bulk  DIR24_8_SCALAR_UNI", RTE_FIB_LOOKUP_DIR24_8_SCALAR_UNI },
		{ "fib bulk  DIR24_8_VECTOR_AVX512", RTE_FIB_LOOKUP_DIR24_8_VECTOR_AVX512 },
		{ "fib bulk  LOOKUP_DEFAULT", RTE_FIB_LOOKUP_DEFAULT },
	};
	printf("TSC %" PRIu64 " Hz, max SIMD bitwidth %u, %d lookups per run\n",
	       rte_get_tsc_hz(), rte_vect_get_max_simd_bitwidth(), NB_LOOKUP);

	for (int set = 0; set < 2; set++) {
		/* set 0: addresses inside 10.0.0.0/8 (tbl24 slice = 256 KiB, cache-warm)
		 * set 1: uniformly random IPv4 (whole 64 MiB tbl24, cache misses) */
		for (int i = 0; i < NB_LOOKUP; i++)
			ips[i] = set == 0 ? (RTE_IPV4(10, 0, 0, 0) | (rte_rand() & 0xffffff))
					  : (uint32_t)rte_rand();
		printf("\n[%s] cycles per lookup: median (min, max) of %d runs\n",
		       set == 0 ? "inside 10/8: cache-friendly" :
				  "random IPv4: tbl24 cache misses", RUNS);
		bench("lpm single rte_lpm_lookup", LPM_SINGLE, lpm, fib, rib);
		bench("lpm bulk   rte_lpm_lookup_bulk/32", LPM_BULK, lpm, fib, rib);
		bench("lpm x4     rte_lpm_lookupx4", LPM_X4, lpm, fib, rib);
		for (unsigned k = 0; k < RTE_DIM(ft); k++) {
			int r = rte_fib_select_lookup(fib, ft[k].t);
			if (r != 0) {
				printf("  %-34s not available (rte_fib_select_lookup = %d)\n",
				       ft[k].name, r);
				continue;
			}
			bench(ft[k].name, FIB_BULK, lpm, fib, rib);
		}
		bench("rib tree   rte_rib_lookup", RIB_TREE, lpm, fib, rib);
	}
}

/* Memory used by one table: heap bytes before/after create. */
static void memory_table(void)
{
	size_t b;
	printf("=== 0. Memory footprint (DPDK heap bytes, empty tables) ===\n");

	struct rte_lpm_config lc = { .max_rules = 1024, .number_tbl8s = 256 };
	b = heap_used();
	struct rte_lpm *l = rte_lpm_create("m_lpm", SOCKET_ID_ANY, &lc);
	if (l == NULL)
		rte_exit(EXIT_FAILURE, "rte_lpm_create(m_lpm): %s\n", rte_strerror(rte_errno));
	printf("  %-44s %8.1f MiB\n", "LPM  (1024 rules, 256 tbl8 groups)",
	       (heap_used() - b) / 1048576.0);
	rte_lpm_free(l);
	lc.number_tbl8s = 65536;
	b = heap_used();
	l = rte_lpm_create("m_lpm", SOCKET_ID_ANY, &lc);
	if (l == NULL)
		rte_exit(EXIT_FAILURE, "rte_lpm_create(m_lpm, 65536 tbl8): %s\n", rte_strerror(rte_errno));
	printf("  %-44s %8.1f MiB\n", "LPM  (1024 rules, 65536 tbl8 groups)",
	       (heap_used() - b) / 1048576.0);
	rte_lpm_free(l);

	for (int sz = RTE_FIB_DIR24_8_1B; sz <= RTE_FIB_DIR24_8_8B; sz++) {
		struct rte_fib_conf fc = { .type = RTE_FIB_DIR24_8, .max_routes = 1024,
			.dir24_8 = { .nh_sz = sz, .num_tbl8 = 256 } };
		char name[64];
		b = heap_used();
		struct rte_fib *f = rte_fib_create("m_fib", SOCKET_ID_ANY, &fc);
		if (f == NULL) {
			/* a tbl8 index is stored in the next-hop field, so a 1-byte
			 * FIB can have at most 127 tbl8 groups (top bit = flag) */
			printf("  FIB  DIR24_8 nh_sz=%dB, 256 tbl8: create failed, rte_errno=%d"
			       " (num_tbl8 > max next hop); retry with 127\n", 1 << sz, rte_errno);
			fc.dir24_8.num_tbl8 = 127;
			b = heap_used();
			f = rte_fib_create("m_fib", SOCKET_ID_ANY, &fc);
		}
		if (f == NULL)
			rte_exit(EXIT_FAILURE, "rte_fib_create(m_fib): %s\n", rte_strerror(rte_errno));
		snprintf(name, sizeof(name), "FIB  DIR24_8 nh_sz=%dB (%u tbl8)", 1 << sz,
			 fc.dir24_8.num_tbl8);
		printf("  %-44s %8.1f MiB\n", name, (heap_used() - b) / 1048576.0);
		rte_fib_free(f);
	}

	struct rte_lpm6_config l6c = { .max_rules = 1024, .number_tbl8s = 1 << 16 };
	b = heap_used();
	struct rte_lpm6 *l6 = rte_lpm6_create("m_lpm6", SOCKET_ID_ANY, &l6c);
	if (l6 == NULL)
		rte_exit(EXIT_FAILURE, "rte_lpm6_create(m_lpm6): %s\n", rte_strerror(rte_errno));
	printf("  %-44s %8.1f MiB\n", "LPM6 (1024 rules, 65536 tbl8 groups)",
	       (heap_used() - b) / 1048576.0);
	rte_lpm6_free(l6);

	struct rte_fib6_conf f6c = { .type = RTE_FIB6_TRIE, .max_routes = 1024,
		.trie = { .nh_sz = RTE_FIB6_TRIE_4B, .num_tbl8 = 1 << 15 } };
	b = heap_used();
	struct rte_fib6 *f6 = rte_fib6_create("m_fib6", SOCKET_ID_ANY, &f6c);
	if (f6 == NULL)
		rte_exit(EXIT_FAILURE, "rte_fib6_create(m_fib6): %s\n", rte_strerror(rte_errno));
	printf("  %-44s %8.1f MiB\n", "FIB6 TRIE 4B (32768 tbl8)",
	       (heap_used() - b) / 1048576.0);
	rte_fib6_free(f6);

	struct rte_rib_conf rc = { .ext_sz = 0, .max_nodes = 4096 };
	b = heap_used();
	struct rte_rib *r = rte_rib_create("m_rib", SOCKET_ID_ANY, &rc);
	if (r == NULL)
		rte_exit(EXIT_FAILURE, "rte_rib_create(m_rib): %s\n", rte_strerror(rte_errno));
	printf("  %-44s %8.1f MiB\n", "RIB  (4096 nodes)", (heap_used() - b) / 1048576.0);
	rte_rib_free(r);
}

/* LPM6 quick check with the 26.11 address type. */
static void lpm6_demo(void)
{
	struct rte_lpm6_config c = { .max_rules = 16, .number_tbl8s = 64 };
	struct rte_lpm6 *l6 = rte_lpm6_create("demo6", SOCKET_ID_ANY, &c);
	if (l6 == NULL)
		rte_exit(EXIT_FAILURE, "rte_lpm6_create(demo6): %s\n", rte_strerror(rte_errno));
	struct rte_ipv6_addr p48 = RTE_IPV6(0x2001, 0xdb8, 0x18, 0, 0, 0, 0, 0);
	struct rte_ipv6_addr p64 = RTE_IPV6(0x2001, 0xdb8, 0x18, 0x1, 0, 0, 0, 0);
	struct rte_ipv6_addr a = RTE_IPV6(0x2001, 0xdb8, 0x18, 0x1, 0, 0, 0, 0x99);
	struct rte_ipv6_addr b = RTE_IPV6(0x2001, 0xdb8, 0x18, 0x2, 0, 0, 0, 0x99);
	uint32_t nh;
	rte_lpm6_add(l6, &p48, 48, 6);
	rte_lpm6_add(l6, &p64, 64, 7);
	printf("\n=== 3c. LPM6 with struct rte_ipv6_addr ===\n");
	printf("  routes 2001:db8:18::/48 -> 6, 2001:db8:18:1::/64 -> 7\n");
	int r = rte_lpm6_lookup(l6, &a, &nh);
	printf("  lookup 2001:db8:18:1::99 -> rc=%d nh=%u\n", r, r == 0 ? nh : 0);
	r = rte_lpm6_lookup(l6, &b, &nh);
	printf("  lookup 2001:db8:18:2::99 -> rc=%d nh=%u\n", r, r == 0 ? nh : 0);
	rte_lpm6_free(l6);
}

int main(int argc, char **argv)
{
	int ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	int perf_only = (argc - ret > 1 && strcmp(argv[ret + 1], "perf") == 0);

	/* measure memory first, while the heap is empty (-m 256 is enough
	 * for one table at a time, not for all of them at once) */
	if (!perf_only)
		memory_table();

	/* --- the three tables ------------------------------------------- */
	struct rte_lpm_config lc = { .max_rules = 2048, .number_tbl8s = 512 };
	struct rte_lpm *lpm = rte_lpm_create("ch18_lpm", SOCKET_ID_ANY, &lc);
	struct rte_fib_conf fc = {
		.type = RTE_FIB_DIR24_8,
		.default_nh = NO_ROUTE,          /* returned on a miss */
		.max_routes = 2048,
		.dir24_8 = { .nh_sz = RTE_FIB_DIR24_8_4B, .num_tbl8 = 512 },
	};
	struct rte_fib *fib = rte_fib_create("ch18_fib", SOCKET_ID_ANY, &fc);
	struct rte_rib_conf rc = { .ext_sz = 0, .max_nodes = 4096 };
	struct rte_rib *rib = rte_rib_create("ch18_rib", SOCKET_ID_ANY, &rc);
	if (lpm == NULL || fib == NULL || rib == NULL)
		rte_exit(EXIT_FAILURE, "create failed: %s\n", rte_strerror(rte_errno));

	make_routes(rib);
	int depth_hist[33] = { 0 };
	for (int i = 0; i < NB_ROUTES; i++) {
		if (rte_lpm_add(lpm, routes[i].ip, routes[i].depth, routes[i].nh) < 0 ||
		    rte_fib_add(fib, routes[i].ip, routes[i].depth, routes[i].nh) < 0)
			rte_exit(EXIT_FAILURE, "add failed at route %d\n", i);
		depth_hist[routes[i].depth]++;
	}

	if (perf_only) {
		perf(lpm, fib, rib);
		goto out;
	}

	printf("\n=== 1. %d routes in LPM, FIB (DIR24_8, 4B) and RIB ===\n", NB_ROUTES);
	printf("  depth histogram:");
	for (int d = 0; d <= 32; d++)
		if (depth_hist[d])
			printf(" /%d:%d", d, depth_hist[d]);
	printf("\n");

	/* 1M random addresses: 95% inside 10/8, 5% anywhere */
	for (int i = 0; i < NB_LOOKUP; i++)
		ips[i] = (rte_rand() % 100 < 95) ? (RTE_IPV4(10, 0, 0, 0) | (rte_rand() & 0xffffff))
						 : (uint32_t)rte_rand();
	rte_fib_lookup_bulk(fib, ips, nh64, NB_LOOKUP);
	int agree = 0, hits = 0, misses = 0;
	for (int i = 0; i < NB_LOOKUP; i++) {
		uint32_t lnh = NO_ROUTE;
		uint64_t rnh = NO_ROUTE;
		if (rte_lpm_lookup(lpm, ips[i], &lnh) != 0)
			lnh = NO_ROUTE;
		struct rte_rib_node *n = rte_rib_lookup(rib, ips[i]);
		if (n != NULL)
			rte_rib_get_nh(n, &rnh);
		if (lnh == nh64[i] && rnh == nh64[i])
			agree++;
		if (lnh == NO_ROUTE) misses++; else hits++;
	}
	printf("  %d lookups: %d agree in all three (%d hits, %d misses)\n",
	       NB_LOOKUP, agree, hits, misses);

	/* --- 2. hit and miss semantics --------------------------------- */
	printf("\n=== 2. One address that hits, one that misses ===\n");
	uint32_t probe[2] = { routes[0].ip | 1, RTE_IPV4(192, 0, 2, 1) };
	for (int k = 0; k < 2; k++) {
		char a[20];
		uint32_t nh = 0;
		uint64_t fnh;
		ip_str(probe[k], a);
		int r = rte_lpm_lookup(lpm, probe[k], &nh);
		rte_fib_lookup_bulk(fib, &probe[k], &fnh, 1);
		struct rte_rib_node *n = rte_rib_lookup(rib, probe[k]);
		printf("  %-12s lpm: rc=%d nh=%u | fib: nh=%" PRIu64 "%s | rib: %s\n", a, r,
		       r == 0 ? nh : 0, fnh, fnh == NO_ROUTE ? " (default_nh)" : "",
		       n ? "node found" : "NULL");
	}

	/* --- 3. the FIB's own RIB --------------------------------------- */
	printf("\n=== 3. rte_fib_get_rib(): the FIB's control-plane copy ===\n");
	struct rte_rib *frib = rte_fib_get_rib(fib);
	struct rte_rib_node *node = NULL;
	int cnt = 0, under = 0;
	while ((node = rte_rib_get_nxt(frib, 0, 0, node, RTE_RIB_GET_NXT_ALL)) != NULL)
		cnt++;
	printf("  rte_rib_get_nxt(0.0.0.0/0, ALL) visits %d routes\n", cnt);
	/* the first few more-specifics under 10.7.0.0/16 (long prefixes live here) */
	node = NULL;
	printf("  first routes under 10.7.0.0/16 (RTE_RIB_GET_NXT_ALL):\n");
	while ((node = rte_rib_get_nxt(frib, RTE_IPV4(10, 7, 0, 0), 16, node,
				       RTE_RIB_GET_NXT_ALL)) != NULL) {
		uint32_t ip; uint8_t d; uint64_t nh; char a[20];
		rte_rib_get_ip(node, &ip);
		rte_rib_get_depth(node, &d);
		rte_rib_get_nh(node, &nh);
		ip_str(ip, a);
		if (under++ < 4)
			printf("    %s/%u nh=%" PRIu64 "\n", a, d, nh);
	}
	printf("    ... %d routes in total under 10.7.0.0/16\n", under);

	/* --- tbl8 exhaustion ------------------------------------------------ */
	printf("\n=== 3b. tbl8 groups: a /28 needs one, an LPM with number_tbl8s=1 has one ===\n");
	struct rte_lpm_config tiny = { .max_rules = 8, .number_tbl8s = 1 };
	struct rte_lpm *t = rte_lpm_create("tiny", SOCKET_ID_ANY, &tiny);
	if (t == NULL)
		rte_exit(EXIT_FAILURE, "rte_lpm_create(tiny): %s\n", rte_strerror(rte_errno));
	printf("  add 192.0.2.0/28      -> %d\n", rte_lpm_add(t, RTE_IPV4(192, 0, 2, 0), 28, 1));
	printf("  add 192.0.2.16/28     -> %d (same /24: same group)\n",
	       rte_lpm_add(t, RTE_IPV4(192, 0, 2, 16), 28, 2));
	printf("  add 198.51.100.0/28   -> %d (-ENOSPC = -%d)\n",
	       rte_lpm_add(t, RTE_IPV4(198, 51, 100, 0), 28, 3), ENOSPC);
	printf("  add 198.51.100.0/24   -> %d (/24 and shorter never need tbl8)\n",
	       rte_lpm_add(t, RTE_IPV4(198, 51, 100, 0), 24, 3));
	uint32_t big = (1u << 24) | 5, got = 0;
	printf("  add 203.0.113.0/24 nh=0x%x -> %d (accepted!)\n", big,
	       rte_lpm_add(t, RTE_IPV4(203, 0, 113, 0), 24, big));
	rte_lpm_lookup(t, RTE_IPV4(203, 0, 113, 9), &got);
	printf("  lookup 203.0.113.9 -> nh=0x%x (next hop field is only 24 bits)\n", got);
	rte_lpm_free(t);
	struct rte_fib_conf f1c = { .type = RTE_FIB_DIR24_8, .max_routes = 8,
		.dir24_8 = { .nh_sz = RTE_FIB_DIR24_8_1B, .num_tbl8 = 16 } };
	struct rte_fib *f1 = rte_fib_create("tiny_fib", SOCKET_ID_ANY, &f1c);
	if (f1 == NULL)
		rte_exit(EXIT_FAILURE, "rte_fib_create(tiny_fib): %s\n", rte_strerror(rte_errno));
	printf("  FIB 1B: add nh=127 -> %d, add nh=200 -> %d (FIB checks: max nh = 2^(8*nh_sz-1)-1)\n",
	       rte_fib_add(f1, RTE_IPV4(203, 0, 113, 0), 24, 127),
	       rte_fib_add(f1, RTE_IPV4(203, 0, 114, 0), 24, 200));
	rte_fib_free(f1);

	lpm6_demo();
	printf("\n=== 4. Lookup cost ===\n");
	perf(lpm, fib, rib);
out:
	rte_lpm_free(lpm);
	rte_fib_free(fib);
	rte_rib_free(rib);
	rte_eal_cleanup();
	return 0;
}
