/* SPDX-License-Identifier: BSD-3-Clause
 *
 * acl_5tuple.c - multi-field classification with rte_acl.
 *
 *   1. Define the classic IPv4 5-tuple (proto, src, dst, sport, dport) as
 *      ACL fields over a raw IPv4+L4 header, add rules in TWO categories
 *      (category 0 = firewall verdict, category 1 = QoS class), build, and
 *      classify a handful of hand-made packets.
 *   2. Pitfalls with real return codes: categories=2 at classify time,
 *      a rule written in network byte order, adding rules after build.
 *   3. 2000 random rules, 64Ki random packets: classify with every
 *      algorithm (scalar, SSE, AVX2, AVX512x16, AVX512x32), check that they
 *      agree, time them (median/min/max of 5), and hit -ERANGE by giving
 *      rte_acl_build() a too-small max_size.
 *
 * Run:  ./acl_5tuple -l 0 --no-pci --no-huge -m 256 --file-prefix=ch18-acl
 *       ./acl_5tuple ... --force-max-simd-bitwidth=512 -- perf
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_acl.h>
#include <rte_ip.h>
#include <rte_udp.h>
#include <rte_byteorder.h>
#include <rte_cycles.h>
#include <rte_random.h>
#include <rte_malloc.h>
#include <rte_vect.h>

/* ---- 1. field layout --------------------------------------------------
 * The ACL engine reads the input 4 bytes at a time, one "input_index"
 * group per 4 bytes. Rule: the first field is 1 byte wide (it gets its own
 * group); the others fill 4-byte groups. Both 16-bit ports share group 3. */
enum { F_PROTO, F_SRC, F_DST, F_SPORT, F_DPORT, NUM_FIELDS };

static const struct rte_acl_field_def defs[NUM_FIELDS] = {
	{ .type = RTE_ACL_FIELD_TYPE_BITMASK, .size = sizeof(uint8_t),
	  .field_index = F_PROTO, .input_index = 0,
	  .offset = offsetof(struct rte_ipv4_hdr, next_proto_id) },
	{ .type = RTE_ACL_FIELD_TYPE_MASK, .size = sizeof(uint32_t),
	  .field_index = F_SRC, .input_index = 1,
	  .offset = offsetof(struct rte_ipv4_hdr, src_addr) },
	{ .type = RTE_ACL_FIELD_TYPE_MASK, .size = sizeof(uint32_t),
	  .field_index = F_DST, .input_index = 2,
	  .offset = offsetof(struct rte_ipv4_hdr, dst_addr) },
	{ .type = RTE_ACL_FIELD_TYPE_RANGE, .size = sizeof(uint16_t),
	  .field_index = F_SPORT, .input_index = 3,
	  .offset = sizeof(struct rte_ipv4_hdr) + offsetof(struct rte_udp_hdr, src_port) },
	{ .type = RTE_ACL_FIELD_TYPE_RANGE, .size = sizeof(uint16_t),
	  .field_index = F_DPORT, .input_index = 3,
	  .offset = sizeof(struct rte_ipv4_hdr) + offsetof(struct rte_udp_hdr, dst_port) },
};

RTE_ACL_RULE_DEF(acl_rule5, NUM_FIELDS);   /* struct acl_rule5 { data; field[5]; } */

/* Results (rule userdata). 0 always means "no rule matched". */
enum { ALLOW = 1, DROP = 2, QOS_VOICE = 10, QOS_BULK = 11, QOS_BE = 12, MGMT = 50 };
#define CAT_FW  (1u << 0)
#define CAT_QOS (1u << 1)

