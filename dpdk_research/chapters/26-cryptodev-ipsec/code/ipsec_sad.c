/* SPDX-License-Identifier: BSD-3-Clause
 *
 * ipsec_sad.c - Chapter 26, example 6.
 *
 * The IPsec Security Association Database (SAD) of lib/ipsec: an inbound
 * ESP packet carries an SPI; the SAD maps it (optionally with the outer
 * destination and source IP) to the SA that decrypts it. Three key types:
 *   RTE_IPSEC_SAD_SPI_ONLY      spi
 *   RTE_IPSEC_SAD_SPI_DIP       spi + destination IP
 *   RTE_IPSEC_SAD_SPI_DIP_SIP   spi + destination IP + source IP
 * A lookup returns the MOST SPECIFIC match. The "SA" pointer is opaque to the
 * SAD: here it points at a small struct with a name; in ipsec-secgw it is an
 * rte_ipsec_sa.
 *
 * It also measures heap use of the SAD and the lookup cost (median of 5
 * runs of 1M lookups in bursts of 32).
 *
 * Run:
 *   ./ipsec_sad -l 0 --no-pci --no-huge -m 128 --file-prefix=ch26-sad
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_malloc.h>
#include <rte_byteorder.h>
#include <rte_cycles.h>
#include <rte_random.h>
#include <rte_ip4.h>
#include <rte_ipsec_sad.h>

#define IP(a, b, c, d) rte_cpu_to_be_32(RTE_IPV4(a, b, c, d))
#define SPI(x)         rte_cpu_to_be_32(x)

struct my_sa {			/* stand-in for struct rte_ipsec_sa */
	const char *name;
};

static struct my_sa sa_a = { "A (spi 100)" };
static struct my_sa sa_b = { "B (spi 200)" };
static struct my_sa sa_c = { "C (spi 200, dip 10.26.0.1)" };
static struct my_sa sa_d = { "D (spi 200, dip 10.26.0.1, sip 10.26.1.1)" };

static size_t
heap_used(void)
{
	struct rte_malloc_socket_stats s;
	rte_malloc_get_socket_stats(rte_socket_id(), &s);
	return s.heap_allocsz_bytes;
}

