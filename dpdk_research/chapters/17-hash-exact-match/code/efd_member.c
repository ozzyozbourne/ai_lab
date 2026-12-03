/* SPDX-License-Identifier: BSD-3-Clause
 *
 * efd_member.c - Chapter 17: how much memory does each exact-match
 * structure need for 100,000 flows, and what does it get wrong?
 *
 * The same 100k random 16-byte flow keys go into:
 *   rte_hash      stores every key, returns a position or data (no errors)
 *   rte_fbk_hash  4-byte keys only (here: the 32-bit source address)
 *   EFD           stores NO keys in the lookup table; maps key -> small
 *                 value (a "target", 0..3 here). Unknown keys still get a
 *                 value: EFD cannot say "not present".
 *   member HT     16-bit signatures in a cuckoo-like table: "which set?"
 *   member vBF    a vector of Bloom filters, one per set
 * Then 100k keys that were never inserted are looked up to measure false
 * positives.
 *
 * Memory is measured as the growth of the DPDK heap
 * (rte_malloc_get_socket_stats().heap_allocsz_bytes) across *_create().
 * The EFD and member libraries log their internal sizes at DEBUG level;
 * run with --log-level=lib.efd:debug --log-level=lib.member:debug to see them.
 *
 * Run:  ./efd_member -l 0 --no-pci --no-huge -m 256 --file-prefix=ch17-efd
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_malloc.h>
#include <rte_random.h>
#include <rte_cycles.h>
#include <rte_hash.h>
#include <rte_hash_crc.h>
#include <rte_jhash.h>
#include <rte_fbk_hash.h>
#include <rte_efd.h>
#include <rte_member.h>

#define NFLOWS   100000
#define NTARGETS 4		/* e.g. four backend servers */

struct flow_key {
	uint32_t src_ip, dst_ip;
	uint16_t src_port, dst_port;
	uint8_t  proto, pad[3];
};

static struct flow_key in[NFLOWS];	/* inserted */
static struct flow_key out[NFLOWS];	/* never inserted */
static uint8_t target[NFLOWS];		/* the value we want back */

static void make_key(struct flow_key *k)
{
	memset(k, 0, sizeof(*k));
	k->src_ip = (uint32_t)rte_rand();
	k->dst_ip = (uint32_t)rte_rand();
	k->src_port = (uint16_t)rte_rand();
	k->dst_port = (uint16_t)rte_rand();
	k->proto = 17;
}

static size_t heap_used(void)
{
	struct rte_malloc_socket_stats st;
	rte_malloc_get_socket_stats((int)rte_socket_id(), &st);
	return st.heap_allocsz_bytes;
}

static void row(const char *name, size_t bytes, const char *stores,
		uint32_t wrong_known, double fp_pct, const char *note)
{
	printf("  %-12s %9.2f MiB %7.1f B/key  %-8s %6u      %7.3f%%   %s\n",
	       name, bytes / 1048576.0, (double)bytes / NFLOWS, stores,
	       wrong_known, fp_pct, note);
}

