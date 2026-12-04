/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * pcapng_write.c - Chapter 16: the pcapng library on its own, in ONE process.
 *
 * This is the work that pdump and dpdk-dumpcap split between two processes:
 *   fast path (primary):  rte_pcapng_copy()          mbuf -> EPB-formatted copy
 *   writer (secondary):   rte_pcapng_write_packets() copies -> file (writev)
 * Here we do both, so you can see the blocks in the file and measure what one
 * rte_pcapng_copy() costs at different snap lengths.
 *
 * Part 1 writes demo.pcapng: SHB, one IDB for port 0 (net_null0), 8 EPBs
 *        (RX and TX, one with a per-packet comment) and an ISB.
 * Part 2 times rte_pcapng_copy() + free for a 1514-byte frame at snaplen
 *        64, 128 and "everything", 5 runs x 200000 packets each.
 *
 * Run: ./pcapng_write -l 0 --no-pci --no-huge -m 128 --file-prefix=ch16-png \
 *          --vdev=net_null0 -- demo.pcapng
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>
#include <fcntl.h>
#include <unistd.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_lcore.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_cycles.h>
#include <rte_ether.h>
#include <rte_ip.h>
#include <rte_udp.h>
#include <rte_pcapng.h>

#define NB_PKTS  8
#define BENCH_N  200000
#define RUNS     5

