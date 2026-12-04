/* SPDX-License-Identifier: BSD-3-Clause
 *
 * dma_copy.c - Chapter 27: dmadev on the software dma_skeleton driver.
 *
 * The skeleton is a "DMA engine" made of one CPU thread (pinned with the
 * lcore=N devarg) and four rte_rings of descriptors: empty -> pending ->
 * running -> completed. That makes the dmadev rules visible:
 *
 *   A. capabilities: what the device can and cannot do (rte_dma_info_get),
 *      and the real errors when you ask for more (ops-based enqueue/dequeue,
 *      MEM_TO_DEV direction, access pair groups).
 *   B. enqueue is not submit: rte_dma_copy() without RTE_DMA_OP_FLAG_SUBMIT
 *      only writes a descriptor; nothing completes until rte_dma_submit()
 *      rings the doorbell.
 *   C. ring_idx bookkeeping: every enqueue returns a 16-bit ring index;
 *      rte_dma_completed() reports how many finished and the last index.
 *   D. fill, a FENCEd copy that depends on the fill, and copy_sg.
 *   E. a full ring: rte_dma_burst_capacity() and -ENOSPC.
 *   F. drain before stop: rte_dma_vchan_status() until IDLE, then stats,
 *      rte_dma_stats_reset(), rte_dma_dump(), rte_dma_stop().
 *   G. ops/s of dmadev vs rte_memcpy vs memcpy (median of 5 runs).
 *
 * Run: ./dma_copy -l 0-1 --no-pci --no-huge -m 128 \
 *          --file-prefix=ch27-dma --vdev=dma_skeleton0,lcore=1
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <errno.h>
#include <unistd.h>

#include <rte_eal.h>
#include <rte_cycles.h>
#include <rte_malloc.h>
#include <rte_memcpy.h>
#include <rte_uuid.h>
#include <rte_dmadev.h>

#define NB_DESC 64       /* must be a power of two for the skeleton */
#define VCHAN   0

static int16_t dev;

static void print_capa(uint64_t c)
{
	static const struct { uint64_t f; const char *n; } t[] = {
		{ RTE_DMA_CAPA_MEM_TO_MEM, "MEM_TO_MEM" }, { RTE_DMA_CAPA_MEM_TO_DEV, "MEM_TO_DEV" },
		{ RTE_DMA_CAPA_DEV_TO_MEM, "DEV_TO_MEM" }, { RTE_DMA_CAPA_DEV_TO_DEV, "DEV_TO_DEV" },
		{ RTE_DMA_CAPA_SVA, "SVA" }, { RTE_DMA_CAPA_SILENT, "SILENT" },
		{ RTE_DMA_CAPA_HANDLES_ERRORS, "HANDLES_ERRORS" },
		{ RTE_DMA_CAPA_M2D_AUTO_FREE, "M2D_AUTO_FREE" },
		{ RTE_DMA_CAPA_PRI_POLICY_SP, "PRI_POLICY_SP" },
		{ RTE_DMA_CAPA_INTER_PROCESS_DOMAIN, "INTER_PROCESS_DOMAIN" },
		{ RTE_DMA_CAPA_INTER_OS_DOMAIN, "INTER_OS_DOMAIN" },
		{ RTE_DMA_CAPA_OPS_COPY, "OPS_COPY" }, { RTE_DMA_CAPA_OPS_COPY_SG, "OPS_COPY_SG" },
		{ RTE_DMA_CAPA_OPS_FILL, "OPS_FILL" }, { RTE_DMA_CAPA_OPS_ENQ_DEQ, "OPS_ENQ_DEQ" },
	};
	printf("  capa:");
	for (unsigned i = 0; i < RTE_DIM(t); i++)
		if (c & t[i].f)
			printf(" %s", t[i].n);
	printf("\n  missing:");
	for (unsigned i = 0; i < RTE_DIM(t); i++)
		if (!(c & t[i].f))
			printf(" %s", t[i].n);
	printf("\n");
}

static const char *vstat(enum rte_dma_vchan_status s)
{
	return s == RTE_DMA_VCHAN_IDLE ? "IDLE" :
	       s == RTE_DMA_VCHAN_ACTIVE ? "ACTIVE" : "HALTED_ERROR";
}

static void show_stats(const char *when)
{
	struct rte_dma_stats st;
	rte_dma_stats_get(dev, VCHAN, &st);
	printf("  stats %-22s submitted=%" PRIu64 " completed=%" PRIu64 " errors=%" PRIu64 "\n",
	       when, st.submitted, st.completed, st.errors);
}

