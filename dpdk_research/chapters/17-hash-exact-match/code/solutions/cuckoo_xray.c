/* SPDX-License-Identifier: BSD-3-Clause
 *
 * cuckoo_xray.c - Chapter 17, exercise 2 (medium) solution: force a cuckoo
 * displacement chain and print its length; also measure how many entries
 * sit in their primary vs secondary bucket as a table fills up.
 *
 * X-RAY WARNING: this program includes lib/hash/rte_cuckoo_hash.h, the
 * library's PRIVATE header, to read struct rte_hash and the bucket array.
 * That is fine for a learning tool and for debugging, never for production
 * code: the layout can change in any release. Build with
 *     -I$DPDK_SRC/lib/hash
 *
 * What the library does on insert (lib/hash/rte_cuckoo_hash.c, 26.11):
 *   hash = hash_func(key); prim = hash & mask; sig = hash >> 16;
 *   alt  = (prim ^ sig) & mask                    (partial-key cuckoo)
 *   1. free slot in prim?                     -> store there
 *   2. BFS from prim: an entry of prim can move to ITS alternative bucket,
 *      whose entries can move to theirs, ... (queue of 1000 nodes)
 *   3. BFS from alt (the alt bucket itself is the first node, so a free
 *      slot there is used directly)
 *   4. EXT_TABLE? chain an extra bucket, else -ENOSPC.
 *
 * Part 1 builds a chain of buckets c0 -> c1 -> ... -> cL. Bucket c_j is
 * filled with 8 keys whose primary is c_j and whose alternative is
 * c_{j+1}. Bucket cL is empty. Then key X (primary c0, alternative c1) is
 * inserted. Every bucket on the way is full, so the insert must shift one
 * entry per bucket along the chain. We snapshot (key index -> bucket)
 * before and after and count how many entries moved.
 *
 * Run: ./cuckoo_xray -l 0 --no-pci --no-huge -m 128 --file-prefix=ch17-xray
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_random.h>
#include <rte_hash.h>
#include <rte_hash_crc.h>
#include "rte_cuckoo_hash.h"	/* PRIVATE: struct rte_hash, buckets */

#define SMALL_ENTRIES 1024	/* 128 buckets */

static uint32_t prim_of(const struct rte_hash *h, hash_sig_t s)
{
	return s & h->bucket_bitmask;
}

static uint32_t alt_of(const struct rte_hash *h, hash_sig_t s)
{
	return (prim_of(h, s) ^ (s >> 16)) & h->bucket_bitmask;
}

/* bucket index of every key index, or -1 when the key is not in the main
 * bucket array */
static void snapshot(const struct rte_hash *h, int32_t *where, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		where[i] = -1;
	for (uint32_t b = 0; b < h->num_buckets; b++)
		for (int s = 0; s < RTE_HASH_BUCKET_ENTRIES; s++) {
			uint32_t idx = h->buckets[b].key_idx[s];
			if (idx != EMPTY_SLOT && idx < n)
				where[idx] = (int32_t)b;
		}
}

static struct rte_hash *make(const char *name, uint32_t entries, uint8_t flags)
{
	struct rte_hash_parameters p = {
		.name = name, .entries = entries, .key_len = sizeof(uint32_t),
		.hash_func = rte_hash_crc, .hash_func_init_val = 0x9e3779b9,
		.socket_id = (int)rte_socket_id(), .extra_flag = flags,
	};
	struct rte_hash *h = rte_hash_create(&p);
	if (h == NULL)
		rte_exit(EXIT_FAILURE, "create: %s\n", rte_strerror(rte_errno));
	return h;
}

/* Find a 4-byte key (> *next) with the given primary and alternative. */
static uint32_t find_key(const struct rte_hash *h, uint32_t *next,
			 uint32_t prim, uint32_t alt)
{
	for (;;) {
		uint32_t k = (*next)++;
		hash_sig_t s = rte_hash_hash(h, &k);
		if (prim_of(h, s) == prim && alt_of(h, s) == alt)
			return k;
	}
}