/* Build a UDP/IPv4 frame of 'len' bytes with the given source port. */
static struct rte_mbuf *make_frame(struct rte_mempool *mp, uint16_t len,
				   uint16_t sport)
{
	struct rte_mbuf *m = rte_pktmbuf_alloc(mp);
	struct rte_ether_hdr *eth;
	struct rte_ipv4_hdr *ip;
	struct rte_udp_hdr *udp;

	if (m == NULL || rte_pktmbuf_append(m, len) == NULL)
		rte_exit(EXIT_FAILURE, "cannot build frame\n");
	memset(rte_pktmbuf_mtod(m, void *), 0, len);
	eth = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);
	ip  = (struct rte_ipv4_hdr *)(eth + 1);
	udp = (struct rte_udp_hdr *)(ip + 1);
	eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);
	eth->src_addr.addr_bytes[0] = 0x02;
	eth->src_addr.addr_bytes[5] = 0x01;
	eth->dst_addr.addr_bytes[0] = 0x02;
	eth->dst_addr.addr_bytes[5] = 0x02;
	ip->version_ihl = RTE_IPV4_VHL_DEF;
	ip->total_length = rte_cpu_to_be_16(len - sizeof(*eth));
	ip->time_to_live = 64;
	ip->next_proto_id = IPPROTO_UDP;
	ip->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 16, 0, 1));
	ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(10, 16, 1, 1));
	ip->hdr_checksum = rte_ipv4_cksum(ip);
	udp->src_port = rte_cpu_to_be_16(sport);
	udp->dst_port = rte_cpu_to_be_16(53);
	udp->dgram_len = rte_cpu_to_be_16(len - sizeof(*eth) - sizeof(*ip));
	m->port = 0;
	return m;
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
	const char *path = "demo.pcapng";
	struct rte_mempool *orig_mp, *copy_mp;
	struct rte_mbuf *copies[NB_PKTS], *m;
	rte_pcapng_t *png;
	ssize_t n;
	int fd, i, ret;

	ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	if (argc > 1)
		path = argv[1];
	if (rte_eth_dev_count_avail() == 0)
		rte_exit(EXIT_FAILURE, "need a port: pass --vdev=net_null0\n");

	orig_mp = rte_pktmbuf_pool_create("orig", 1023, 0, 0,
					  RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	/* Copies carry the EPB header and options too: size the data room with
	 * rte_pcapng_mbuf_size() for the largest snaplen we will use. */
	printf("rte_pcapng_mbuf_size(64)=%u  rte_pcapng_mbuf_size(1514)=%u\n",
	       rte_pcapng_mbuf_size(64), rte_pcapng_mbuf_size(1514));
	copy_mp = rte_pktmbuf_pool_create("copies", 1023, 0, 0,
					  rte_pcapng_mbuf_size(1514), rte_socket_id());
	if (orig_mp == NULL || copy_mp == NULL)
		rte_exit(EXIT_FAILURE, "pool: %s\n", rte_strerror(rte_errno));

	/* ---- Part 1: write a small pcapng file ---- */
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		rte_exit(EXIT_FAILURE, "open %s failed\n", path);
	png = rte_pcapng_fdopen(fd, "Linux", "x86 VM", "ch16 pcapng_write",
				"written by chapter 16");              /* -> SHB */
	if (png == NULL)
		rte_exit(EXIT_FAILURE, "fdopen: %s\n", rte_strerror(rte_errno));
	ret = rte_pcapng_add_interface(png, 0, DLT_EN10MB, "ch16-port0",
				       "net_null0 demo port", "udp");  /* -> IDB */
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "add_interface failed (returns -1)\n");
	printf("add_interface wrote %d bytes\n", ret);

	for (i = 0; i < NB_PKTS; i++) {
		m = make_frame(orig_mp, 60 + 8 * i, 1000 + i);
		copies[i] = rte_pcapng_copy(0, i % 2, m, copy_mp,
				i < 4 ? UINT32_MAX : 42,                  /* snaplen */
				i % 2 ? RTE_PCAPNG_DIRECTION_OUT : RTE_PCAPNG_DIRECTION_IN,
				i == 0 ? "first packet" : NULL);
		if (copies[i] == NULL)
			rte_exit(EXIT_FAILURE, "pcapng_copy failed\n");
		printf("pkt %d: original pkt_len=%u -> copy pkt_len=%u segs=%u\n",
		       i, rte_pktmbuf_pkt_len(m), rte_pktmbuf_pkt_len(copies[i]),
		       copies[i]->nb_segs);
		rte_pktmbuf_free(m);  /* the original can go: the copy is independent */
	}
	n = rte_pcapng_write_packets(png, copies, NB_PKTS);     /* -> 8 x EPB */
	if (n < 0)
		rte_exit(EXIT_FAILURE, "write_packets: %s\n", rte_strerror(rte_errno));
	printf("write_packets wrote %zd bytes\n", n);
	/* 26.11: write_packets does NOT free the mbufs (the header comment says
	 * it does; the code and dpdk-dumpcap say otherwise). Free them here. */
	rte_pktmbuf_free_bulk(copies, NB_PKTS);
	n = rte_pcapng_write_stats(png, 0, NB_PKTS, 0, "end of demo"); /* -> ISB */
	if (n < 0)
		rte_exit(EXIT_FAILURE, "write_stats: %s\n", rte_strerror(rte_errno));
	printf("write_stats wrote %zd bytes\n", n);
	rte_pcapng_close(png);                                  /* closes fd too */
	printf("wrote %s\n", path);

	/* ---- Part 2: what does one rte_pcapng_copy() cost? ---- */
	{
		static const uint32_t snaps[] = { 64, 128, UINT32_MAX };
		struct rte_mbuf *big = make_frame(orig_mp, 1514, 1003);
		unsigned int s;
		int r, k;

		printf("\nrte_pcapng_copy()+free of a 1514-byte frame, %d runs x %d pkts "
		       "(TSC %" PRIu64 " Hz)\n", RUNS, BENCH_N, rte_get_tsc_hz());
		for (s = 0; s < RTE_DIM(snaps); s++) {
			uint64_t ns[RUNS];

			for (r = 0; r < RUNS; r++) {
				uint64_t t0 = rte_rdtsc_precise();

				for (k = 0; k < BENCH_N; k++) {
					struct rte_mbuf *c = rte_pcapng_copy(0, 0, big, copy_mp,
						snaps[s], RTE_PCAPNG_DIRECTION_IN, NULL);
					rte_pktmbuf_free(c);
				}
				ns[r] = (rte_rdtsc_precise() - t0) * 1000000000ULL /
					rte_get_tsc_hz() / BENCH_N;
			}
			qsort(ns, RUNS, sizeof(ns[0]), cmp_u64);
			if (snaps[s] == UINT32_MAX)
				printf("  snaplen=all : median %" PRIu64 " ns/pkt (min %" PRIu64
				       ", max %" PRIu64 ")\n", ns[RUNS / 2], ns[0], ns[RUNS - 1]);
			else
				printf("  snaplen=%-4u: median %" PRIu64 " ns/pkt (min %" PRIu64
				       ", max %" PRIu64 ")\n", snaps[s], ns[RUNS / 2], ns[0],
				       ns[RUNS - 1]);
		}
		rte_pktmbuf_free(big);
	}
	rte_eal_cleanup();
	return 0;
}
