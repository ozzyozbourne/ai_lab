/* SPDX-License-Identifier: BSD-3-Clause
 *
 * solutions/two_vchans.c - Chapter 27, exercise 1 [easy]:
 * "Add a second vchan to dma_copy and drain both with rte_dma_vchan_status
 *  before stopping."
 *
 * First lesson: read the capabilities. dma_skeleton reports max_vchans=1,
 * so rte_dma_configure(nb_vchans=2) fails with -EINVAL. The program shows
 * that, then gets two independent channels the way you would on hardware
 * with one channel per engine: two dma_skeleton devices, each with its own
 * worker thread (lcore=2 and lcore=3). It keeps both busy, then drains:
 * for every (device, vchan) pair, poll rte_dma_vchan_status() until IDLE,
 * harvest the remaining completions, and only then call rte_dma_stop().
 *
 * Run: ./solutions/two_vchans -l 0-3 --no-pci --no-huge -m 128 \
 *        --file-prefix=ch27-ex1 --vdev=dma_skeleton0,lcore=2 \
 *        --vdev=dma_skeleton1,lcore=3
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_malloc.h>
#include <rte_dmadev.h>

#define NCH 2
#define NOPS 200

struct chan { int16_t dev; uint16_t vchan; uint16_t inflight; uint64_t done; };

int main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	struct chan ch[NCH];
	const char *names[NCH] = { "dma_skeleton0", "dma_skeleton1" };
	for (int c = 0; c < NCH; c++) {
		ch[c].dev = rte_dma_get_dev_id_by_name(names[c]);
		if (ch[c].dev < 0)
			rte_exit(EXIT_FAILURE, "missing %s\n", names[c]);
		ch[c].vchan = 0;
		ch[c].inflight = 0;
		ch[c].done = 0;
	}

	/* the first attempt: two vchans on one skeleton */
	struct rte_dma_info info;
	rte_dma_info_get(ch[0].dev, &info);
	struct rte_dma_conf dc = { .nb_vchans = 2 };
	printf("%s max_vchans=%u; configure(nb_vchans=2) -> %d\n", names[0], info.max_vchans,
	       rte_dma_configure(ch[0].dev, &dc));
	printf("-> one vchan per device, two devices\n");

	dc.nb_vchans = 1;
	struct rte_dma_vchan_conf vc = { .direction = RTE_DMA_DIR_MEM_TO_MEM, .nb_desc = 128 };
	for (int c = 0; c < NCH; c++)
		if (rte_dma_configure(ch[c].dev, &dc) || rte_dma_vchan_setup(ch[c].dev, 0, &vc) ||
		    rte_dma_start(ch[c].dev))
			rte_exit(EXIT_FAILURE, "setup %s\n", names[c]);

	uint8_t *src = rte_malloc(NULL, 4096, 64), *dst = rte_zmalloc(NULL, 4096 * NCH, 64);
	memset(src, 0x5a, 4096);
	rte_iova_t s = rte_malloc_virt2iova(src), d = rte_malloc_virt2iova(dst);

	/* alternate submissions between the two channels */
	for (int i = 0; i < NOPS; i++) {
		struct chan *c = &ch[i % NCH];
		while (rte_dma_copy(c->dev, c->vchan, s, d + (i % NCH) * 4096, 4096,
				    RTE_DMA_OP_FLAG_SUBMIT) < 0)
			c->done += rte_dma_completed(c->dev, c->vchan, 64, NULL, NULL);
		c->inflight++;
	}
	for (int c = 0; c < NCH; c++)
		printf("%s: %u ops submitted, %" PRIu64 " harvested so far\n",
		       names[c], ch[c].inflight, ch[c].done);

	/* drain: wait until EVERY channel is idle, then harvest, then stop */
	for (int c = 0; c < NCH; c++) {
		enum rte_dma_vchan_status st;
		unsigned polls = 0;
		do {
			rte_dma_vchan_status(ch[c].dev, ch[c].vchan, &st);
			polls++;
		} while (st != RTE_DMA_VCHAN_IDLE);
		uint16_t n;
		while ((n = rte_dma_completed(ch[c].dev, ch[c].vchan, 64, NULL, NULL)) > 0)
			ch[c].done += n;
		struct rte_dma_stats stt;
		rte_dma_stats_get(ch[c].dev, ch[c].vchan, &stt);
		printf("%s vchan %u: IDLE after %u polls, harvested %" PRIu64
		       ", stats submitted=%" PRIu64 " completed=%" PRIu64 "\n",
		       names[c], ch[c].vchan, polls, ch[c].done, stt.submitted, stt.completed);
	}
	printf("verify: %s\n", (memcmp(src, dst, 4096) || memcmp(src, dst + 4096, 4096)) ?
	       "MISMATCH" : "both destinations match");
	for (int c = 0; c < NCH; c++) {
		rte_dma_stop(ch[c].dev);
		rte_dma_close(ch[c].dev);
	}
	rte_free(src);
	rte_free(dst);
	rte_eal_cleanup();
	return 0;
}