static void chain_demo(int len)
{
	char name[16];
	snprintf(name, sizeof(name), "chain%d", len);
	struct rte_hash *h = make(name, SMALL_ENTRIES, 0);
	static const uint32_t c[] = { 5, 9, 17, 33, 65, 3, 70 };	/* distinct buckets */
	uint32_t next = 1;
	int32_t before[SMALL_ENTRIES + 2], after[SMALL_ENTRIES + 2];

	/* fill c0 .. c(len-1); key slots are positions+1 */
	for (int j = 0; j < len; j++)
		for (int s = 0; s < RTE_HASH_BUCKET_ENTRIES; s++) {
			uint32_t k = find_key(h, &next, c[j], c[j + 1]);
			if (rte_hash_add_key(h, &k) < 0)
				rte_exit(EXIT_FAILURE, "unexpected add failure\n");
		}
	uint32_t x = find_key(h, &next, c[0], c[1]);

	snapshot(h, before, SMALL_ENTRIES + 2);
	int32_t ret = rte_hash_add_key(h, &x);
	snapshot(h, after, SMALL_ENTRIES + 2);

	int moved = 0;
	for (uint32_t i = 1; i < SMALL_ENTRIES + 2; i++)
		if (before[i] >= 0 && after[i] >= 0 && before[i] != after[i])
			moved++;

	printf("  %d full bucket(s) in the chain (%d keys): ", len,
	       len * RTE_HASH_BUCKET_ENTRIES);
	if (ret < 0) {
		printf("insert X -> %s, table is only %.1f%% full\n",
		       ret == -ENOSPC ? "-ENOSPC" : "error",
		       100.0 * rte_hash_count(h) / SMALL_ENTRIES);
	} else {
		int32_t xb = after[ret + 1];
		printf("insert X ok, %d entr%s moved, X in bucket %d (%s)\n",
		       moved, moved == 1 ? "y" : "ies", xb,
		       xb == (int32_t)c[0] ? "its primary" : "its secondary");
	}
	rte_hash_free(h);
}

/* walk every bucket: is each entry in its primary bucket? */
static void dist_row(const struct rte_hash *h, uint32_t n)
{
	uint32_t prim = 0, sec = 0;
	const char *ks = h->key_store;

	for (uint32_t b = 0; b < h->num_buckets; b++)
		for (int s = 0; s < RTE_HASH_BUCKET_ENTRIES; s++) {
			uint32_t idx = h->buckets[b].key_idx[s];
			if (idx == EMPTY_SLOT)
				continue;
			const struct rte_hash_key *kk = (const void *)
				(ks + (size_t)idx * h->key_entry_size);
			if (prim_of(h, rte_hash_hash(h, kk->key)) == b)
				prim++;
			else
				sec++;
		}
	printf("  %5.1f    %6.1f%%       %6.1f%%\n", 100.0 * (prim + sec) / n,
	       100.0 * prim / (prim + sec), 100.0 * sec / (prim + sec));
}

static void distribution(void)
{
	const uint32_t n = 1 << 16;
	struct rte_hash *h = make("dist", n, 0);
	static const uint32_t marks[] = { 25, 50, 75, 90, 95 };
	unsigned int m = 0;

	printf("\n  %% used   in primary   in secondary   (%u entries, random keys)\n", n);
	for (;;) {
		uint32_t k = (uint32_t)rte_rand();
		if (rte_hash_add_key(h, &k) == -ENOSPC)
			break;			/* first failure: stop */
		if (m < RTE_DIM(marks) &&
		    (uint64_t)rte_hash_count(h) * 100 >= (uint64_t)marks[m] * n) {
			dist_row(h, n);
			m++;
		}
	}
	dist_row(h, n);				/* at the first -ENOSPC */
	rte_hash_free(h);
}

int main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	rte_srand(17);

	printf("== forced displacement chains (%u entries = %u buckets of %d) ==\n",
	       SMALL_ENTRIES, SMALL_ENTRIES / RTE_HASH_BUCKET_ENTRIES,
	       RTE_HASH_BUCKET_ENTRIES);
	for (int len = 1; len <= 5; len++)
		chain_demo(len);

	printf("\n== where do entries live as the table fills? ==");
	distribution();

	rte_eal_cleanup();
	return 0;
}
