/* SPDX-License-Identifier: BSD-3-Clause
 *
 * hash_fill.c - Chapter 17: how full can an rte_hash get, and what does a
 * lookup cost?
 *
 * Part A (load factor): create a table for N entries and add random 5-tuple
 * keys until rte_hash_add_key() first returns -ENOSPC. The ratio
 * "keys accepted / entries" is the load factor the cuckoo table reached.
 * We try four set-ups:
 *     crc          hash_func = rte_hash_crc, no flags
 *     jhash        hash_func = rte_jhash
 *     crc+ext      RTE_HASH_EXTRA_FLAGS_EXT_TABLE (linked overflow buckets)
 *     crc 1000000  entries not a power of two (the bucket array is rounded
 *                  up, the key store is not)
 *
 * Part B (lookup cost): on the full crc and jhash tables, time five lookup
 * styles over every stored key: one warm-up pass, then 5 timed repetitions;
 * print the median, min and max in TSC cycles per key:
 *     single       rte_hash_lookup() one key at a time
 *     with_hash    rte_hash_lookup_with_hash(), hash precomputed outside
 *                  the timed loop (what you do when the NIC gave you a hash)
 *     bulk(64)     rte_hash_lookup_bulk() on bursts of 64 keys
 *     bulk_data    rte_hash_lookup_bulk_data() (hit mask + data pointers)
 *     miss         rte_hash_lookup() of keys that are NOT in the table
 *
 * Run:  ./hash_fill -l 0 --no-pci --no-huge -m 256 --file-prefix=ch17-fill
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_hash.h>
#include <rte_hash_crc.h>
#include <rte_jhash.h>
#include <rte_cycles.h>
#include <rte_random.h>
#include <rte_byteorder.h>

#define N      (1u << 20)	/* table entries (1,048,576)            */
#define NKEYS  (N + N / 4)	/* enough random keys to overfill it    */
#define REPS   5		/* repetitions for every timing          */
#define BURST  64		/* == RTE_HASH_LOOKUP_BULK_MAX           */

/* The flow key: 13 bytes of real information padded to 16 with zeros.
 * Keys are compared with memcmp-like code, so the padding MUST be zero. */
struct flow_key {
	uint32_t src_ip;	/* network byte order, as in the packet */
	uint32_t dst_ip;
	uint16_t src_port;
	uint16_t dst_port;
	uint8_t  proto;
	uint8_t  pad[3];	/* explicit, always zero */
};
_Static_assert(sizeof(struct flow_key) == 16, "flow_key must be 16 bytes");
/* rte_hash_lookup_bulk*() reject bursts larger than this with -EINVAL */
_Static_assert(BURST <= RTE_HASH_LOOKUP_BULK_MAX, "BURST too large");

static struct flow_key keys[NKEYS];	/* candidates to insert          */
static struct flow_key absent[N];	/* keys never inserted (misses)  */
static hash_sig_t sigs[N];		/* precomputed hashes            */
static int32_t pos[BURST];
static void *data[BURST];