/* Build a rule in HOST byte order: values and masks/ranges. */
static struct acl_rule5 rule(uint32_t cats, int32_t prio, uint32_t userdata,
			     uint8_t proto, uint8_t proto_mask,
			     uint32_t src, uint8_t src_len, uint32_t dst, uint8_t dst_len,
			     uint16_t sp_lo, uint16_t sp_hi, uint16_t dp_lo, uint16_t dp_hi)
{
	struct acl_rule5 r;
	memset(&r, 0, sizeof(r));
	r.data.category_mask = cats;
	r.data.priority = prio;              /* higher wins */
	r.data.userdata = userdata;
	r.field[F_PROTO].value.u8 = proto;
	r.field[F_PROTO].mask_range.u8 = proto_mask;
	r.field[F_SRC].value.u32 = src;
	r.field[F_SRC].mask_range.u32 = src_len;   /* MASK type: prefix length */
	r.field[F_DST].value.u32 = dst;
	r.field[F_DST].mask_range.u32 = dst_len;
	r.field[F_SPORT].value.u16 = sp_lo;
	r.field[F_SPORT].mask_range.u16 = sp_hi;   /* RANGE type: upper bound */
	r.field[F_DPORT].value.u16 = dp_lo;
	r.field[F_DPORT].mask_range.u16 = dp_hi;
	return r;
}

#define ANY_IP 0, 0
#define ANY_PORT 0, 65535

static struct rte_acl_ctx *make_ctx(const char *name, const struct acl_rule5 *rules,
				    uint32_t n, uint32_t ncat, size_t max_size, int *rc)
{
	struct rte_acl_param p = {
		.name = name, .socket_id = SOCKET_ID_ANY,
		.rule_size = RTE_ACL_RULE_SZ(NUM_FIELDS), .max_rule_num = n + 8,
	};
	struct rte_acl_ctx *ctx = rte_acl_create(&p);
	if (ctx == NULL)
		rte_exit(EXIT_FAILURE, "rte_acl_create(%s) failed\n", name);
	*rc = rte_acl_add_rules(ctx, (const struct rte_acl_rule *)rules, n);
	if (*rc != 0)
		return ctx;
	struct rte_acl_config cfg = { .num_categories = ncat,
				      .num_fields = NUM_FIELDS, .max_size = max_size };
	memcpy(cfg.defs, defs, sizeof(defs));
	*rc = rte_acl_build(ctx, &cfg);      /* compile the rules into tries */
	return ctx;
}

/* A packet as the ACL sees it: raw IPv4 header + L4 ports, NETWORK order. */
struct pkt {
	struct rte_ipv4_hdr ip;
	struct rte_udp_hdr l4;
};

static void mkpkt(struct pkt *p, uint8_t proto, uint32_t s, uint32_t d,
		  uint16_t sp, uint16_t dp)
{
	memset(p, 0, sizeof(*p));
	p->ip.version_ihl = RTE_IPV4_VHL_DEF;
	p->ip.time_to_live = 64;
	p->ip.next_proto_id = proto;
	p->ip.src_addr = rte_cpu_to_be_32(s);
	p->ip.dst_addr = rte_cpu_to_be_32(d);
	p->l4.src_port = rte_cpu_to_be_16(sp);
	p->l4.dst_port = rte_cpu_to_be_16(dp);
}

static const char *res_name(uint32_t r)
{
	switch (r) {
	case 0: return "-";
	case ALLOW: return "ALLOW";
	case DROP: return "DROP";
	case QOS_VOICE: return "voice";
	case QOS_BULK: return "bulk";
	case QOS_BE: return "best-eff";
	case MGMT: return "MGMT";
	}
	return "?";
}

static size_t heap_used(void)
{
	struct rte_malloc_socket_stats s;
	rte_malloc_get_socket_stats(0, &s);
	return s.heap_allocsz_bytes;
}