/* Poll until 'want' completions have been gathered; returns last ring_idx. */
static uint16_t wait_completed(uint16_t want, int verbose)
{
	uint16_t got = 0, last = 0;
	bool err = false;
	while (got < want) {
		uint16_t n = rte_dma_completed(dev, VCHAN, want - got, &last, &err);
		if (n && verbose)
			printf("  rte_dma_completed -> %u op(s), last_idx=%u, has_error=%d\n",
			       n, last, err);
		got += n;
	}
	return last;
}

static int cmp_d(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return x < y ? -1 : x > y;
}

/* ---- G. benchmark ----------------------------------------------------- */
#define NBUF  64
#define NOPS  4096
#define BURST 32
static uint8_t *bsrc[NBUF], *bdst[NBUF];

static double run_dma(uint32_t sz)
{
	uint64_t t0 = rte_rdtsc_precise();
	uint32_t enq = 0, done = 0;
	while (done < NOPS) {
		/* enqueue a burst (as much as fits), ring the doorbell once */
		uint32_t b = 0;
		while (b < BURST && enq < NOPS) {
			int k = enq % NBUF;
			if (rte_dma_copy(dev, VCHAN, rte_malloc_virt2iova(bsrc[k]),
					 rte_malloc_virt2iova(bdst[k]), sz, 0) < 0)
				break;   /* ring full: harvest first */
			b++, enq++;
		}
		if (b)
			rte_dma_submit(dev, VCHAN);
		done += rte_dma_completed(dev, VCHAN, BURST * 2, NULL, NULL);
	}
	return NOPS / ((rte_rdtsc_precise() - t0) / (double)rte_get_tsc_hz());
}

static double run_cpu(uint32_t sz, int use_rte)
{
	uint64_t t0 = rte_rdtsc_precise();
	for (uint32_t i = 0; i < NOPS; i++) {
		int k = i % NBUF;
		if (use_rte)
			rte_memcpy(bdst[k], bsrc[k], sz);
		else
			memcpy(bdst[k], bsrc[k], sz);
		/* stop the compiler from merging or dropping the copies */
		__asm__ volatile("" : : "r"(bdst[k]) : "memory");
	}
	return NOPS / ((rte_rdtsc_precise() - t0) / (double)rte_get_tsc_hz());
}

static void bench(void)
{
	static const uint32_t sizes[] = { 64, 256, 1024, 4096, 16384 };
	printf("\nG. ops/s (NOPS=%u per run, median of 5 [min..max]; skeleton = 1 CPU thread)\n", NOPS);
	printf("  %6s  %-28s  %-28s  %-28s\n", "size", "dmadev(skeleton)", "rte_memcpy", "memcpy");
	for (int i = 0; i < NBUF; i++) {
		bsrc[i] = rte_malloc(NULL, 16384, 64);
		bdst[i] = rte_zmalloc(NULL, 16384, 64);
		memset(bsrc[i], i, 16384);
	}
	for (unsigned s = 0; s < RTE_DIM(sizes); s++) {
		double r[3][5];
		for (int k = 0; k < 5; k++) {
			r[0][k] = run_dma(sizes[s]);
			r[1][k] = run_cpu(sizes[s], 1);
			r[2][k] = run_cpu(sizes[s], 0);
		}
		printf("  %6u", sizes[s]);
		for (int m = 0; m < 3; m++) {
			qsort(r[m], 5, sizeof(double), cmp_d);
			char cell[64];
			snprintf(cell, sizeof(cell), "%.2fM [%.2f..%.2f]",
				 r[m][2] / 1e6, r[m][0] / 1e6, r[m][4] / 1e6);
			printf("  %-28s", cell);
		}
		printf("\n");
	}
	int bad = 0;
	for (int i = 0; i < NBUF; i++)
		bad += memcmp(bsrc[i], bdst[i], 16384) != 0;
	printf("  verify after benchmark: %d mismatching buffers\n", bad);
	for (int i = 0; i < NBUF; i++) {
		rte_free(bsrc[i]);
		rte_free(bdst[i]);
	}
}