static void make_key(struct flow_key *k)
{
	memset(k, 0, sizeof(*k));
	k->src_ip   = rte_cpu_to_be_32((uint32_t)rte_rand());
	k->dst_ip   = rte_cpu_to_be_32((uint32_t)rte_rand());
	k->src_port = rte_cpu_to_be_16((uint16_t)rte_rand());
	k->dst_port = rte_cpu_to_be_16((uint16_t)rte_rand());
	k->proto    = (rte_rand() & 1) ? 6 : 17;
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

/* print "median (min..max)" cycles per key for REPS samples */
static void report(const char *what, uint64_t t[REPS], uint32_t n)
{
	qsort(t, REPS, sizeof(t[0]), cmp_u64);
	printf("    %-10s %6.1f cycles/key   (min %.1f, max %.1f)\n", what,
	       (double)t[REPS / 2] / n, (double)t[0] / n,
	       (double)t[REPS - 1] / n);
}

static struct rte_hash *make_table(const char *name, uint32_t entries,
				   rte_hash_function fn, uint8_t flags)
{
	struct rte_hash_parameters p = {
		.name = name,
		.entries = entries,
		.key_len = sizeof(struct flow_key),
		.hash_func = fn,
		.hash_func_init_val = 0,
		.socket_id = (int)rte_socket_id(),
		.extra_flag = flags,
	};
	struct rte_hash *h = rte_hash_create(&p);
	if (h == NULL)
		rte_exit(EXIT_FAILURE, "rte_hash_create(%s): %s\n", name,
			 rte_strerror(rte_errno));
	return h;
}

/* Part A: add keys until the first -ENOSPC. Returns keys stored. */
static uint32_t fill(struct rte_hash *h, const char *label, uint32_t entries)
{
	uint32_t i;
	int32_t ret = 0;
	uint64_t t0 = rte_rdtsc();

	for (i = 0; i < NKEYS; i++) {
		ret = rte_hash_add_key(h, &keys[i]);
		if (ret < 0)
			break;
	}
	uint64_t t1 = rte_rdtsc();
	printf("  %-12s entries=%-8u first failure after %8u keys -> load %5.1f%%"
	       "  (%s, %.0f cycles/add)\n",
	       label, entries, i, 100.0 * i / entries,
	       ret == -ENOSPC ? "-ENOSPC" : ret < 0 ? "error" : "no failure",
	       (double)(t1 - t0) / (i ? i : 1));
	return i;
}

/* Part B: the five lookup styles, REPS times each */
static void time_lookups(struct rte_hash *h, uint32_t n)
{
	uint64_t t[REPS];
	uint32_t i, j, r;
	volatile int32_t sink = 0;
	const void *kp[BURST];
	uint64_t hits;

	n &= ~(BURST - 1);	/* whole bursts only, same n for every style */

	for (r = 0; r <= REPS; r++) {	/* r == 0 is a warm-up */
		uint64_t t0 = rte_rdtsc();
		for (i = 0; i < n; i++)
			sink += rte_hash_lookup(h, &keys[i]);
		t[r ? r - 1 : 0] = rte_rdtsc() - t0;
	}
	report("single", t, n);

	for (i = 0; i < n; i++)
		sigs[i] = rte_hash_hash(h, &keys[i]);
	for (r = 0; r <= REPS; r++) {	/* r == 0 is a warm-up */
		uint64_t t0 = rte_rdtsc();
		for (i = 0; i < n; i++)
			sink += rte_hash_lookup_with_hash(h, &keys[i], sigs[i]);
		t[r ? r - 1 : 0] = rte_rdtsc() - t0;
	}
	report("with_hash", t, n);

	for (r = 0; r <= REPS; r++) {	/* r == 0 is a warm-up */
		int bad = 0;
		hits = 0;
		uint64_t t0 = rte_rdtsc();
		for (i = 0; i < n; i += BURST) {
			for (j = 0; j < BURST; j++)
				kp[j] = &keys[i + j];
			/* returns -EINVAL on bad arguments (e.g. too many keys) */
			bad |= rte_hash_lookup_bulk(h, kp, BURST, pos);
			for (j = 0; j < BURST; j++)
				hits += pos[j] >= 0;
		}
		t[r ? r - 1 : 0] = rte_rdtsc() - t0;
		if (bad)
			rte_exit(EXIT_FAILURE, "rte_hash_lookup_bulk failed\n");
	}
	report("bulk(64)", t, n);
	if (hits != n)
		printf("    !! bulk found %lu of %u keys\n",
		       (unsigned long)hits, n);

	for (r = 0; r <= REPS; r++) {	/* r == 0 is a warm-up */
		hits = 0;
		uint64_t t0 = rte_rdtsc();
		for (i = 0; i < n; i += BURST) {
			uint64_t mask = 0;
			for (j = 0; j < BURST; j++)
				kp[j] = &keys[i + j];
			hits += rte_hash_lookup_bulk_data(h, kp, BURST, &mask, data);
		}
		t[r ? r - 1 : 0] = rte_rdtsc() - t0;
	}
	report("bulk_data", t, n);
	if (hits != n)
		printf("    !! bulk_data found %lu of %u keys\n",
		       (unsigned long)hits, n);

	for (r = 0; r <= REPS; r++) {	/* r == 0 is a warm-up */
		uint64_t t0 = rte_rdtsc();
		for (i = 0; i < n; i++)
			sink += rte_hash_lookup(h, &absent[i]);
		t[r ? r - 1 : 0] = rte_rdtsc() - t0;
	}
	report("miss", t, n);
	(void)sink;
}

int main(int argc, char **argv)
{
	struct rte_hash *h;
	uint32_t i, n;

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	rte_srand(17);	/* same keys every run */
	for (i = 0; i < NKEYS; i++)
		make_key(&keys[i]);
	for (i = 0; i < N; i++)
		make_key(&absent[i]);

	printf("TSC: %lu Hz, key_len %zu bytes, bulk burst %d\n\n",
	       (unsigned long)rte_get_tsc_hz(), sizeof(struct flow_key), BURST);

	printf("== A. load factor at the first failed insert: crc table ==\n");
	h = make_table("fill_crc", N, rte_hash_crc, 0);
	n = fill(h, "crc", N);
	printf("  rte_hash_count() = %d\n", rte_hash_count(h));
	printf("\n== B. lookup cost, crc table (%u keys, %d runs each) ==\n", n, REPS);
	time_lookups(h, n);
	rte_hash_free(h);

	printf("\n== A. load factor: jhash table ==\n");
	h = make_table("fill_jhash", N, rte_jhash, 0);
	n = fill(h, "jhash", N);
	printf("\n== B. lookup cost, jhash table (%u keys) ==\n", n);
	time_lookups(h, n);
	rte_hash_free(h);

	printf("\n== A. load factor: crc table with extendable buckets ==\n");
	h = make_table("fill_ext", N, rte_hash_crc,
		       RTE_HASH_EXTRA_FLAGS_EXT_TABLE);
	n = fill(h, "crc+ext", N);
	printf("\n== B. lookup cost, crc+ext table (%u keys) ==\n", n);
	time_lookups(h, n);
	rte_hash_free(h);

	printf("\n== A. load factor: crc table, non power-of-two size ==\n");
	h = make_table("fill_1m", 1000000, rte_hash_crc, 0);
	fill(h, "crc 1000000", 1000000);
	rte_hash_free(h);

	rte_eal_cleanup();
	return 0;
}