int main(int argc, char **argv)
{
	unsigned int socket;
	size_t before, sz;
	uint32_t i, wrong, fp;
	char note[96];

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	socket = rte_socket_id();

	rte_srand(1717);
	for (i = 0; i < NFLOWS; i++) {
		make_key(&in[i]);
		make_key(&out[i]);
		target[i] = (uint8_t)rte_rand_max(NTARGETS);
	}

	printf("%d flows, 16-byte keys, values 0..%d\n\n", NFLOWS, NTARGETS - 1);
	printf("  structure    memory      per key   keys?    wrong(known)  false pos  notes\n");

	/* ---- rte_hash: the reference, stores the keys ---------------------- */
	before = heap_used();
	struct rte_hash_parameters hp = {
		.name = "em_hash", .entries = NFLOWS, .key_len = sizeof(struct flow_key),
		.hash_func = rte_hash_crc, .hash_func_init_val = 0x9e3779b9,
		.socket_id = (int)socket, .extra_flag = RTE_HASH_EXTRA_FLAGS_EXT_TABLE,
	};
	struct rte_hash *h = rte_hash_create(&hp);
	if (h == NULL)
		rte_exit(EXIT_FAILURE, "hash: %s\n", rte_strerror(rte_errno));
	sz = heap_used() - before;
	for (i = 0; i < NFLOWS; i++)
		rte_hash_add_key_data(h, &in[i], (void *)(uintptr_t)target[i]);
	for (wrong = 0, i = 0; i < NFLOWS; i++) {
		void *d;
		if (rte_hash_lookup_data(h, &in[i], &d) < 0 || (uintptr_t)d != target[i])
			wrong++;
	}
	for (fp = 0, i = 0; i < NFLOWS; i++)
		fp += rte_hash_lookup(h, &out[i]) >= 0;
	row("rte_hash", sz, "yes", wrong, 100.0 * fp / NFLOWS, "exact: misses say -ENOENT");
	rte_hash_free(h);

	/* ---- rte_fbk_hash: 4-byte key -> 16-bit value ----------------------
	 * No cuckoo moves: a key can only live in its one bucket, so a full
	 * bucket means a failed add. Try 4 and 16 entries per bucket. */
	static const uint32_t per_bucket[] = { 4, 16 };
	for (unsigned int b = 0; b < RTE_DIM(per_bucket); b++) {
		char name[32], label[24], note[96];
		snprintf(name, sizeof(name), "em_fbk%u", per_bucket[b]);
		before = heap_used();
		struct rte_fbk_hash_params fp_params = {
			.name = name, .entries = 1 << 18,
			.entries_per_bucket = per_bucket[b],
			.socket_id = (int)socket,
			.hash_func = NULL,	/* default: CRC32C of the 4 bytes */
			.init_val = 0,
		};
		struct rte_fbk_hash_table *fbk = rte_fbk_hash_create(&fp_params);
		if (fbk == NULL)
			rte_exit(EXIT_FAILURE, "fbk: %s\n", rte_strerror(rte_errno));
		sz = heap_used() - before;
		uint32_t fbk_fail = 0;
		for (i = 0; i < NFLOWS; i++)	/* key = source IP only */
			if (rte_fbk_hash_add_key(fbk, in[i].src_ip, target[i]) < 0)
				fbk_fail++;
		for (wrong = 0, i = 0; i < NFLOWS; i++)
			if (rte_fbk_hash_lookup(fbk, in[i].src_ip) != target[i])
				wrong++;
		for (fp = 0, i = 0; i < NFLOWS; i++)
			fp += rte_fbk_hash_lookup(fbk, out[i].src_ip) >= 0;
		snprintf(label, sizeof(label), "fbk %u/bkt", per_bucket[b]);
		snprintf(note, sizeof(note), "4-byte key; %u adds failed (bucket full), load %.2f",
			 fbk_fail, rte_fbk_hash_get_load_factor(fbk));
		row(label, sz, "yes", wrong, 100.0 * fp / NFLOWS, note);
		rte_fbk_hash_free(fbk);
	}

	/* ---- EFD: key -> value, keys not kept in the online table ---------- */
	before = heap_used();
	struct rte_efd_table *efd = rte_efd_create("em_efd", NFLOWS,
			sizeof(struct flow_key), 1ULL << socket, (uint8_t)socket);
	if (efd == NULL)
		rte_exit(EXIT_FAILURE, "efd: %s\n", rte_strerror(rte_errno));
	sz = heap_used() - before;
	uint32_t warn = 0, failed = 0;
	for (i = 0; i < NFLOWS; i++) {
		int r = rte_efd_update(efd, socket, &in[i], target[i]);
		if (r == RTE_EFD_UPDATE_WARN_GROUP_FULL)
			warn++;
		else if (r == RTE_EFD_UPDATE_FAILED)
			failed++;
	}
	for (wrong = 0, i = 0; i < NFLOWS; i++)
		if (rte_efd_lookup(efd, socket, &in[i]) != target[i])
			wrong++;
	uint32_t hist[256] = {0};
	for (i = 0; i < NFLOWS; i++)
		hist[rte_efd_lookup(efd, socket, &out[i])]++;
	snprintf(note, sizeof(note), "unknown keys -> 0:%u 1:%u 2:%u 3:%u other:%u",
		 hist[0], hist[1], hist[2], hist[3],
		 NFLOWS - hist[0] - hist[1] - hist[2] - hist[3]);
	row("EFD (all)", sz, "offline", wrong, 100.0, note);
	if (warn || failed)
		printf("               (%u WARN_GROUP_FULL, %u FAILED updates)\n", warn, failed);
	rte_efd_free(efd);

	/* ---- member, hash-table mode (non-cache) --------------------------- */
	before = heap_used();
	struct rte_member_parameters mp = {
		.name = "em_ht", .type = RTE_MEMBER_TYPE_HT, .is_cache = 0,
		.num_keys = 1 << 17, .key_len = sizeof(struct flow_key),
		.prim_hash_seed = 1, .sec_hash_seed = 2, .socket_id = (int)socket,
	};
	struct rte_member_setsum *ht = rte_member_create(&mp);
	if (ht == NULL)
		rte_exit(EXIT_FAILURE, "member HT: %s\n", rte_strerror(rte_errno));
	sz = heap_used() - before;
	for (i = 0; i < NFLOWS; i++)	/* set ids start at 1; 0 = no match */
		rte_member_add(ht, &in[i], (member_set_t)(target[i] + 1));
	for (wrong = 0, i = 0; i < NFLOWS; i++) {
		member_set_t s;
		if (rte_member_lookup(ht, &in[i], &s) != 1 || s != target[i] + 1)
			wrong++;
	}
	for (fp = 0, i = 0; i < NFLOWS; i++) {
		member_set_t s;
		fp += rte_member_lookup(ht, &out[i], &s);
	}
	row("member HT", sz, "sigs", wrong, 100.0 * fp / NFLOWS, "16-bit signatures, 16/bucket");
	rte_member_free(ht);

	/* ---- member, vector of Bloom filters, three target FP rates -------- */
	static const float rates[] = { 0.1f, 0.01f, 0.001f };
	for (unsigned int r = 0; r < RTE_DIM(rates); r++) {
		char name[32];
		snprintf(name, sizeof(name), "em_vbf%u", r);
		before = heap_used();
		struct rte_member_parameters vp = {
			.name = name, .type = RTE_MEMBER_TYPE_VBF,
			.num_keys = NFLOWS, .key_len = sizeof(struct flow_key),
			.num_set = NTARGETS, .false_positive_rate = rates[r],
			.prim_hash_seed = 11, .sec_hash_seed = 22, .socket_id = (int)socket,
		};
		struct rte_member_setsum *vbf = rte_member_create(&vp);
		if (vbf == NULL)
			rte_exit(EXIT_FAILURE, "member vBF: %s\n", rte_strerror(rte_errno));
		sz = heap_used() - before;
		for (i = 0; i < NFLOWS; i++)
			rte_member_add(vbf, &in[i], (member_set_t)(target[i] + 1));
		for (wrong = 0, i = 0; i < NFLOWS; i++) {
			member_set_t s;
			if (rte_member_lookup(vbf, &in[i], &s) != 1 || s != target[i] + 1)
				wrong++;
		}
		for (fp = 0, i = 0; i < NFLOWS; i++) {
			member_set_t s;
			fp += rte_member_lookup(vbf, &out[i], &s);
		}
		char label[24];
		snprintf(label, sizeof(label), "vBF fp=%g", (double)rates[r]);
		snprintf(note, sizeof(note), "%u bits x %u sets, %u hashes",
			 vbf->bits, vbf->num_set, vbf->num_hashes);
		row(label, sz, "no", wrong, 100.0 * fp / NFLOWS, note);
		rte_member_free(vbf);
	}

	printf("\nwrong(known): inserted keys that came back with a wrong or no answer.\n");
	printf("false pos: never-inserted keys that came back as present (EFD always answers).\n");
	rte_eal_cleanup();
	return 0;
}
