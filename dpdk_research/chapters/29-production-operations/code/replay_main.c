/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 29: replay_main.c - a tiny coverage-guided fuzzer driver for
 * LLVMFuzzerTestOneInput(), for machines without the libFuzzer runtime.
 *
 *   ./fuzz_replay <corpus-dir | file> [iterations] [seed]
 *
 * 1. Replay: every file in the corpus is run once (this alone is a fast
 *    regression test: crashes found earlier live in the corpus forever).
 * 2. Mutate: pick a pool entry, apply 1-4 random mutations (byte flip,
 *    truncate, extend, tamper IHL / IP length / TCP data offset, insert a
 *    VLAN tag, re-segment), run it. If the parse took a branch combination
 *    never seen before (fuzz_last_path), keep the input in the pool: that is
 *    the "coverage feedback" loop of real fuzzers, with a 12-bit path mask
 *    standing in for compiler edge coverage.
 * 3. If a sanitizer aborts the process, a death callback first writes the
 *    input that triggered it to ./crash.bin, so it can be replayed:
 *    ./fuzz_replay crash.bin
 *
 * Built with gcc -fsanitize=address,undefined (see Makefile, target fuzz).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dirent.h>
#include <sys/stat.h>

#include "fuzz_parse.h"

#ifdef __SANITIZE_ADDRESS__
#include <sanitizer/common_interface_defs.h>
#endif

#define MAXLEN  2048
#define MAXPOOL 512

struct input { uint8_t d[MAXLEN]; size_t n; };

static struct input pool[MAXPOOL];
static unsigned int npool;
static uint8_t seen[1u << 12];          /* path masks already observed */
static unsigned long err_count[PERR_MAX];
static const char *err_name[PERR_MAX] = {
	"ok", "truncated", "bad-version", "bad-ihl", "bad-length",
	"bad-l4-length", "ext-chain"
};
static const uint8_t *cur_data;         /* what is being run right now */
static size_t cur_size;
static unsigned int shown;              /* "new path" lines printed */

/* xorshift64*: deterministic for a given seed, so runs are reproducible */
static uint64_t rng;
static uint32_t rnd(uint32_t n) {
	rng ^= rng >> 12; rng ^= rng << 25; rng ^= rng >> 27;
	return (uint32_t)((rng * 2685821657736338717ULL) >> 32) % (n ? n : 1);
}

static void on_death(void)
{
	FILE *f = fopen("crash.bin", "wb");
	if (f != NULL) {
		fwrite(cur_data, 1, cur_size, f);
		fclose(f);
		fprintf(stderr, "== fuzz_replay: input of %zu bytes saved to crash.bin\n",
			cur_size);
	}
}

static void run_one(const uint8_t *d, size_t n, const char *why)
{
	uint32_t p;

	cur_data = d;
	cur_size = n;
	LLVMFuzzerTestOneInput(d, n);
	err_count[fuzz_last_err]++;
	p = fuzz_last_path & 0xfff;
	if (!seen[p]) {
		seen[p] = 1;
		if (npool < MAXPOOL) {
			memcpy(pool[npool].d, d, n);
			pool[npool].n = n;
			npool++;
		}
		if (why != NULL && ++shown <= 8)
			printf("  new path 0x%03x (%s) via %s, pool=%u\n", p,
			       err_name[fuzz_last_err], why, npool);
	}
}

static int load_file(const char *path, struct input *in)
{
	FILE *f = fopen(path, "rb");
	if (f == NULL)
		return -1;
	in->n = fread(in->d, 1, MAXLEN, f);
	fclose(f);
	return 0;
}

/* Offset of the IPv4/IPv6 header if the seed is plain Ethernet (+VLANs). */
static size_t l3_off(const struct input *in)
{
	size_t off = 1 + 12;      /* byte 0 is the segmentation selector */
	while (off + 4 <= in->n && in->d[off] == 0x81 && in->d[off + 1] == 0x00)
		off += 4;
	return off + 2;
}