static int
cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	/* Each key type has its own table, sized separately. */
	struct rte_ipsec_sad_conf conf = {
		.socket_id = rte_socket_id(),
		.max_sa = {
			[RTE_IPSEC_SAD_SPI_ONLY] = 1024,
			[RTE_IPSEC_SAD_SPI_DIP] = 1024,
			[RTE_IPSEC_SAD_SPI_DIP_SIP] = 1024,
		},
		.flags = 0,	/* IPv4; RTE_IPSEC_SAD_FLAG_IPV6 for v6 keys */
	};
	size_t before = heap_used();
	struct rte_ipsec_sad *sad = rte_ipsec_sad_create("ch26_sad", &conf);
	if (sad == NULL)
		rte_exit(EXIT_FAILURE, "sad create: %s\n", rte_strerror(rte_errno));
	printf("SAD created: 3 x 1024 SAs (IPv4), heap used %zu KiB; key is %zu bytes\n",
	       (heap_used() - before) / 1024, sizeof(union rte_ipsec_sad_key));

	/* Add the four SAs. Values are in network byte order, as they appear
	 * in the packet (ESP header SPI, outer IPv4 addresses). */
	union rte_ipsec_sad_key k;
	memset(&k, 0, sizeof(k));
	k.v4.spi = SPI(100);
	rte_ipsec_sad_add(sad, &k, RTE_IPSEC_SAD_SPI_ONLY, &sa_a);
	k.v4.spi = SPI(200);
	rte_ipsec_sad_add(sad, &k, RTE_IPSEC_SAD_SPI_ONLY, &sa_b);
	k.v4.dip = IP(10, 26, 0, 1);
	rte_ipsec_sad_add(sad, &k, RTE_IPSEC_SAD_SPI_DIP, &sa_c);
	k.v4.sip = IP(10, 26, 1, 1);
	int ret = rte_ipsec_sad_add(sad, &k, RTE_IPSEC_SAD_SPI_DIP_SIP, &sa_d);
	printf("added 4 SAs (last add returned %d)\n\n", ret);

	/* A burst of lookups: each key carries all three fields, the SAD
	 * decides how many of them matter. */
	struct { uint32_t spi; uint8_t d[4], s[4]; } q[] = {
		{ 100, {10, 26, 0, 1}, {10, 26, 1, 1} },
		{ 200, {10, 26, 0, 9}, {10, 26, 1, 1} },
		{ 200, {10, 26, 0, 1}, {10, 26, 1, 9} },
		{ 200, {10, 26, 0, 1}, {10, 26, 1, 1} },
		{ 300, {10, 26, 0, 1}, {10, 26, 1, 1} },
	};
	enum { NQ = RTE_DIM(q) };
	union rte_ipsec_sad_key keys[NQ];
	const union rte_ipsec_sad_key *kp[NQ];
	void *res[NQ];
	for (unsigned i = 0; i < NQ; i++) {
		keys[i].v4.spi = SPI(q[i].spi);
		keys[i].v4.dip = IP(q[i].d[0], q[i].d[1], q[i].d[2], q[i].d[3]);
		keys[i].v4.sip = IP(q[i].s[0], q[i].s[1], q[i].s[2], q[i].s[3]);
		kp[i] = &keys[i];
	}
	int found = rte_ipsec_sad_lookup(sad, kp, res, NQ);
	printf("%-6s %-12s %-12s -> %s\n", "spi", "dip", "sip", "SA found");
	for (unsigned i = 0; i < NQ; i++) {
		char d[16], s[16];
		snprintf(d, sizeof(d), "%u.%u.%u.%u", q[i].d[0], q[i].d[1], q[i].d[2], q[i].d[3]);
		snprintf(s, sizeof(s), "%u.%u.%u.%u", q[i].s[0], q[i].s[1], q[i].s[2], q[i].s[3]);
		printf("%-6u %-12s %-12s -> %s\n", q[i].spi, d, s,
		       res[i] ? ((struct my_sa *)res[i])->name : "none (drop: no SA)");
	}
	printf("rte_ipsec_sad_lookup() returned %d (number of keys with a match)\n\n", found);

	/* Delete the most specific SA and look up the same key again. */
	k.v4.spi = SPI(200);
	k.v4.dip = IP(10, 26, 0, 1);
	k.v4.sip = IP(10, 26, 1, 1);
	rte_ipsec_sad_del(sad, &k, RTE_IPSEC_SAD_SPI_DIP_SIP);
	rte_ipsec_sad_lookup(sad, &kp[3], &res[3], 1);
	printf("after deleting D, key (200, 10.26.0.1, 10.26.1.1) -> %s\n\n",
	       res[3] ? ((struct my_sa *)res[3])->name : "none");

	/* Timing: fill each table with 1000 random SPIs, then look up
	 * 1M keys (mix of all three types) in bursts of 32. */
	static union rte_ipsec_sad_key tk[3000];
	for (int i = 0; i < 3000; i++) {
		tk[i].v4.spi = SPI(1000 + i);
		tk[i].v4.dip = (uint32_t)rte_rand();
		tk[i].v4.sip = (uint32_t)rte_rand();
		rte_ipsec_sad_add(sad, &tk[i], i % 3, &sa_a);
	}
	enum { N = 1 << 20, B = 32, RUNS = 5 };
	uint64_t ns[RUNS];
	unsigned hits = 0;
	for (int r = 0; r < RUNS; r++) {
		const union rte_ipsec_sad_key *bk[B];
		void *br[B];
		uint64_t t0 = rte_rdtsc_precise();
		for (unsigned i = 0; i < N; i += B) {
			for (unsigned j = 0; j < B; j++)
				bk[j] = &tk[(i + j * 97) % 3000];
			hits += rte_ipsec_sad_lookup(sad, bk, br, B);
		}
		ns[r] = (rte_rdtsc_precise() - t0) * 1000000000ULL / rte_get_tsc_hz();
	}
	qsort(ns, RUNS, sizeof(ns[0]), cmp_u64);
	printf("lookup cost, %d x %d keys in bursts of %d (VM, one core):\n", RUNS, N, B);
	printf("  median %.1f ns/key (min %.1f, max %.1f); %u hits of %u\n",
	       (double)ns[RUNS / 2] / N, (double)ns[0] / N, (double)ns[RUNS - 1] / N,
	       hits, RUNS * N);

	rte_ipsec_sad_destroy(sad);
	rte_eal_cleanup();
	return 0;
}
