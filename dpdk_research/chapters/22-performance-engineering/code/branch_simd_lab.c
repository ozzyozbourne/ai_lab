/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 22: branch_simd_lab.c - branch hints, application SIMD, rte_memcpy.
 *
 * Part A  likely()/unlikely(): classify 1 Mi packet lengths as small (<=128)
 *         or large. Three inputs: 99% small (predictable), 50/50 in random
 *         order (unpredictable), 50/50 sorted (predictable again). Each loop
 *         is compiled three times: no hint, likely(small), unlikely(small).
 *         Lesson: the hardware predictor decides the speed; the hint only
 *         changes code layout (which path is the fall-through).
 *
 * Part B  IPv4 header checksum of 4096 headers, scalar (rte_ipv4_cksum) vs
 *         hand-written SSE4.1 / AVX2 / AVX-512 intrinsics that compute 4 / 8
 *         / 16 headers at once (one header per SIMD lane). Each SIMD function
 *         carries its own __attribute__((target(...))) so the file can be
 *         built for a baseline CPU; at run time rte_cpu_get_flag_enabled()
 *         and rte_vect_get_max_simd_bitwidth() decide which one is allowed.
 *         Every result is checked against rte_ipv4_cksum().
 *
 * Part C  rte_memcpy() vs libc memcpy(), 16 B..4 KB, size known at compile
 *         time vs at run time, destination aligned vs unaligned.
 *
 *   ./branch_simd_lab -l 0 --no-pci --no-huge -m 64 --file-prefix=ch22-simd \
 *        [--force-max-simd-bitwidth=512] [-- --part A|B|C]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <getopt.h>
#include <inttypes.h>
#include <immintrin.h>

#include <rte_eal.h>
#include <rte_common.h>
#include <rte_cycles.h>
#include <rte_random.h>
#include <rte_branch_prediction.h>
#include <rte_vect.h>
#include <rte_cpuflags.h>
#include <rte_memcpy.h>
#include <rte_ip4.h>

#include "ch22_stats.h"

/* ====================== Part A: branch hints ========================= */
#define NPKT (1u << 20)

/* noinline + different work in each arm: the compiler cannot turn the
 * branch into a branch-free cmov, so the CPU really has to predict it. */
static __rte_noinline __rte_hot uint64_t
fast_small(uint16_t len) { return len * 3u; }

static __rte_noinline __rte_cold uint64_t
slow_large(uint16_t len) { return (len >> 1) ^ 0x55u; }

#define DEFINE_CLASSIFY(name, COND)                                   \
static double                                                         \
name(const uint16_t *len, uint32_t n)                                 \
{                                                                     \
	uint64_t acc = 0, t0 = rte_rdtsc_precise();                   \
	uint32_t i;                                                   \
	for (i = 0; i < n; i++) {                                     \
		if (COND(len[i] <= 128))                              \
			acc += fast_small(len[i]);                    \
		else                                                  \
			acc += slow_large(len[i]);                    \
	}                                                             \
	keep(acc);                                                    \
	return (double)(rte_rdtsc_precise() - t0) / n;                \
}
#define NOHINT(x) (x)
DEFINE_CLASSIFY(classify_plain, NOHINT)
DEFINE_CLASSIFY(classify_likely, likely)
DEFINE_CLASSIFY(classify_unlikely, unlikely)

static int
u16_cmp(const void *a, const void *b)
{
	return (int)*(const uint16_t *)a - (int)*(const uint16_t *)b;
}

