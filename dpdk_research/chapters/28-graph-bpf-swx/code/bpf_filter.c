/* SPDX-License-Identifier: BSD-3-Clause
 *
 * bpf_filter.c - eBPF in DPDK without clang (chapter 28).
 *
 * Part A  a hand-assembled eBPF program (struct rte_ebpf_insn[]) that
 *         returns 0 ("drop") for IPv4/UDP packets to port 2001 and 1 for
 *         everything else. The argument is a pointer to packet data.
 *         - first loaded with a WRONG size promise (64 bytes) to watch the
 *           verifier refuse it, then with the right one (128 bytes)
 *         - run over 1000 packets with the interpreter and with the x86 JIT
 *           (rte_bpf_exec_burst_ex, flags 0 vs RTE_BPF_EXEC_FLAG_JIT);
 *           results must be identical; timing = median of 5 runs
 * Part B  classic BPF: pcap_compile("udp dst port 2001") then
 *         rte_bpf_convert() -> rte_bpf_load(), and the same cBPF loaded with
 *         rte_bpf_load_ex(origin = RTE_BPF_ORIGIN_CBPF). The argument is an
 *         rte_mbuf pointer, loads go through rte_pktmbuf_read().
 * Part C  attach the Part A program to an Rx queue with
 *         rte_bpf_eth_rx_install(): rte_eth_rx_burst() then returns only
 *         packets the program kept.
 *
 * Packets come from two net_pcap ports reading the same bpf_in.pcap (made
 * by mkpcap.py): port 0 feeds Parts A/B, port 1 is used for Part C.
 *
 * Run (see run.sh):
 *   ./bpf_filter -l 0 --no-pci --no-huge -m 128 --file-prefix=ch28-bpf \
 *     --vdev=net_pcap0,rx_pcap=bpf_in.pcap,tx_pcap=/dev/null \
 *     --vdev=net_pcap1,rx_pcap=bpf_in.pcap,tx_pcap=/dev/null
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pcap/pcap.h>          /* pcap_compile(), struct bpf_program */
#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_cycles.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_bpf.h>
#include <rte_bpf_ethdev.h>

#define NB_PKTS 1000
#define REPEAT  200          /* timing: REPEAT bursts of NB_PKTS per run */
#define RUNS    5

/* eBPF opcodes, built from the fields documented in lib/bpf/bpf_def.h
 * (that header is not installed): class | size/op | mode/source.        */
#define OP_MOV64_IMM  0xb7   /* ALU64 | MOV | K : dst = imm              */
#define OP_ADD64_IMM  0x07   /* ALU64 | ADD | K : dst += imm             */
#define OP_ADD64_REG  0x0f   /* ALU64 | ADD | X : dst += src             */
#define OP_LSH64_IMM  0x67   /* ALU64 | LSH | K : dst <<= imm            */
#define OP_AND64_IMM  0x57   /* ALU64 | AND | K : dst &= imm             */
#define OP_LDX_B      0x71   /* LDX | MEM | B   : dst = *(u8 *)(src+off) */
#define OP_LDX_H      0x69   /* LDX | MEM | H   : dst = *(u16*)(src+off) */
#define OP_JNE_IMM    0x55   /* JMP | JNE | K   : if dst != imm goto +off */
#define OP_EXIT       0x95   /* JMP | EXIT      : return r0              */

/* Same instructions clang 18 emits for research/07-examples/drop_dport2001.c.
 * r1 = packet data pointer (argument), r0 = return value.               */
