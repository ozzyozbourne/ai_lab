/* SPDX-License-Identifier: BSD-3-Clause
 *
 * solutions/bpf_ttl.c - Exercise 2 (medium): an eBPF filter that drops
 * IPv4 packets whose TTL is below 5 (keeps everything else, including
 * non-IPv4 frames). Same structure as bpf_filter.c Part A.
 *
 *   r0 = 1                      keep by default
 *   r2 = *(u16 *)(r1 + 12)      ethertype, as a little-endian load
 *   if r2 != 0x0008 goto out    not IPv4 -> keep
 *   r2 = *(u8 *)(r1 + 22)       IPv4 TTL (14 + 8)
 *   if r2 >= 5 goto out         TTL fine -> keep
 *   r0 = 0                      drop
 * out:
 *   exit
 *
 * The highest byte read is 22 (needs 23 bytes), so a 64-byte promise
 * satisfies the verifier (every Ethernet frame is at least 60 bytes
 * without FCS).
 *
 * Run (from code/, as run.sh does): ./solutions/bpf_ttl -l 0 --no-pci --no-huge -m 128 --file-prefix=ch28-ex2 \
 *        --vdev=net_pcap0,rx_pcap=bpf_in.pcap,tx_pcap=/dev/null
 */
#include <stdio.h>
#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_bpf.h>

#define OP_MOV64_IMM 0xb7
#define OP_LDX_B     0x71
#define OP_LDX_H     0x69
#define OP_JNE_IMM   0x55
#define OP_JGE_IMM   0x35   /* JMP | JGE | K: if dst >= imm goto +off (unsigned) */
#define OP_EXIT      0x95

static const struct rte_ebpf_insn ttl_lt5[] = {
	{ .code = OP_MOV64_IMM, .dst_reg = 0, .imm = 1 },
	{ .code = OP_LDX_H, .dst_reg = 2, .src_reg = 1, .off = 12 },
	{ .code = OP_JNE_IMM, .dst_reg = 2, .off = 3, .imm = 0x0008 },
	{ .code = OP_LDX_B, .dst_reg = 2, .src_reg = 1, .off = 22 },
	{ .code = OP_JGE_IMM, .dst_reg = 2, .off = 1, .imm = 5 },
	{ .code = OP_MOV64_IMM, .dst_reg = 0, .imm = 0 },
	{ .code = OP_EXIT },
};

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	struct rte_mempool *mp = rte_pktmbuf_pool_create("ex2", 2048, 64, 0,
		RTE_MBUF_DEFAULT_BUF_SIZE, SOCKET_ID_ANY);
	struct rte_eth_conf conf = { 0 };
	if (mp == NULL || rte_eth_dev_configure(0, 1, 1, &conf) != 0 ||
	    rte_eth_rx_queue_setup(0, 0, 512, SOCKET_ID_ANY, NULL, mp) != 0 ||
	    rte_eth_tx_queue_setup(0, 0, 512, SOCKET_ID_ANY, NULL) != 0 ||
	    rte_eth_dev_start(0) != 0)
		rte_exit(EXIT_FAILURE, "port setup failed\n");

	static struct rte_mbuf *pkts[1024];
	uint32_t n = 0;
	for (int idle = 0; idle < 1000 && n < 1024; ) {
		uint16_t k = rte_eth_rx_burst(0, 0, pkts + n, RTE_MIN(32u, 1024 - n));
		n += k;
		idle = k ? 0 : idle + 1;
	}

	struct rte_bpf_prm_ex prm = {
		.sz = sizeof(prm), .origin = RTE_BPF_ORIGIN_RAW,
		.raw = { .ins = ttl_lt5, .nb_ins = RTE_DIM(ttl_lt5) },
		.nb_prog_arg = 1,
		.prog_arg[0] = { .type = RTE_BPF_ARG_PTR, .size = 64 },
	};
	struct rte_bpf *bpf = rte_bpf_load_ex(&prm);
	if (bpf == NULL)
		rte_exit(EXIT_FAILURE, "load: %s\n", rte_strerror(rte_errno));
	rte_bpf_dump(stdout, ttl_lt5, RTE_DIM(ttl_lt5));

	static struct rte_bpf_prog_ctx ctx[1024];
	uint64_t rc_vm[1024], rc_jit[1024];
	uint32_t ref_drop = 0, vm_drop = 0, jit_drop = 0;
	for (uint32_t i = 0; i < n; i++) {
		const uint8_t *p = rte_pktmbuf_mtod(pkts[i], const uint8_t *);
		ctx[i].arg[0].ptr = (void *)(uintptr_t)p;
		/* plain C reference for the same rule */
		ref_drop += p[12] == 0x08 && p[13] == 0x00 && p[22] < 5;
	}
	/* JIT only if rte_bpf_get_jit_ex() says there is JIT code: it returns
	 * -ENOENT (struct untouched) otherwise, and the JIT exec path does no
	 * NULL check. */
	struct rte_bpf_jit_ex jit = {0};
	int have_jit = rte_bpf_get_jit_ex(bpf, &jit) == 0 && jit.raw != NULL;
	rte_bpf_exec_burst_ex(bpf, ctx, rc_vm, n, 0);
	if (have_jit)
		rte_bpf_exec_burst_ex(bpf, ctx, rc_jit, n, RTE_BPF_EXEC_FLAG_JIT);
	for (uint32_t i = 0; i < n; i++) {
		vm_drop += rc_vm[i] == 0;
		if (have_jit)
			jit_drop += rc_jit[i] == 0;
	}
	if (have_jit)
		printf("%u packets: TTL<5 drops: C reference %u, interpreter %u, JIT %u -> %s\n",
		       n, ref_drop, vm_drop, jit_drop,
		       ref_drop == vm_drop && vm_drop == jit_drop ? "PASS" : "FAIL");
	else
		printf("%u packets: TTL<5 drops: C reference %u, interpreter %u, JIT n/a -> %s\n",
		       n, ref_drop, vm_drop, ref_drop == vm_drop ? "PASS" : "FAIL");

	rte_pktmbuf_free_bulk(pkts, n);
	rte_bpf_destroy(bpf);
	rte_eth_dev_stop(0);
	rte_eth_dev_close(0);
	rte_eal_cleanup();
	return 0;
}