static void
part_a(void)
{
	static const char *const dname[] = {
		"99% small, random order", "50/50, random order", "50/50, sorted"
	};
	double (*const fn[])(const uint16_t *, uint32_t) = {
		classify_plain, classify_likely, classify_unlikely
	};
	uint16_t *len = malloc(NPKT * sizeof(*len));
	int d, f, r;
	uint32_t i;

	if (len == NULL)
		rte_exit(EXIT_FAILURE, "part_a: out of memory\n");
	printf("\n== Part A: branch hints (cycles per packet, median of 5 [min-max]) ==\n");
	printf("%-26s %18s %18s %18s\n", "input", "no hint", "likely(small)",
	       "unlikely(small)");
	for (d = 0; d < 3; d++) {
		for (i = 0; i < NPKT; i++) {
			int small = d == 0 ? rte_rand_max(100) < 99 : rte_rand_max(2);
			len[i] = small ? 64 + rte_rand_max(65) : 129 + rte_rand_max(1390);
		}
		if (d == 2)
			qsort(len, NPKT, sizeof(*len), u16_cmp);
		printf("%-26s", dname[d]);
		for (f = 0; f < 3; f++) {
			double v[NRUNS];
			struct stat5 s;

			fn[f](len, NPKT);                      /* warm-up */
			for (r = 0; r < NRUNS; r++)
				v[r] = fn[f](len, NPKT);
			s = stats5(v, NRUNS);
			printf("   %5.2f [%5.2f-%5.2f]", s.med, s.min, s.max);
		}
		putchar('\n');
	}
	free(len);
}

/* ===================== Part B: SIMD checksum ========================= */
#define NHDR 4096
#define STRIDE 64          /* one header per 64 B, like one per mbuf line */

static uint8_t hdrbuf[NHDR * STRIDE] __rte_cache_aligned;
static uint16_t out[NHDR], ref[NHDR];

static inline const struct rte_ipv4_hdr *
hdr(int i)
{
	return (const struct rte_ipv4_hdr *)&hdrbuf[i * STRIDE];
}

/* fold a 32-bit one's-complement sum to 16 bits and complement it */
static inline uint16_t
fold(uint32_t s)
{
	s = (s & 0xffff) + (s >> 16);
	s = (s & 0xffff) + (s >> 16);
	return (uint16_t)~s;
}

static void
ck_scalar(void)
{
	int i;

	for (i = 0; i < NHDR; i++)
		out[i] = rte_ipv4_cksum(hdr(i));
}

/* SIMD idea: lane k holds header k of the group. For each of the five
 * 32-bit words of the header we add its low and high 16 bits to the lane's
 * accumulator; then fold each lane. No horizontal adds are needed. */
__attribute__((target("sse4.1")))
static void
ck_sse(void)
{
	int i, w;

	for (i = 0; i < NHDR; i += 4) {
		__m128i acc = _mm_setzero_si128();
		const __m128i lo = _mm_set1_epi32(0xffff);

		for (w = 0; w < 5; w++) {
			/* SSE has no gather: assemble the 4 lanes by hand */
			__m128i v = _mm_set_epi32(
				*(const int *)((const uint8_t *)hdr(i + 3) + 4 * w),
				*(const int *)((const uint8_t *)hdr(i + 2) + 4 * w),
				*(const int *)((const uint8_t *)hdr(i + 1) + 4 * w),
				*(const int *)((const uint8_t *)hdr(i + 0) + 4 * w));
			acc = _mm_add_epi32(acc, _mm_and_si128(v, lo));
			acc = _mm_add_epi32(acc, _mm_srli_epi32(v, 16));
		}
		/* fold in SIMD too: (s & 0xffff) + (s >> 16), twice, then ~ */
		acc = _mm_add_epi32(_mm_and_si128(acc, lo), _mm_srli_epi32(acc, 16));
		acc = _mm_add_epi32(_mm_and_si128(acc, lo), _mm_srli_epi32(acc, 16));
		acc = _mm_andnot_si128(acc, lo);
		out[i + 0] = (uint16_t)_mm_extract_epi32(acc, 0);
		out[i + 1] = (uint16_t)_mm_extract_epi32(acc, 1);
		out[i + 2] = (uint16_t)_mm_extract_epi32(acc, 2);
		out[i + 3] = (uint16_t)_mm_extract_epi32(acc, 3);
	}
}

