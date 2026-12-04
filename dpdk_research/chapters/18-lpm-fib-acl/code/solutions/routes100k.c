/* SPDX-License-Identifier: BSD-3-Clause
 *
 * Exercise 1 solution: 100k random routes in rte_lpm and rte_fib (DIR24_8,
 * 4-byte next hops). Compare add time, heap memory and lookup cost.
 * The two tables are built one after the other so that -m 256 is enough.
 *
 * Run: ./routes100k -l 0 --no-pci --no-huge -m 256 --file-prefix=ch18-r100k
 */
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include <rte_errno.h>
#include <rte_eal.h>
#include <rte_ip.h>
#include <rte_lpm.h>
#include <rte_fib.h>
#include <rte_malloc.h>
#include <rte_cycles.h>
#include <rte_random.h>

#define NR    100000
#define NL    (1 << 20)
#define TBL8  8192
#define RUNS  5

static uint32_t rip[NR]; static uint8_t rdep[NR];
static uint32_t ips[NL], nh32[NL]; static uint64_t nh64[NL];

static size_t heap(void)
{
	struct rte_malloc_socket_stats s;
	rte_malloc_get_socket_stats(0, &s);
	return s.heap_allocsz_bytes;
}
static int cmp(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}
static void show(const char *n, double add_cyc, size_t mem, uint64_t *c)
{
	qsort(c, RUNS, sizeof(*c), cmp);
	printf("%-28s add %6.0f cyc/route  heap %6.1f MiB  lookup %5.1f cyc (min %.1f, max %.1f)\n",
	       n, add_cyc, mem / 1048576.0, (double)c[RUNS / 2] / NL, (double)c[0] / NL,
	       (double)c[RUNS - 1] / NL);
}

int main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		return 1;
	rte_srand(100);
	/* BGP-like mix: 60% /24, 35% /16../23, 5% /25../32, anywhere in 1/8..223/8 */
	for (int i = 0; i < NR; i++) {
		uint32_t r = rte_rand() % 100;
		rdep[i] = r < 60 ? 24 : r < 95 ? 16 + rte_rand() % 8 : 25 + rte_rand() % 8;
		rip[i] = ((1 + rte_rand() % 223) << 24 | (rte_rand() & 0xffffff)) &
			 (uint32_t)(UINT64_MAX << (32 - rdep[i]));
	}
	for (int i = 0; i < NL; i++)        /* look up addresses covered by routes */
		ips[i] = rip[rte_rand() % NR] | (rte_rand() & 0xff);

	uint64_t c[RUNS], t;
	size_t m = heap();
	struct rte_lpm_config lc = { .max_rules = NR, .number_tbl8s = TBL8 };
	struct rte_lpm *lpm = rte_lpm_create("r100k_lpm", SOCKET_ID_ANY, &lc);
	if (lpm == NULL)
		rte_exit(EXIT_FAILURE, "rte_lpm_create(r100k_lpm): %s\n", rte_strerror(rte_errno));
	t = rte_rdtsc();
	for (int i = 0; i < NR; i++)
		if (rte_lpm_add(lpm, rip[i], rdep[i], 1 + i % 1000) < 0)
			rte_exit(1, "lpm add %d failed\n", i);
	double lpm_add = (double)(rte_rdtsc() - t) / NR;
	size_t lpm_mem = heap() - m;
	for (int r = 0; r < RUNS; r++) {
		t = rte_rdtsc_precise();
		for (int i = 0; i < NL; i += 32)
			rte_lpm_lookup_bulk(lpm, &ips[i], &nh32[i], 32);
		c[r] = rte_rdtsc_precise() - t;
	}
	show("LPM  (8192 tbl8 groups)", lpm_add, lpm_mem, c);
	rte_lpm_free(lpm);

	m = heap();
	struct rte_fib_conf fc = { .type = RTE_FIB_DIR24_8, .max_routes = NR,
		.dir24_8 = { .nh_sz = RTE_FIB_DIR24_8_4B, .num_tbl8 = TBL8 } };
	struct rte_fib *fib = rte_fib_create("r100k_fib", SOCKET_ID_ANY, &fc);
	if (fib == NULL)
		rte_exit(EXIT_FAILURE, "rte_fib_create(r100k_fib): %s\n", rte_strerror(rte_errno));
	t = rte_rdtsc();
	for (int i = 0; i < NR; i++)
		if (rte_fib_add(fib, rip[i], rdep[i], 1 + i % 1000) < 0)
			rte_exit(1, "fib add %d failed\n", i);
	double fib_add = (double)(rte_rdtsc() - t) / NR;
	size_t fib_mem = heap() - m;
	for (int r = 0; r < RUNS; r++) {
		t = rte_rdtsc_precise();
		for (int i = 0; i < NL; i += 32)
			rte_fib_lookup_bulk(fib, &ips[i], &nh64[i], 32);
		c[r] = rte_rdtsc_precise() - t;
	}
	show("FIB  DIR24_8 4B (8192 tbl8)", fib_add, fib_mem, c);

	/* same answers? rte_lpm_lookup_bulk() returns the next hop with the
	 * RTE_LPM_LOOKUP_SUCCESS flag (bit 24) set: strip it before comparing */
	int diff = 0;
	for (int i = 0; i < NL; i++) {
		uint32_t l = (nh32[i] & RTE_LPM_LOOKUP_SUCCESS) ? nh32[i] & 0xffffff : 0;
		diff += l != nh64[i];
	}
	printf("lookups that differ between LPM and FIB: %d of %d\n", diff, NL);
	rte_fib_free(fib);
	rte_eal_cleanup();
	return 0;
}
