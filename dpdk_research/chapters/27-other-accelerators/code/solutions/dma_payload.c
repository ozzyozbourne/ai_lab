/* SPDX-License-Identifier: BSD-3-Clause
 *
 * solutions/dma_payload.c - Chapter 27, exercise 2 [medium]:
 * "Use dmadev to copy packet payloads into a second buffer and measure
 *  ops/s vs rte_memcpy and memcpy."
 *
 * 256 source mbufs carry a 42-byte header plus a payload of P bytes. Each
 * payload is copied into the data area of a matching destination mbuf.
 * The DMA side uses IOVAs taken from the mbufs themselves:
 *     rte_pktmbuf_iova_offset(m, 42)  == buf_iova + data_off + 42
 * which is exactly what a real application hands a DMA engine.
 *
 * For every payload size the three methods run 5 times each (4096 copies
 * per run) and the median ops/s is printed with [min..max].
 * The DMA engine here is dma_skeleton, i.e. another CPU core running
 * rte_memcpy: it measures the dmadev API overhead plus a cross-core
 * hand-off, NOT hardware DMA speed.
 *
 * Run: ./solutions/dma_payload -l 0-1 --no-pci --no-huge -m 128 \
 *        --file-prefix=ch27-ex2 --vdev=dma_skeleton0,lcore=1
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rte_eal.h>
#include <rte_cycles.h>
#include <rte_mbuf.h>
#include <rte_memcpy.h>
#include <rte_dmadev.h>

#define NPKT 256
#define NOPS 4096
#define HDR 42
#define BURST 32

static struct rte_mbuf *srcm[NPKT], *dstm[NPKT];
static int16_t dev;

static double dma_run(uint32_t p)
{
	uint64_t t0 = rte_rdtsc_precise();
	uint32_t enq = 0, done = 0;
	while (done < NOPS) {
		uint32_t b = 0;
		while (b < BURST && enq < NOPS) {
			int k = enq % NPKT;
			if (rte_dma_copy(dev, 0, rte_pktmbuf_iova_offset(srcm[k], HDR),
					 rte_pktmbuf_iova(dstm[k]), p, 0) < 0)
				break;
			b++, enq++;
		}
		if (b)
			rte_dma_submit(dev, 0);
		done += rte_dma_completed(dev, 0, 64, NULL, NULL);
	}
	return NOPS / ((rte_rdtsc_precise() - t0) / (double)rte_get_tsc_hz());
}

static double cpu_run(uint32_t p, int rte)
{
	uint64_t t0 = rte_rdtsc_precise();
	for (uint32_t i = 0; i < NOPS; i++) {
		int k = i % NPKT;
		void *d = rte_pktmbuf_mtod(dstm[k], void *);
		const void *s = rte_pktmbuf_mtod_offset(srcm[k], void *, HDR);
		if (rte)
			rte_memcpy(d, s, p);
		else
			memcpy(d, s, p);
		__asm__ volatile("" : : "r"(d) : "memory");
	}
	return NOPS / ((rte_rdtsc_precise() - t0) / (double)rte_get_tsc_hz());
}

static int cmp(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	dev = rte_dma_get_dev_id_by_name("dma_skeleton0");
	struct rte_dma_conf dc = { .nb_vchans = 1 };
	struct rte_dma_vchan_conf vc = { .direction = RTE_DMA_DIR_MEM_TO_MEM, .nb_desc = 1024 };
	if (dev < 0 || rte_dma_configure(dev, &dc) || rte_dma_vchan_setup(dev, 0, &vc) ||
	    rte_dma_start(dev))
		rte_exit(EXIT_FAILURE, "dma setup (--vdev=dma_skeleton0,lcore=1)\n");

	struct rte_mempool *mp = rte_pktmbuf_pool_create("ch27_ex2", 2 * NPKT + 64, 0, 0,
							 RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "pool\n");
	for (int i = 0; i < NPKT; i++) {
		srcm[i] = rte_pktmbuf_alloc(mp);
		dstm[i] = rte_pktmbuf_alloc(mp);
		memset(rte_pktmbuf_append(srcm[i], HDR + 1458), i, HDR + 1458);
		rte_pktmbuf_append(dstm[i], 1458);
	}

	static const uint32_t sizes[] = { 64, 256, 512, 1024, 1458 };
	printf("payload copy ops/s, median of 5 [min..max], %d copies per run\n", NOPS);
	printf("%7s  %-24s %-24s %-24s\n", "payload", "dmadev(skeleton)", "rte_memcpy", "memcpy");
	for (unsigned s = 0; s < RTE_DIM(sizes); s++) {
		double r[3][5];
		for (int k = 0; k < 5; k++) {
			r[0][k] = dma_run(sizes[s]);
			r[1][k] = cpu_run(sizes[s], 1);
			r[2][k] = cpu_run(sizes[s], 0);
		}
		printf("%7u", sizes[s]);
		for (int m = 0; m < 3; m++) {
			char c[40];
			qsort(r[m], 5, sizeof(double), cmp);
			snprintf(c, sizeof(c), "%.2fM [%.2f..%.2f]", r[m][2] / 1e6, r[m][0] / 1e6,
				 r[m][4] / 1e6);
			printf("  %-24s", c);
		}
		printf("\n");
	}
	int bad = 0;
	for (int i = 0; i < NPKT; i++)
		bad += memcmp(rte_pktmbuf_mtod(dstm[i], void *),
			      rte_pktmbuf_mtod_offset(srcm[i], void *, HDR), 1458) != 0;
	printf("verify: %d of %d destination payloads differ\n", bad, NPKT);

	rte_dma_stop(dev);
	rte_dma_close(dev);
	for (int i = 0; i < NPKT; i++) {
		rte_pktmbuf_free(srcm[i]);
		rte_pktmbuf_free(dstm[i]);
	}
	rte_eal_cleanup();
	return 0;
}