__attribute__((target("avx2")))
static void
ck_avx2(void)
{
	const __m256i lane = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
	const __m256i off = _mm256_mullo_epi32(lane, _mm256_set1_epi32(STRIDE));
	const __m256i lo = _mm256_set1_epi32(0xffff);
	int i, w;

	for (i = 0; i < NHDR; i += 8) {
		const int *base = (const int *)(const void *)&hdrbuf[i * STRIDE];
		__m256i acc = _mm256_setzero_si256();

		for (w = 0; w < 5; w++) {
			/* one gather fetches word w of 8 headers 64 B apart */
			__m256i v = _mm256_i32gather_epi32(base + w, off, 1);
			acc = _mm256_add_epi32(acc, _mm256_and_si256(v, lo));
			acc = _mm256_add_epi32(acc, _mm256_srli_epi32(v, 16));
		}
		acc = _mm256_add_epi32(_mm256_and_si256(acc, lo), _mm256_srli_epi32(acc, 16));
		acc = _mm256_add_epi32(_mm256_and_si256(acc, lo), _mm256_srli_epi32(acc, 16));
		acc = _mm256_andnot_si256(acc, lo);
		/* narrow 8 x 32-bit lanes to 8 x 16-bit and store 16 bytes */
		{
			__m128i a = _mm256_castsi256_si128(acc);
			__m128i b = _mm256_extracti128_si256(acc, 1);
			_mm_storeu_si128((__m128i *)&out[i], _mm_packus_epi32(a, b));
		}
	}
}

__attribute__((target("avx512f")))
static void
ck_avx512(void)
{
	const __m512i lane = _mm512_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7, 8, 9,
					       10, 11, 12, 13, 14, 15);
	const __m512i off = _mm512_mullo_epi32(lane, _mm512_set1_epi32(STRIDE));
	const __m512i lo = _mm512_set1_epi32(0xffff);
	int i, w;

	for (i = 0; i < NHDR; i += 16) {
		const int *base = (const int *)(const void *)&hdrbuf[i * STRIDE];
		__m512i acc = _mm512_setzero_si512();

		for (w = 0; w < 5; w++) {
			__m512i v = _mm512_i32gather_epi32(off, base + w, 1);
			acc = _mm512_add_epi32(acc, _mm512_and_si512(v, lo));
			acc = _mm512_add_epi32(acc, _mm512_srli_epi32(v, 16));
		}
		acc = _mm512_add_epi32(_mm512_and_si512(acc, lo), _mm512_srli_epi32(acc, 16));
		acc = _mm512_add_epi32(_mm512_and_si512(acc, lo), _mm512_srli_epi32(acc, 16));
		acc = _mm512_andnot_si512(acc, lo);
		_mm256_storeu_si256((__m256i *)&out[i], _mm512_cvtepi32_epi16(acc));
	}
}

struct ck_path {
	const char *name;
	void (*fn)(void);
	unsigned int bits;               /* SIMD width the path needs */
	enum rte_cpu_flag_t flag;        /* CPU feature the path needs */
};

static const struct ck_path paths[] = {
	{"scalar (rte_ipv4_cksum)", ck_scalar, 64, RTE_CPUFLAG_SSE2},
	{"SSE4.1, 4 hdr/iter", ck_sse, 128, RTE_CPUFLAG_SSE4_1},
	{"AVX2, 8 hdr/iter (gather)", ck_avx2, 256, RTE_CPUFLAG_AVX2},
	{"AVX-512F, 16 hdr/iter", ck_avx512, 512, RTE_CPUFLAG_AVX512F},
};

