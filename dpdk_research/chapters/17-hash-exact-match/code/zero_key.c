/* SPDX-License-Identifier: BSD-3-Clause
 *
 * zero_key.c - Chapter 17 pitfall lab: the all-zero key and a zero seed.
 *
 * Found while writing hash_rcu.c for this chapter (DPDK 26.11.0):
 *
 *   rte_hash keeps slot 0 of its key store as an unused "dummy" entry, and
 *   that slot is all zeros. An empty bucket slot has signature 0 and key
 *   index 0. The update check in rte_hash_add_key*() (search_and_update()
 *   in lib/hash/rte_cuckoo_hash.c) compares signatures and then the key at
 *   key_idx WITHOUT first checking key_idx != EMPTY_SLOT. Lookups and
 *   deletes do check it.
 *
 *   So a key that is all zeros AND whose 16-bit signature (hash >> 16) is 0
 *   "matches" the dummy entry in an empty slot. With rte_hash_crc and
 *   hash_func_init_val = 0, CRC32C of an all-zero key is 0, so this is
 *   exactly what happens to key 0. If an empty slot comes before the real
 *   entry in the bucket, an update is not seen as an update: a second copy
 *   of the key is inserted (rte_hash_count() grows), and the data pointer is
 *   also written into the dummy slot.
 *
 * Fix in your application: use a non-zero hash_func_init_val, or never
 * insert an all-zero key. This program shows the symptom and the fix.
 *
 * Run:  ./zero_key -l 0 --no-pci --no-huge -m 64 --file-prefix=ch17-zero
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_hash.h>
#include <rte_hash_crc.h>

static void scenario(const char *name, uint32_t seed)
{
	struct rte_hash_parameters hp = {
		.name = name,
		.entries = 64,			/* 8 buckets of 8 slots */
		.key_len = sizeof(uint32_t),
		.hash_func = rte_hash_crc,
		.hash_func_init_val = seed,
		.socket_id = (int)rte_socket_id(),
	};
	struct rte_hash *h = rte_hash_create(&hp);
	if (h == NULL)
		rte_exit(EXIT_FAILURE, "create: %s\n", rte_strerror(rte_errno));

	uint32_t zero = 0, other = 1;
	hash_sig_t hz = rte_hash_hash(h, &zero);
	uint32_t bkt = hz & 7;
	/* find another key whose primary bucket is the same as key 0's */
	while ((rte_hash_hash(h, &other) & 7) != bkt)
		other++;

	printf("%s: hash_func_init_val=0x%08x  hash(key 0)=0x%08x  signature=0x%04x\n",
	       name, seed, hz, hz >> 16);

	rte_hash_add_key_data(h, &other, (void *)0x999);	/* takes slot 0 */
	rte_hash_add_key_data(h, &zero, (void *)0x111);		/* takes slot 1 */
	rte_hash_del_key(h, &other);				/* slot 0 empty again */
	printf("  after add(other), add(0), del(other):   count=%d\n",
	       rte_hash_count(h));

	int ret = rte_hash_add_key_data(h, &zero, (void *)0x222);	/* an UPDATE */
	printf("  add_key_data(0, 0x222) returned %d:        count=%d %s\n", ret,
	       rte_hash_count(h), rte_hash_count(h) == 1 ? "(correct)" :
	       "<-- key 0 is now stored twice");

	uint32_t it = 0;
	const void *k;
	void *d;
	int32_t pos;
	while ((pos = rte_hash_iterate(h, &k, &d, &it)) >= 0)
		printf("    iterate: key %u  position %d  data %p\n",
		       *(const uint32_t *)k, pos, d);
	rte_hash_free(h);
}

int main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	scenario("seed0", 0);		/* the trap */
	printf("\n");
	scenario("seed_nz", 0x9e3779b9);	/* the fix: any non-zero seed */
	rte_eal_cleanup();
	return 0;
}