/* ---------------------------------------------------------------------- */
static void small_demo(void)
{
	/*            cats             prio  result  proto mask  src              dst          sport     dport */
	struct acl_rule5 rules[] = {
		rule(CAT_FW,            1, ALLOW,     0, 0,    ANY_IP,                       ANY_IP, ANY_PORT, ANY_PORT),
		rule(CAT_FW,          100, DROP,      6, 0xff, ANY_IP,                       ANY_IP, ANY_PORT, 23, 23),
		rule(CAT_FW,          200, DROP,      0, 0,    RTE_IPV4(192, 0, 2, 0), 24,   ANY_IP, ANY_PORT, ANY_PORT),
		rule(CAT_FW,          300, ALLOW,     6, 0xff, RTE_IPV4(192, 0, 2, 10), 32,  ANY_IP, ANY_PORT, 22, 22),
		rule(CAT_QOS,           1, QOS_BE,    0, 0,    ANY_IP,                       ANY_IP, ANY_PORT, ANY_PORT),
		rule(CAT_QOS,          50, QOS_VOICE, 17, 0xff, ANY_IP,                      ANY_IP, ANY_PORT, 5060, 5061),
		rule(CAT_QOS,          50, QOS_BULK,  6, 0xff, ANY_IP,                       ANY_IP, 20, 21, ANY_PORT),
		/* one rule, two categories: management subnet always allowed, own class */
		rule(CAT_FW | CAT_QOS, 400, MGMT,     0, 0,    RTE_IPV4(10, 18, 255, 0), 24, ANY_IP, ANY_PORT, ANY_PORT),
	};
	int rc;
	struct rte_acl_ctx *ctx = make_ctx("ch18_small", rules, RTE_DIM(rules), 2, 0, &rc);
	printf("=== 1. 8 rules, 2 categories: build rc=%d ===\n", rc);

	static const struct { const char *d; uint8_t pr; uint32_t s, t; uint16_t sp, dp; } in[] = {
		{ "web: 10.18.0.5 -> 10.18.1.1 tcp 40000->443", 6,
		  RTE_IPV4(10, 18, 0, 5), RTE_IPV4(10, 18, 1, 1), 40000, 443 },
		{ "telnet: 10.18.0.5 -> 10.18.1.1 tcp ->23", 6,
		  RTE_IPV4(10, 18, 0, 5), RTE_IPV4(10, 18, 1, 1), 40000, 23 },
		{ "sip: 10.18.0.7 -> 10.18.1.9 udp ->5060", 17,
		  RTE_IPV4(10, 18, 0, 7), RTE_IPV4(10, 18, 1, 9), 5060, 5060 },
		{ "blocked net: 192.0.2.99 -> 10.18.1.1 udp ->53", 17,
		  RTE_IPV4(192, 0, 2, 99), RTE_IPV4(10, 18, 1, 1), 1234, 53 },
		{ "exception: 192.0.2.10 -> 10.18.1.1 tcp ->22", 6,
		  RTE_IPV4(192, 0, 2, 10), RTE_IPV4(10, 18, 1, 1), 50000, 22 },
		{ "ftp-data: 10.18.0.5 -> 10.18.1.1 tcp 20->6000", 6,
		  RTE_IPV4(10, 18, 0, 5), RTE_IPV4(10, 18, 1, 1), 20, 6000 },
		{ "mgmt telnet: 10.18.255.4 -> 10.18.1.1 tcp ->23", 6,
		  RTE_IPV4(10, 18, 255, 4), RTE_IPV4(10, 18, 1, 1), 40000, 23 },
	};
	enum { N = RTE_DIM(in) };
	struct pkt pk[N];
	const uint8_t *data[N];
	uint32_t res[N * RTE_ACL_MAX_CATEGORIES];
	for (unsigned i = 0; i < N; i++) {
		mkpkt(&pk[i], in[i].pr, in[i].s, in[i].t, in[i].sp, in[i].dp);
		data[i] = (const uint8_t *)&pk[i];
	}
	/* categories must be 1 or a multiple of RTE_ACL_RESULTS_MULTIPLIER (4):
	 * we built 2 categories, so classify with 4 and ignore results 2..3 */
	rc = rte_acl_classify(ctx, data, res, N, 4);
	printf("rte_acl_classify(..., categories=4) = %d\n", rc);
	printf("  %-48s %-8s %-8s\n", "packet", "cat0 fw", "cat1 qos");
	for (unsigned i = 0; i < N; i++)
		printf("  %-48s %-8s %-8s\n", in[i].d, res_name(res[i * 4 + 0]),
		       res_name(res[i * 4 + 1]));

	printf("\n=== 2. Pitfalls, with the real return codes ===\n");
	rc = rte_acl_classify(ctx, data, res, N, 2);
	printf("  classify with categories=2          -> %d (-EINVAL: must be 1 or a multiple of %u)\n",
	       rc, (unsigned)RTE_ACL_RESULTS_MULTIPLIER);
	/* add "DROP SIP" after the build: accepted, but the compiled tries are
	 * not touched until rte_acl_build() runs again (a full rebuild) */
	struct acl_rule5 sip_drop = rule(CAT_FW, 500, DROP, 17, 0xff, ANY_IP, ANY_IP,
					 ANY_PORT, 5060, 5061);
	rc = rte_acl_add_rules(ctx, (const struct rte_acl_rule *)&sip_drop, 1);
	rte_acl_classify(ctx, &data[2], res, 1, 4);
	printf("  add 'DROP udp 5060' after build      -> %d; sip packet now: %s (old tries)\n",
	       rc, res_name(res[0]));
	struct rte_acl_config cfg = { .num_categories = 2, .num_fields = NUM_FIELDS };
	memcpy(cfg.defs, defs, sizeof(defs));
	rc = rte_acl_build(ctx, &cfg);
	rte_acl_classify(ctx, &data[2], res, 1, 4);
	printf("  rte_acl_build() again                -> %d; sip packet now: %s\n",
	       rc, res_name(res[0]));
	rte_acl_free(ctx);

	/* byte order: the rule must be in host order, the packet in network order */
	struct acl_rule5 bad[] = {
		rule(CAT_FW, 10, DROP, 17, 0xff, rte_cpu_to_be_32(RTE_IPV4(192, 0, 2, 0)), 24,
		     ANY_IP, ANY_PORT, ANY_PORT),
	};
	struct acl_rule5 good[] = {
		rule(CAT_FW, 10, DROP, 17, 0xff, RTE_IPV4(192, 0, 2, 0), 24,
		     ANY_IP, ANY_PORT, ANY_PORT),
	};
	struct rte_acl_ctx *cb = make_ctx("ch18_bad", bad, 1, 1, 0, &rc);
	struct rte_acl_ctx *cg = make_ctx("ch18_good", good, 1, 1, 0, &rc);
	uint32_t rb, rg;
	rte_acl_classify(cb, &data[3], &rb, 1, 1);
	rte_acl_classify(cg, &data[3], &rg, 1, 1);
	printf("  src rule 192.0.2.0/24 given in network order -> %s, in host order -> %s\n",
	       res_name(rb), res_name(rg));
	rte_acl_free(cb);
	rte_acl_free(cg);
}