static void
part_b(void)
{
	uint16_t maxbits = rte_vect_get_max_simd_bitwidth();
	int i, p, chosen = 0;

	for (i = 0; i < NHDR; i++) {
		struct rte_ipv4_hdr *h = (struct rte_ipv4_hdr *)&hdrbuf[i * STRIDE];
		uint64_t r1 = rte_rand(), r2 = rte_rand();

		memcpy(h, &r1, 8);
		memcpy((uint8_t *)h + 8, &r2, 8);
		h->version_ihl = RTE_IPV4_VHL_DEF;       /* 20-byte header */
		h->src_addr = (uint32_t)rte_rand();
		h->dst_addr = (uint32_t)rte_rand();
		h->hdr_checksum = 0;                     /* computed over 0 */
		ref[i] = rte_ipv4_cksum(h);
	}

	/* the run-time decision a DPDK application should make */
	for (p = 0; p < (int)RTE_DIM(paths); p++)
		if (paths[p].bits <= maxbits &&
		    rte_cpu_get_flag_enabled(paths[p].flag) > 0)
			chosen = p;

	printf("\n== Part B: IPv4 header checksum of %d headers (64 B apart) ==\n", NHDR);
	printf("rte_vect_get_max_simd_bitwidth() = %u; CPU flags: SSE4.1=%d AVX2=%d AVX512F=%d\n",
	       maxbits, rte_cpu_get_flag_enabled(RTE_CPUFLAG_SSE4_1),
	       rte_cpu_get_flag_enabled(RTE_CPUFLAG_AVX2),
	       rte_cpu_get_flag_enabled(RTE_CPUFLAG_AVX512F));
	printf("%-28s %10s %8s %8s  %-8s %s\n", "path", "cyc/hdr", "min", "max",
	       "check", "allowed?");
	for (p = 0; p < (int)RTE_DIM(paths); p++) {
		double v[NRUNS];
		struct stat5 s;
		int r, k, bad = 0, allowed = paths[p].bits <= maxbits &&
			rte_cpu_get_flag_enabled(paths[p].flag) > 0;

		if (rte_cpu_get_flag_enabled(paths[p].flag) <= 0) {
			printf("%-28s   (CPU lacks the instructions: never call it)\n",
			       paths[p].name);
			continue;
		}
		paths[p].fn();                                /* warm-up */
		for (r = 0; r < NRUNS; r++) {
			uint64_t t0 = rte_rdtsc_precise();

			for (k = 0; k < 200; k++) {
				paths[p].fn();
				keep(out[k]);
			}
			v[r] = (double)(rte_rdtsc_precise() - t0) / (200.0 * NHDR);
		}
		for (k = 0; k < NHDR; k++)
			bad += out[k] != ref[k];
		s = stats5(v, NRUNS);
		printf("%-28s %10.2f %8.2f %8.2f  %-8s %s%s\n", paths[p].name, s.med,
		       s.min, s.max, bad ? "MISMATCH" : "ok",
		       allowed ? "yes" : "no (above max SIMD width)",
		       p == chosen ? "  <= selected" : "");
	}
	printf("selected path: %s\n", paths[chosen].name);
}

/* ====================== Part C: rte_memcpy sweep ===================== */
#define REPS 20000
static uint8_t src_buf[4096 + 64] __rte_cache_aligned;
static uint8_t dst_buf[4096 + 64] __rte_cache_aligned;

/* The empty asm with a "memory" clobber after each copy stops the compiler
 * from merging or deleting the REPS identical copies. */
#define BARRIER() __asm__ volatile("" ::: "memory")

/* size known at compile time: one function per size and implementation */
#define DEFINE_CONST(N)                                                     \
static __rte_noinline double cst_libc_##N(uint8_t *d)                       \
{ uint64_t t0 = rte_rdtsc_precise(); int k;                                 \
  for (k = 0; k < REPS; k++) { memcpy(d, src_buf, N); BARRIER(); }         \
  return (double)(rte_rdtsc_precise() - t0) / REPS; }                       \
static __rte_noinline double cst_rte_##N(uint8_t *d)                        \
{ uint64_t t0 = rte_rdtsc_precise(); int k;                                 \
  for (k = 0; k < REPS; k++) { rte_memcpy(d, src_buf, N); BARRIER(); }     \
  return (double)(rte_rdtsc_precise() - t0) / REPS; }
DEFINE_CONST(16) DEFINE_CONST(32) DEFINE_CONST(64) DEFINE_CONST(128)
DEFINE_CONST(256) DEFINE_CONST(512) DEFINE_CONST(1024) DEFINE_CONST(4096)