int main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	/* ---- A. capabilities -------------------------------------------- */
	printf("dmadevs available: %u\n", rte_dma_count_avail());
	dev = rte_dma_get_dev_id_by_name("dma_skeleton0");
	if (dev < 0)
		rte_exit(EXIT_FAILURE, "no dma_skeleton0 (--vdev=dma_skeleton0,lcore=1)\n");
	struct rte_dma_info info;
	rte_dma_info_get(dev, &info);
	printf("A. %s: max_vchans=%u desc=[%u..%u] max_sges=%u nb_priorities=%u\n",
	       info.dev_name, info.max_vchans, info.min_desc, info.max_desc,
	       info.max_sges, info.nb_priorities);
	print_capa(info.dev_capa);

	/* Ask for the ops-based model: the skeleton lacks OPS_ENQ_DEQ. */
	struct rte_dma_conf dc = { .nb_vchans = 1, .flags = RTE_DMA_CFG_FLAG_ENQ_DEQ };
	printf("  configure(flags=ENQ_DEQ)  -> %d\n", rte_dma_configure(dev, &dc));
	dc.flags = 0;
	dc.nb_vchans = 2;
	printf("  configure(nb_vchans=2)    -> %d\n", rte_dma_configure(dev, &dc));
	dc.nb_vchans = 1;
	printf("  configure(nb_vchans=1)    -> %d\n", rte_dma_configure(dev, &dc));

	/* A device-side direction needs a port description (struct
	 * rte_dma_port_param, e.g. PCIe core/PF/VF ids). The skeleton is
	 * memory-to-memory only, so the library rejects it up front. */
	struct rte_dma_vchan_conf vc = { .direction = RTE_DMA_DIR_MEM_TO_DEV, .nb_desc = NB_DESC };
	vc.dst_port.port_type = RTE_DMA_PORT_PCIE;
	vc.dst_port.pcie.coreid = 0;
	vc.dst_port.pcie.pfid = 1;
	printf("  vchan_setup(MEM_TO_DEV)   -> %d\n", rte_dma_vchan_setup(dev, VCHAN, &vc));
	memset(&vc, 0, sizeof(vc));
	vc.direction = RTE_DMA_DIR_MEM_TO_MEM;
	vc.nb_desc = NB_DESC;
	printf("  vchan_setup(MEM_TO_MEM)   -> %d\n", rte_dma_vchan_setup(dev, VCHAN, &vc));

	/* Access pair groups (inter-process / inter-OS DMA, experimental). */
	{
		/* In a real deployment the domain id identifies this process or
		 * OS and the token is a secret shared with the peer. */
		rte_uuid_t dom = RTE_UUID_INIT(0x27272727, 0x0001, 0x0002, 0x0003, 0x000000000027ULL);
		rte_uuid_t tok = RTE_UUID_INIT(0x5ec2e700, 0x0001, 0x0002, 0x0003, 0x000000000001ULL);
		int16_t gid = -1;
		printf("  access_pair_group_create  -> %d\n",
		       rte_dma_access_pair_group_create(dev, dom, tok, &gid, NULL));
	}

	if (rte_dma_start(dev) < 0)
		rte_exit(EXIT_FAILURE, "start\n");

	uint8_t *src = rte_malloc(NULL, 8 * 4096, 64);
	uint8_t *dst = rte_zmalloc(NULL, 8 * 4096, 64);
	uint8_t *d2 = rte_zmalloc(NULL, 4096, 64);
	for (int i = 0; i < 8; i++)
		memset(src + i * 4096, 'A' + i, 4096);
	/* dmadev takes IOVAs, not pointers. With IOVA-as-VA (this machine,
	 * --no-huge) they are equal; rte_malloc_virt2iova() is the portable way. */
	rte_iova_t s_io = rte_malloc_virt2iova(src), d_io = rte_malloc_virt2iova(dst);

	/* ---- B/C. enqueue without doorbell ------------------------------ */
	printf("\nB. burst_capacity at start = %u (nb_desc %u - 1)\n",
	       rte_dma_burst_capacity(dev, VCHAN), NB_DESC);
	for (int i = 0; i < 8; i++) {
		int idx = rte_dma_copy(dev, VCHAN, s_io + i * 4096, d_io + i * 4096, 4096, 0);
		if (i < 2 || i == 7)
			printf("  rte_dma_copy #%d -> ring_idx %d\n", i, idx);
	}
	printf("  burst_capacity now = %u\n", rte_dma_burst_capacity(dev, VCHAN));
	usleep(2000);  /* give the "hardware" 2 ms: it still has nothing to do */
	printf("  after 2 ms without submit: rte_dma_completed -> %u, dst[0]=%s\n",
	       rte_dma_completed(dev, VCHAN, 8, NULL, NULL), dst[0] ? "written" : "still zero");
	show_stats("(before submit)");
	enum rte_dma_vchan_status vs;
	rte_dma_vchan_status(dev, VCHAN, &vs);
	printf("  vchan_status = %s\n", vstat(vs));

	printf("C. rte_dma_submit (doorbell)\n");
	rte_dma_submit(dev, VCHAN);
	wait_completed(8, 1);
	int bad = 0;
	for (int i = 0; i < 8; i++)
		bad += memcmp(src + i * 4096, dst + i * 4096, 4096) != 0;
	printf("  verify: %d mismatches, dst[5*4096]='%c'\n", bad, dst[5 * 4096]);

	/* ---- D. fill, fenced copy, scatter-gather ----------------------- */
	printf("\nD. fill + FENCE copy + copy_sg\n");
	int i1 = rte_dma_fill(dev, VCHAN, 0x2727272727272727ULL, d_io, 4096, 0);
	/* FENCE: this copy reads what the fill writes, so it must not start
	 * before every earlier op has finished. The skeleton runs ops one at a
	 * time in order, so for it the fence is free; real engines run several
	 * descriptors in parallel and honour it. */
	int i2 = rte_dma_copy(dev, VCHAN, d_io, rte_malloc_virt2iova(d2), 4096,
			      RTE_DMA_OP_FLAG_FENCE);
	struct rte_dma_sge sg_src[3] = {
		{ s_io + 0 * 4096, 1000 }, { s_io + 1 * 4096, 1000 }, { s_io + 2 * 4096, 2096 } };
	struct rte_dma_sge sg_dst[1] = { { d_io + 4096, 4096 } };
	int i3 = rte_dma_copy_sg(dev, VCHAN, sg_src, sg_dst, 3, 1, RTE_DMA_OP_FLAG_SUBMIT);
	printf("  ring_idx: fill=%d fenced copy=%d copy_sg=%d (SUBMIT flag on the last one)\n",
	       i1, i2, i3);
	uint16_t last = 0;
	enum rte_dma_status_code sc[4];
	uint16_t got = 0;
	while (got < 3) {
		uint16_t n = rte_dma_completed_status(dev, VCHAN, 3 - got, &last, sc + got);
		got += n;
	}
	printf("  completed_status: last_idx=%u status=[%d,%d,%d] (0 = SUCCESSFUL)\n",
	       last, sc[0], sc[1], sc[2]);
	printf("  d2[0]=0x%02x (fill pattern reached the fenced copy), sg dst bytes: '%c' '%c' '%c'\n",
	       d2[0], dst[4096], dst[4096 + 1000], dst[4096 + 2000]);

	/* ---- E. a full ring --------------------------------------------- */
	printf("\nE. fill the ring without submitting\n");
	int n_ok = 0, rc = 0;
	while ((rc = rte_dma_copy(dev, VCHAN, s_io, d_io, 64, 0)) >= 0)
		n_ok++;
	printf("  %d copies accepted, next one -> %d (%s), burst_capacity=%u\n",
	       n_ok, rc, rc == -ENOSPC ? "-ENOSPC" : "?", rte_dma_burst_capacity(dev, VCHAN));
	rte_dma_submit(dev, VCHAN);
	last = wait_completed(n_ok, 0);
	printf("  submitted and harvested %d, last_idx=%u\n", n_ok, last);

	/* ---- F. drain before stop --------------------------------------- */
	printf("\nF. drain, stats, reset\n");
	for (int i = 0; i < 16; i++)
		rte_dma_copy(dev, VCHAN, s_io, d_io, 4096, i == 15 ? RTE_DMA_OP_FLAG_SUBMIT : 0);
	int polls = 0;
	do {
		rte_dma_vchan_status(dev, VCHAN, &vs);
		polls++;
	} while (vs != RTE_DMA_VCHAN_IDLE);
	printf("  vchan_status became IDLE after %d polls (16 ops in flight at start)\n", polls);
	show_stats("(before harvest)");
	wait_completed(16, 0);   /* IDLE != harvested: still collect them */
	show_stats("(after harvest)");
	rte_dma_stats_reset(dev, VCHAN);
	show_stats("(after reset)");

	bench();

	printf("\nrte_dma_dump:\n");
	rte_dma_dump(dev, stdout);
	rte_free(src);
	rte_free(dst);
	rte_free(d2);
	rte_dma_stop(dev);
	rte_dma_close(dev);
	rte_eal_cleanup();
	return 0;
}