static const struct rte_ebpf_insn drop_2001[] = {
	{ .code = OP_MOV64_IMM, .dst_reg = 0, .imm = 1 },               /* 0: r0 = 1 (keep) */
	{ .code = OP_LDX_H, .dst_reg = 2, .src_reg = 1, .off = 12 },    /* 1: r2 = ethertype (LE view) */
	{ .code = OP_JNE_IMM, .dst_reg = 2, .off = 10, .imm = 0x0008 }, /* 2: not 0x0800 -> 13 */
	{ .code = OP_LDX_B, .dst_reg = 2, .src_reg = 1, .off = 23 },    /* 3: r2 = ip.proto */
	{ .code = OP_JNE_IMM, .dst_reg = 2, .off = 8, .imm = 17 },      /* 4: not UDP -> 13 */
	{ .code = OP_LDX_B, .dst_reg = 2, .src_reg = 1, .off = 14 },    /* 5: r2 = version_ihl */
	{ .code = OP_ADD64_IMM, .dst_reg = 1, .imm = 14 },              /* 6: r1 -> IP header */
	{ .code = OP_LSH64_IMM, .dst_reg = 2, .imm = 2 },               /* 7: r2 = ihl*4 ...  */
	{ .code = OP_AND64_IMM, .dst_reg = 2, .imm = 0x3c },            /* 8: ... & 0x3c (0..60) */
	{ .code = OP_ADD64_REG, .dst_reg = 1, .src_reg = 2 },           /* 9: r1 -> UDP header */
	{ .code = OP_LDX_H, .dst_reg = 1, .src_reg = 1, .off = 2 },     /* 10: r1 = udp.dport (LE view) */
	{ .code = OP_JNE_IMM, .dst_reg = 1, .off = 1, .imm = 0xd107 },  /* 11: 2001 = 0x07d1 -> bswap */
	{ .code = OP_MOV64_IMM, .dst_reg = 0, .imm = 0 },               /* 12: r0 = 0 (drop) */
	{ .code = OP_EXIT },                                            /* 13: return r0 */
};

static struct rte_bpf *
load_raw(size_t promised_bytes)
{
	struct rte_bpf_prm_ex prm = {
		.sz = sizeof(prm),
		.origin = RTE_BPF_ORIGIN_RAW,
		.raw = { .ins = drop_2001, .nb_ins = RTE_DIM(drop_2001) },
		.nb_prog_arg = 1,
		/* "r1 points to at least promised_bytes readable bytes" */
		.prog_arg[0] = { .type = RTE_BPF_ARG_PTR, .size = promised_bytes },
	};
	return rte_bpf_load_ex(&prm);
}

static int
cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

/* median/min/max cycles per packet over RUNS runs of REPEAT bursts */
static void
time_it(const char *label, const struct rte_bpf *bpf,
	const struct rte_bpf_prog_ctx *ctx, uint32_t n, uint64_t flags)
{
	uint64_t rc[NB_PKTS], t[RUNS];

	for (int r = 0; r < RUNS; r++) {
		uint64_t t0 = rte_rdtsc_precise();
		for (int k = 0; k < REPEAT; k++)
			rte_bpf_exec_burst_ex(bpf, ctx, rc, n, flags);
		t[r] = rte_rdtsc_precise() - t0;
	}
	qsort(t, RUNS, sizeof(t[0]), cmp_u64);
	double per = (double)REPEAT * n;
	printf("  %-12s cycles/packet: median %.1f  (min %.1f, max %.1f, %d runs x %d x %u pkts)\n",
	       label, t[RUNS / 2] / per, t[0] / per, t[RUNS - 1] / per, RUNS, REPEAT, n);
}

static uint16_t
setup_port(uint16_t port, struct rte_mempool *mp)
{
	struct rte_eth_conf conf = { 0 };

	if (rte_eth_dev_configure(port, 1, 1, &conf) != 0 ||
	    rte_eth_rx_queue_setup(port, 0, 512, SOCKET_ID_ANY, NULL, mp) != 0 ||
	    rte_eth_tx_queue_setup(port, 0, 512, SOCKET_ID_ANY, NULL) != 0 ||
	    rte_eth_dev_start(port) != 0)
		rte_exit(EXIT_FAILURE, "port %u setup failed\n", port);
	return port;
}