/* size known only at run time */
static __rte_noinline double
var_libc(uint8_t *d, size_t n)
{
	uint64_t t0 = rte_rdtsc_precise();
	int k;

	for (k = 0; k < REPS; k++) { memcpy(d, src_buf, n); BARRIER(); }
	return (double)(rte_rdtsc_precise() - t0) / REPS;
}

static __rte_noinline double
var_rte(uint8_t *d, size_t n)
{
	uint64_t t0 = rte_rdtsc_precise();
	int k;

	for (k = 0; k < REPS; k++) { rte_memcpy(d, src_buf, n); BARRIER(); }
	return (double)(rte_rdtsc_precise() - t0) / REPS;
}

struct cst_pair {
	size_t n;
	double (*libc)(uint8_t *);
	double (*rte)(uint8_t *);
};
#define CP(N) { N, cst_libc_##N, cst_rte_##N }
static const struct cst_pair cst[] = {
	CP(16), CP(32), CP(64), CP(128), CP(256), CP(512), CP(1024), CP(4096)
};

/* median of 5 for one cell; fn is called as fn(dst, n, which) */
static double
cell(int kind, int ci, uint8_t *d, double *mn, double *mx)
{
	volatile size_t n = cst[ci].n;   /* volatile: the compiler cannot see n */
	double v[NRUNS];
	struct stat5 s;
	int r;

	for (r = 0; r <= NRUNS; r++) {
		double c = kind == 0 ? cst[ci].libc(d) : kind == 1 ? cst[ci].rte(d) :
			   kind == 2 ? var_libc(d, n) : var_rte(d, n);
		if (r > 0)                       /* run 0 is the warm-up */
			v[r - 1] = c;
	}
	s = stats5(v, NRUNS);
	*mn = s.min;
	*mx = s.max;
	return s.med;
}

static void
part_c(void)
{
	static const char *const kname[] = {
		"memcpy const", "rte_memcpy const", "memcpy var", "rte_memcpy var"
	};
	int a, ci, k;

	printf("\n== Part C: rte_memcpy vs memcpy (cycles per copy, median of 5; L1-resident buffers) ==\n");
	printf("build: __AVX2__=%d __AVX512F__=%d RTE_MEMCPY_AVX512=%d -> rte_memcpy uses the %s path\n",
#ifdef __AVX2__
	       1,
#else
	       0,
#endif
#ifdef __AVX512F__
	       1,
#else
	       0,
#endif
#ifdef RTE_MEMCPY_AVX512
	       1, "AVX-512"
#elif defined __AVX2__
	       0, "AVX2"
#else
	       0, "SSE/AVX"
#endif
	       );
	for (a = 0; a < 2; a++) {
		uint8_t *d = dst_buf + (a ? 1 : 0);

		printf("destination %s\n", a ? "UNALIGNED (dst+1)" : "64-byte aligned");
		printf("%6s", "bytes");
		for (k = 0; k < 4; k++)
			printf(" %21s", kname[k]);
		putchar('\n');
		for (ci = 0; ci < (int)RTE_DIM(cst); ci++) {
			printf("%6zu", cst[ci].n);
			for (k = 0; k < 4; k++) {
				double mn, mx, med = cell(k, ci, d, &mn, &mx);

				printf("  %6.1f [%5.1f-%5.1f]", med, mn, mx);
			}
			putchar('\n');
		}
	}
}

int
main(int argc, char **argv)
{
	const char *part = "ABC";
	int ret;

	ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	if (argc >= 3 && strcmp(argv[1], "--part") == 0)
		part = argv[2];

	printf("branch_simd_lab: TSC %.3f GHz, compiled with gcc %d.%d\n",
	       rte_get_tsc_hz() / 1e9, __GNUC__, __GNUC_MINOR__);
	if (strchr(part, 'A'))
		part_a();
	if (strchr(part, 'B'))
		part_b();
	if (strchr(part, 'C'))
		part_c();
	rte_eal_cleanup();
	return 0;
}