/* ---------------------------------------------------------------------- */
#define BIG_RULES 2000
#define BIG_PKTS  (1 << 16)
#define RUNS      5

static struct acl_rule5 big[BIG_RULES];
static struct pkt bpk[BIG_PKTS];
static const uint8_t *bdata[BIG_PKTS];
static uint32_t bres[BIG_PKTS], ref[BIG_PKTS];

static uint32_t rnd_prefix(uint8_t len)
{
	return len ? (RTE_IPV4(10, 0, 0, 0) | (rte_rand() & 0x00ffffff)) &
		     (uint32_t)(UINT64_MAX << (32 - len)) : 0;
}

static void make_big(void)
{
	static const uint8_t lens[] = { 0, 8, 16, 20, 24, 28, 32 };
	rte_srand(18);
	for (int i = 0; i < BIG_RULES; i++) {
		uint8_t sl = lens[rte_rand() % RTE_DIM(lens)], dl = lens[rte_rand() % RTE_DIM(lens)];
		uint16_t dp = rte_rand() % 1024, sp = 1024 + rte_rand() % 8192;
		int anyproto = rte_rand() % 4 == 0;
		big[i] = rule(CAT_FW, 1 + rte_rand() % 1000, 1 + i,
			      anyproto ? 0 : (rte_rand() & 1 ? 6 : 17), anyproto ? 0 : 0xff,
			      rnd_prefix(sl), sl, rnd_prefix(dl), dl,
			      sp, sp + rte_rand() % 4096, dp, dp + rte_rand() % 64);
	}
	for (int i = 0; i < BIG_PKTS; i++) {
		mkpkt(&bpk[i], rte_rand() & 1 ? 6 : 17,
		      RTE_IPV4(10, 0, 0, 0) | (rte_rand() & 0xffffff),
		      RTE_IPV4(10, 0, 0, 0) | (rte_rand() & 0xffffff),
		      1024 + rte_rand() % 12288, rte_rand() % 1100);
		bdata[i] = (const uint8_t *)&bpk[i];
	}
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

static void big_demo(int perf_only)
{
	static const struct { const char *n; enum rte_acl_classify_alg a; } alg[] = {
		{ "SCALAR", RTE_ACL_CLASSIFY_SCALAR }, { "SSE", RTE_ACL_CLASSIFY_SSE },
		{ "AVX2", RTE_ACL_CLASSIFY_AVX2 }, { "AVX512X16", RTE_ACL_CLASSIFY_AVX512X16 },
		{ "AVX512X32", RTE_ACL_CLASSIFY_AVX512X32 }, { "NEON", RTE_ACL_CLASSIFY_NEON },
		{ "DEFAULT", RTE_ACL_CLASSIFY_DEFAULT },
	};
	int rc;
	make_big();

	if (!perf_only) {
		printf("\n=== 3a. %d random rules: build with a 64 KiB max_size ===\n", BIG_RULES);
		struct rte_acl_ctx *c = make_ctx("ch18_small_max", big, BIG_RULES, 1, 64 << 10, &rc);
		printf("  rte_acl_build(max_size=64 KiB) = %d (-ERANGE = -%d)\n", rc, ERANGE);
		rte_acl_free(c);
	}

	size_t b = heap_used();
	uint64_t t0 = rte_rdtsc();
	struct rte_acl_ctx *ctx = make_ctx("ch18_big", big, BIG_RULES, 1, 0, &rc);
	uint64_t t1 = rte_rdtsc();
	if (rc != 0)
		rte_exit(EXIT_FAILURE, "big build failed: %d\n", rc);
	printf("\n=== 3b. %d rules, max_size=0 (no limit): build %.1f ms, %.2f MiB of heap ===\n",
	       BIG_RULES, (t1 - t0) * 1e3 / rte_get_tsc_hz(), (heap_used() - b) / 1048576.0);
	if (!perf_only)
		rte_acl_dump(ctx);

	printf("\n=== 3c. classify %d packets (1 category), bursts of 64; max SIMD bitwidth %u ===\n",
	       BIG_PKTS, rte_vect_get_max_simd_bitwidth());
	printf("  %-10s %-4s %12s  %s\n", "algorithm", "rc", "cycles/pkt", "(min, max of 5)   same results?");
	int have_ref = 0;
	for (unsigned k = 0; k < RTE_DIM(alg); k++) {
		/* rte_acl_set_ctx_classify() checks CPU flags AND the EAL SIMD
		 * limit; rte_acl_classify_alg() alone does not check either. */
		rc = rte_acl_set_ctx_classify(ctx, alg[k].a);
		if (rc != 0) {
			printf("  %-10s %-4d %12s\n", alg[k].n, rc, "not usable here");
			continue;
		}
		uint64_t cyc[RUNS];
		for (int r = 0; r < RUNS; r++) {
			uint64_t s = rte_rdtsc_precise();
			for (int i = 0; i < BIG_PKTS; i += 64)
				rte_acl_classify(ctx, &bdata[i], &bres[i], 64, 1);
			cyc[r] = rte_rdtsc_precise() - s;
		}
		qsort(cyc, RUNS, sizeof(cyc[0]), cmp_u64);
		int same = 1;
		if (!have_ref) { memcpy(ref, bres, sizeof(ref)); have_ref = 1; }
		else same = memcmp(ref, bres, sizeof(ref)) == 0;
		printf("  %-10s %-4d %12.1f  (%.1f, %.1f)   %s\n", alg[k].n, 0,
		       (double)cyc[RUNS / 2] / BIG_PKTS, (double)cyc[0] / BIG_PKTS,
		       (double)cyc[RUNS - 1] / BIG_PKTS, same ? "yes" : "NO");
	}
	unsigned hits = 0;
	for (int i = 0; i < BIG_PKTS; i++)
		hits += ref[i] != 0;
	printf("  %u of %d packets matched a rule\n", hits, BIG_PKTS);
	rte_acl_free(ctx);
}

int main(int argc, char **argv)
{
	int ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	int perf_only = (argc - ret > 1 && strcmp(argv[ret + 1], "perf") == 0);

	if (!perf_only)
		small_demo();
	big_demo(perf_only);
	rte_eal_cleanup();
	return 0;
}