/* drain up to max packets from a port (net_pcap returns the file once) */
static uint32_t
rx_all(uint16_t port, struct rte_mbuf **pkts, uint32_t max)
{
	uint32_t n = 0;
	for (int idle = 0; idle < 1000 && n < max; ) {
		uint16_t k = rte_eth_rx_burst(port, 0, pkts + n,
					      RTE_MIN(32u, max - n));
		n += k;
		idle = k ? 0 : idle + 1;
	}
	return n;
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	if (rte_eth_dev_count_avail() < 2)
		rte_exit(EXIT_FAILURE, "need two net_pcap ports\n");

	struct rte_mempool *mp = rte_pktmbuf_pool_create("ch28_bpf", 4096, 64, 0,
		RTE_MBUF_DEFAULT_BUF_SIZE, SOCKET_ID_ANY);
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "mempool\n");
	setup_port(0, mp);
	setup_port(1, mp);

	static struct rte_mbuf *pkts[NB_PKTS];
	uint32_t n = rx_all(0, pkts, NB_PKTS);
	printf("read %u packets from port 0 (bpf_in.pcap)\n", n);

	/* ---------------- Part A: raw eBPF, verifier, interpreter vs JIT */
	printf("\n== Part A: hand-written eBPF (%zu instructions)\n", RTE_DIM(drop_2001));
	rte_bpf_dump(stdout, drop_2001, RTE_DIM(drop_2001));

	printf("load with prog_arg size 64 (a lie: the program may read up to byte 77, i.e. needs 78 bytes):\n");
	struct rte_bpf *bad = load_raw(64);
	printf("  -> %s (rte_errno=%d: %s)\n", bad ? "loaded?!" : "REJECTED by the verifier",
	       rte_errno, rte_strerror(rte_errno));
	rte_bpf_destroy(bad);

	struct rte_bpf *bpf = load_raw(128);
	if (bpf == NULL)
		rte_exit(EXIT_FAILURE, "load failed: %s\n", rte_strerror(rte_errno));
	/* rte_bpf_get_jit_ex() returns -ENOENT and leaves the struct untouched
	 * when there is no JIT code (no JIT for this arch, or generation
	 * failed). Zero it and check the return before using any JIT path:
	 * RTE_BPF_EXEC_FLAG_JIT does no NULL check of its own. */
	struct rte_bpf_jit_ex jit = {0};
	int have_jit = rte_bpf_get_jit_ex(bpf, &jit) == 0 && jit.raw != NULL;
	if (have_jit)
		printf("load with prog_arg size 128: accepted, JIT code %zu bytes at %p\n",
		       jit.sz, jit.raw);
	else
		printf("load with prog_arg size 128: accepted, no JIT code (interpreter only)\n");

	static struct rte_bpf_prog_ctx ctx[NB_PKTS];
	uint64_t rc_vm[NB_PKTS], rc_jit[NB_PKTS];
	for (uint32_t i = 0; i < n; i++)
		ctx[i].arg[0].ptr = rte_pktmbuf_mtod(pkts[i], void *);

	rte_bpf_exec_burst_ex(bpf, ctx, rc_vm, n, 0);
	uint32_t keep_vm = 0;
	for (uint32_t i = 0; i < n; i++)
		keep_vm += rc_vm[i] != 0;
	if (have_jit) {
		rte_bpf_exec_burst_ex(bpf, ctx, rc_jit, n, RTE_BPF_EXEC_FLAG_JIT);
		uint32_t keep_jit = 0, mismatch = 0;
		for (uint32_t i = 0; i < n; i++) {
			keep_jit += rc_jit[i] != 0;
			mismatch += (rc_vm[i] != 0) != (rc_jit[i] != 0);
		}
		printf("interpreter: keep %u drop %u | JIT: keep %u drop %u | mismatches %u\n",
		       keep_vm, n - keep_vm, keep_jit, n - keep_jit, mismatch);
		/* one packet through the legacy single-argument call as well */
		printf("rte_bpf_exec(pkt 1) = %lu, jit.func1(pkt 1) = %lu\n",
		       (unsigned long)rte_bpf_exec(bpf, ctx[1].arg[0].ptr),
		       (unsigned long)jit.func1(ctx[1].arg[0]));
		time_it("interpreter", bpf, ctx, n, 0);
		time_it("JIT", bpf, ctx, n, RTE_BPF_EXEC_FLAG_JIT);
	} else {
		printf("interpreter: keep %u drop %u | JIT: skipped (no JIT code)\n",
		       keep_vm, n - keep_vm);
		time_it("interpreter", bpf, ctx, n, 0);
	}

	/* ---------------- Part B: classic BPF from a pcap filter string */
	const char *filter = "udp dst port 2001";
	printf("\n== Part B: cBPF \"%s\" -> eBPF\n", filter);
	pcap_t *pd = pcap_open_dead(DLT_EN10MB, 65535);
	struct bpf_program cbpf;
	if (pcap_compile(pd, &cbpf, filter, 1, PCAP_NETMASK_UNKNOWN) != 0)
		rte_exit(EXIT_FAILURE, "pcap_compile: %s\n", pcap_geterr(pd));
	printf("pcap_compile: %u cBPF instructions\n", cbpf.bf_len);

	struct rte_bpf_prm *cprm = rte_bpf_convert(&cbpf);
	if (cprm == NULL)
		rte_exit(EXIT_FAILURE, "rte_bpf_convert: %s\n", rte_strerror(rte_errno));
	printf("rte_bpf_convert: %u eBPF instructions, arg type %s\n", cprm->nb_ins,
	       cprm->prog_arg.type == RTE_BPF_ARG_PTR_MBUF ? "PTR_MBUF" : "other");
	struct rte_bpf *cb = rte_bpf_load(cprm);
	rte_free(cprm);

	/* the same cBPF, the 26.07+ way: the loader converts it */
	struct rte_bpf_prm_ex cx = {
		.sz = sizeof(cx), .origin = RTE_BPF_ORIGIN_CBPF,
		.cbpf = { .ins = (const struct bpf_insn *)cbpf.bf_insns, .nb_ins = cbpf.bf_len },
		.nb_prog_arg = 1,
		.prog_arg[0] = { .type = RTE_BPF_ARG_PTR_MBUF, .size = sizeof(struct rte_mbuf),
				 .buf_size = RTE_MBUF_DEFAULT_BUF_SIZE },
	};
	struct rte_bpf *cb2 = rte_bpf_load_ex(&cx);
	printf("rte_bpf_load: %s, rte_bpf_load_ex(ORIGIN_CBPF): %s\n",
	       cb ? "ok" : rte_strerror(rte_errno), cb2 ? "ok" : rte_strerror(rte_errno));

	uint64_t rc_c[NB_PKTS];
	uint32_t match = 0, match2 = 0;
	if (cb != NULL) {
		rte_bpf_exec_burst(cb, (void **)pkts, rc_c, n);  /* arg = mbuf pointers */
		for (uint32_t i = 0; i < n; i++)
			match += rc_c[i] != 0;
	}
	if (cb2 != NULL) {
		for (uint32_t i = 0; i < n; i++)
			ctx[i].arg[0].ptr = pkts[i];
		rte_bpf_exec_burst_ex(cb2, ctx, rc_c, n, RTE_BPF_EXEC_FLAG_JIT);
		for (uint32_t i = 0; i < n; i++)
			match2 += rc_c[i] != 0;
	}
	printf("cBPF matches (pcap semantics: non-zero = match): convert %u, load_ex+JIT %u\n",
	       match, match2);
	printf("so 'udp dst port 2001' matches exactly what Part A drops: %s\n",
	       match == n - keep_vm ? "yes" : "NO");
	pcap_freecode(&cbpf);
	pcap_close(pd);
	rte_bpf_destroy(cb);
	rte_bpf_destroy(cb2);
	rte_pktmbuf_free_bulk(pkts, n);

	/* ---------------- Part C: the program as an Rx-queue filter */
	printf("\n== Part C: rte_bpf_eth_rx_install(port 1, queue 0, JIT)\n");
	/* On success the library owns bpf; do not destroy it ourselves. */
	int ret = rte_bpf_eth_rx_install(1, 0, bpf, RTE_BPF_ETH_F_JIT);
	printf("install: %d\n", ret);
	uint32_t got = rx_all(1, pkts, NB_PKTS);
	struct rte_eth_stats st;
	rte_eth_stats_get(1, &st);
	printf("port 1: driver received %lu, rte_eth_rx_burst returned %u (filter dropped %lu)\n",
	       (unsigned long)st.ipackets, got, (unsigned long)(st.ipackets - got));
	rte_pktmbuf_free_bulk(pkts, got);
	rte_bpf_eth_rx_unload(1, 0);

	rte_eth_dev_stop(0);
	rte_eth_dev_stop(1);
	rte_eth_dev_close(0);
	rte_eth_dev_close(1);
	rte_eal_cleanup();
	return 0;
}