static const char *mutate(struct input *in)
{
	size_t l3 = l3_off(in);
	uint32_t k = rnd(9);

	switch (k) {
	case 0: if (in->n > 1) in->d[1 + rnd(in->n - 1)] ^= 1u << rnd(8);
		return "bit-flip";
	case 1: if (in->n > 2) in->n = 1 + rnd(in->n - 1);
		return "truncate";
	case 2: { size_t add = 1 + rnd(64);
		if (in->n + add < MAXLEN) { for (size_t i = 0; i < add; i++) in->d[in->n++] = rnd(256); }
		return "extend"; }
	case 3: if (l3 < in->n) in->d[l3] = (in->d[l3] & 0xf0) | rnd(16);
		return "ihl";                              /* IPv4 IHL nibble */
	case 4: if (l3 + 3 < in->n) { in->d[l3 + 2] = rnd(256); in->d[l3 + 3] = rnd(256); }
		return "ip-length";                        /* total/payload len */
	case 5: { size_t t = l3 + 20 + 12;            /* TCP data offset if no options */
		if (t < in->n) in->d[t] = (uint8_t)(rnd(16) << 4);
		return "tcp-doff"; }
	case 6: if (in->n + 4 < MAXLEN && in->n > 13) {   /* insert a VLAN tag */
			memmove(in->d + 17, in->d + 13, in->n - 13);
			in->d[13] = 0x81; in->d[14] = 0x00; in->d[15] = 0; in->d[16] = rnd(256);
			in->n += 4;
		}
		return "vlan-insert";
	case 7: in->d[0] = rnd(256);
		return "re-segment";
	default: if (in->n > 1) in->d[1 + rnd(in->n - 1)] = rnd(256);
		return "byte-set";
	}
}

int main(int argc, char **argv)
{
	unsigned long iters = argc > 2 ? strtoul(argv[2], NULL, 0) : 0;
	struct stat st;
	unsigned int seeds = 0, paths = 0;

	/* line-buffer stdout: if ASan aborts, everything printed so far is
	 * already out (a full buffer would be lost with the process) */
	setvbuf(stdout, NULL, _IOLBF, 0);
	rng = argc > 3 ? strtoull(argv[3], NULL, 0) : 2911;
	if (rng == 0)
		rng = 1;
#ifdef __SANITIZE_ADDRESS__
	__sanitizer_set_death_callback(on_death);
#else
	(void)on_death;
#endif
	if (argc < 2 || stat(argv[1], &st) != 0) {
		fprintf(stderr, "usage: %s <corpus-dir|file> [iterations] [seed]\n", argv[0]);
		return 2;
	}

	/* ---- 1. replay */
	if (S_ISDIR(st.st_mode)) {
		struct dirent **names;
		int n = scandir(argv[1], &names, NULL, alphasort);
		for (int i = 0; i < n; i++) {
			char p[4096];
			struct input in;
			if (names[i]->d_name[0] != '.') {
				snprintf(p, sizeof(p), "%s/%s", argv[1], names[i]->d_name);
				if (load_file(p, &in) == 0) {
					run_one(in.d, in.n, NULL);
					seeds++;
				}
			}
			free(names[i]);
		}
		free(n >= 0 ? names : NULL);
	} else {
		struct input in;
		load_file(argv[1], &in);
		run_one(in.d, in.n, NULL);
		seeds = 1;
	}
	for (unsigned int i = 0; i < (1u << 12); i++)
		paths += seen[i];
	printf("replayed %u input(s): %u distinct paths, pool=%u\n", seeds, paths, npool);

	/* ---- 2. mutate */
	for (unsigned long it = 0; it < iters && npool > 0; it++) {
		struct input in = pool[rnd(npool)];
		const char *why = mutate(&in);
		for (uint32_t extra = rnd(4); extra > 0; extra--)
			why = mutate(&in);
		run_one(in.d, in.n, why);
	}
	paths = 0;
	for (unsigned int i = 0; i < (1u << 12); i++)
		paths += seen[i];
	printf("done: %lu mutations, %u distinct paths, pool=%u\n", iters, paths, npool);
	printf("results:");
	for (int e = 0; e < PERR_MAX; e++)
		printf(" %s=%lu", err_name[e], err_count[e]);
	printf("\n");
	return 0;
}
