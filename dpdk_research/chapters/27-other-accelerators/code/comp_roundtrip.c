/* SPDX-License-Identifier: BSD-3-Clause
 *
 * comp_roundtrip.c - Chapter 27: compressdev on the software compress_zlib PMD.
 *
 * What it shows, in order:
 *   1. Discover the device and read its DEFLATE capability (feature flags,
 *      window sizes). Note which flags are NOT set (no stateful, no CRC32).
 *   2. The lookaside lifecycle: configure -> queue pair setup -> start.
 *   3. Try rte_compressdev_stream_create(): zlib has no stateful support, so
 *      the real return code (-ENOTSUP) is printed. Stateless only.
 *   4. Stateless compress + decompress round trip for DEFLATE levels 1..9,
 *      with ratio and a median-of-7 time per op, and byte-exact verification.
 *   5. Fixed vs dynamic Huffman at the same level.
 *   6. OUT_OF_SPACE_TERMINATED: destination buffer too small.
 *   7. History across ops: four 4 KB chunks compressed independently
 *      (FLUSH_FINAL each) vs as one continued stream (FLUSH_SYNC, then FINAL),
 *      which in the zlib PMD keeps the 32 KB window between ops.
 *      NOTE: part 7(b) deliberately BREAKS the API contract. rte_comp.h says
 *      a STATELESS op must use FLUSH_FULL or FLUSH_FINAL. It is done here
 *      only to measure what history is worth, on this one driver; the real
 *      API for this is a stateful stream (RTE_COMP_FF_STATEFUL_COMPRESSION).
 *   8. Writes the level-6 output to deflate_l6.bin so an independent
 *      decoder (python zlib, raw DEFLATE, wbits=-15) can check it.
 *
 * Run: ./comp_roundtrip -l 0 --no-pci --no-huge -m 128 \
 *          --file-prefix=ch27-comp --vdev=compress_zlib0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <errno.h>

#include <rte_eal.h>
#include <rte_cycles.h>
#include <rte_mbuf.h>
#include <rte_compressdev.h>
#include <rte_comp.h>

#define IN_LEN    16384          /* bytes of test input              */
#define BUF_ROOM  (IN_LEN + 2048) /* mbuf data room for src and dst   */
#define REPS      7              /* timing repetitions (median)      */

static uint8_t dev_id;
static struct rte_mempool *mbuf_pool, *op_pool;
static char input[IN_LEN];

/* Deterministic, mildly compressible input: fake web-server log lines.
 * A small LCG instead of rand() so every run sees the same bytes. */
static void make_input(void)
{
	static const char *paths[] = { "/index.html", "/api/v1/flows", "/img/logo.png",
				       "/api/v1/ports/0/stats", "/login" };
	static const char *codes[] = { "200", "200", "200", "404", "302" };
	uint32_t s = 12345, off = 0;

	while (off < IN_LEN) {
		char line[160];
		s = s * 1103515245u + 12345u;
		int n = snprintf(line, sizeof(line),
			"10.27.%u.%u - - [03/Dec/2026:10:%02u:%02u] \"GET %s HTTP/1.1\" %s %u\n",
			(s >> 8) & 255, (s >> 16) & 255, (s >> 4) % 60, (s >> 12) % 60,
			paths[(s >> 20) % 5], codes[(s >> 24) % 5], (s >> 10) % 9000 + 100);
		if (off + n > IN_LEN)
			n = IN_LEN - off;
		memcpy(input + off, line, n);
		off += n;
	}
}

/* An mbuf whose data_len is exactly 'len' bytes. compress_zlib uses
 * rte_pktmbuf_data_len(m_dst) - dst.offset as the space it may write, so a
 * destination must be "appended" (pre-sized) before the op is enqueued. */
static struct rte_mbuf *mbuf_with(const void *data, uint32_t len)
{
	struct rte_mbuf *m = rte_pktmbuf_alloc(mbuf_pool);
	if (m == NULL)
		rte_exit(EXIT_FAILURE, "mbuf alloc\n");
	char *p = rte_pktmbuf_append(m, len);
	if (p == NULL)
		rte_exit(EXIT_FAILURE, "append %u\n", len);
	if (data)
		memcpy(p, data, len);
	return m;
}

/* One stateless operation: fill the op, enqueue it, poll until it comes back.
 * This is the whole lookaside pattern in 15 lines. */
static struct rte_comp_op *do_op(void *xform, struct rte_mbuf *src, uint32_t src_off,
				 uint32_t src_len, struct rte_mbuf *dst, uint32_t dst_off,
				 enum rte_comp_flush_flag flush)
{
	struct rte_comp_op *op = rte_comp_op_alloc(op_pool), *done = NULL;
	if (op == NULL)
		rte_exit(EXIT_FAILURE, "op alloc\n");
	op->op_type = RTE_COMP_OP_STATELESS;
	op->private_xform = xform;   /* the "session" of compressdev        */
	op->m_src = src;
	op->src.offset = src_off;
	op->src.length = src_len;
	op->m_dst = dst;
	op->dst.offset = dst_off;
	op->flush_flag = flush;      /* FINAL = end of a complete stream    */

	while (rte_compressdev_enqueue_burst(dev_id, 0, &op, 1) == 0)
		;                    /* qp full: retry (never happens here) */
	while (rte_compressdev_dequeue_burst(dev_id, 0, &done, 1) == 0)
		;                    /* poll for the completion             */
	return done;
}

static void *make_xform(enum rte_comp_xform_type type, int level,
			enum rte_comp_huffman huff)
{
	struct rte_comp_xform x;
	void *priv = NULL;

	memset(&x, 0, sizeof(x));
	x.type = type;
	if (type == RTE_COMP_COMPRESS) {
		x.compress.algo = RTE_COMP_ALGO_DEFLATE;
		x.compress.deflate.huffman = huff;
		x.compress.level = level;
		x.compress.window_size = 15;            /* 2^15 = 32 KB window */
		x.compress.chksum = RTE_COMP_CHECKSUM_NONE;
		x.compress.hash_algo = RTE_COMP_HASH_ALGO_NONE;
	} else {
		x.decompress.algo = RTE_COMP_ALGO_DEFLATE;
		x.decompress.window_size = 15;
		x.decompress.chksum = RTE_COMP_CHECKSUM_NONE;
		x.decompress.hash_algo = RTE_COMP_HASH_ALGO_NONE;
	}
	int rc = rte_compressdev_private_xform_create(dev_id, &x, &priv);
	if (rc < 0)
		rte_exit(EXIT_FAILURE, "private_xform_create: %d\n", rc);
	return priv;
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

static const char *status_str(uint8_t s)
{
	switch (s) {
	case RTE_COMP_OP_STATUS_SUCCESS: return "SUCCESS";
	case RTE_COMP_OP_STATUS_NOT_PROCESSED: return "NOT_PROCESSED";
	case RTE_COMP_OP_STATUS_INVALID_ARGS: return "INVALID_ARGS";
	case RTE_COMP_OP_STATUS_ERROR: return "ERROR";
	case RTE_COMP_OP_STATUS_OUT_OF_SPACE_TERMINATED: return "OUT_OF_SPACE_TERMINATED";
	case RTE_COMP_OP_STATUS_OUT_OF_SPACE_RECOVERABLE: return "OUT_OF_SPACE_RECOVERABLE";
	default: return "other";
	}
}

int main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	/* ---- 1. discover ------------------------------------------------ */
	printf("compressdevs: %u\n", rte_compressdev_count());
	int id = rte_compressdev_get_dev_id("compress_zlib0");
	if (id < 0)
		rte_exit(EXIT_FAILURE, "no compress_zlib0 (pass --vdev=compress_zlib0)\n");
	dev_id = (uint8_t)id;

	struct rte_compressdev_info info;
	rte_compressdev_info_get(dev_id, &info);
	printf("dev %u driver=%s max_nb_queue_pairs=%u\n", dev_id, info.driver_name,
	       info.max_nb_queue_pairs);

	const struct rte_compressdev_capabilities *cap =
		rte_compressdev_capability_get(dev_id, RTE_COMP_ALGO_DEFLATE);
	if (cap == NULL)
		rte_exit(EXIT_FAILURE, "no DEFLATE capability\n");
	printf("DEFLATE: window 2^%u..2^%u, feature flags 0x%" PRIx64 "\n",
	       cap->window_size.min, cap->window_size.max, cap->comp_feature_flags);
	static const struct { uint64_t f; const char *n; } ff[] = {
		{ RTE_COMP_FF_STATEFUL_COMPRESSION, "STATEFUL_COMPRESSION" },
		{ RTE_COMP_FF_STATEFUL_DECOMPRESSION, "STATEFUL_DECOMPRESSION" },
		{ RTE_COMP_FF_OOP_SGL_IN_SGL_OUT, "OOP_SGL_IN_SGL_OUT" },
		{ RTE_COMP_FF_CRC32_CHECKSUM, "CRC32_CHECKSUM" },
		{ RTE_COMP_FF_ADLER32_CHECKSUM, "ADLER32_CHECKSUM" },
		{ RTE_COMP_FF_NONCOMPRESSED_BLOCKS, "NONCOMPRESSED_BLOCKS" },
		{ RTE_COMP_FF_HUFFMAN_FIXED, "HUFFMAN_FIXED" },
		{ RTE_COMP_FF_HUFFMAN_DYNAMIC, "HUFFMAN_DYNAMIC" },
	};
	for (unsigned i = 0; i < RTE_DIM(ff); i++)
		printf("  %-24s %s\n", ff[i].n, (cap->comp_feature_flags & ff[i].f) ? "yes" : "no");

	/* ---- 2. configure, queue pair, start ---------------------------- */
	struct rte_compressdev_config cfg = {
		.socket_id = (int)rte_socket_id(),
		.nb_queue_pairs = 1,
		.max_nb_priv_xforms = 16,   /* we create up to 12 at once     */
		.max_nb_streams = 1,        /* asked for, zlib cannot honour  */
	};
	if (rte_compressdev_configure(dev_id, &cfg) < 0)
		rte_exit(EXIT_FAILURE, "configure\n");
	/* max_inflight_ops: how many ops may be "in the kitchen" at once */
	if (rte_compressdev_queue_pair_setup(dev_id, 0, 64, rte_socket_id()) < 0)
		rte_exit(EXIT_FAILURE, "queue_pair_setup\n");
	if (rte_compressdev_start(dev_id) < 0)
		rte_exit(EXIT_FAILURE, "start\n");

	/* ---- 3. stateful? ----------------------------------------------- */
	{
		struct rte_comp_xform x = { .type = RTE_COMP_COMPRESS };
		x.compress.algo = RTE_COMP_ALGO_DEFLATE;
		x.compress.level = RTE_COMP_LEVEL_PMD_DEFAULT;
		x.compress.window_size = 15;
		void *stream = NULL;
		int rc = rte_compressdev_stream_create(dev_id, &x, &stream);
		printf("rte_compressdev_stream_create -> %d (%s)\n", rc,
		       rc == -ENOTSUP ? "-ENOTSUP: no stateful support, use stateless ops" : "ok");
		if (rc == 0)
			rte_compressdev_stream_free(dev_id, stream);
	}

	mbuf_pool = rte_pktmbuf_pool_create("ch27_mb", 64, 0, 0,
					    BUF_ROOM + RTE_PKTMBUF_HEADROOM, rte_socket_id());
	op_pool = rte_comp_op_pool_create("ch27_ops", 32, 0, 0, rte_socket_id());
	if (mbuf_pool == NULL || op_pool == NULL)
		rte_exit(EXIT_FAILURE, "pools\n");
	make_input();

	void *dx = make_xform(RTE_COMP_DECOMPRESS, 0, 0);

	/* ---- 4. levels 1..9 --------------------------------------------- */
	printf("\nlevel  in(B)  out(B)  ratio   comp_us(med/min/max)  decomp  verify\n");
	struct rte_mbuf *src = mbuf_with(input, IN_LEN);
	for (int level = RTE_COMP_LEVEL_MIN; level <= RTE_COMP_LEVEL_MAX; level++) {
		void *cx = make_xform(RTE_COMP_COMPRESS, level, RTE_COMP_HUFFMAN_DYNAMIC);
		uint64_t t[REPS];
		uint32_t produced = 0;
		struct rte_mbuf *dst = NULL;

		for (int r = 0; r < REPS; r++) {
			if (dst)
				rte_pktmbuf_free(dst);
			dst = mbuf_with(NULL, BUF_ROOM);
			uint64_t t0 = rte_rdtsc_precise();
			struct rte_comp_op *op = do_op(cx, src, 0, IN_LEN, dst, 0, RTE_COMP_FLUSH_FINAL);
			t[r] = rte_rdtsc_precise() - t0;
			if (op->status != RTE_COMP_OP_STATUS_SUCCESS)
				rte_exit(EXIT_FAILURE, "compress status %s\n", status_str(op->status));
			produced = op->produced;
			rte_comp_op_free(op);
		}
		qsort(t, REPS, sizeof(t[0]), cmp_u64);
		double hz = rte_get_tsc_hz() / 1e6;

		/* decompress into a fresh buffer and compare byte by byte */
		struct rte_mbuf *out = mbuf_with(NULL, BUF_ROOM);
		struct rte_comp_op *op = do_op(dx, dst, 0, produced, out, 0, RTE_COMP_FLUSH_FINAL);
		int ok = op->status == RTE_COMP_OP_STATUS_SUCCESS && op->produced == IN_LEN &&
			 memcmp(input, rte_pktmbuf_mtod(out, char *), IN_LEN) == 0;
		printf("%5d  %5u  %6u  %5.1f%%  %6.0f / %4.0f / %4.0f    %-7s %s\n",
		       level, IN_LEN, produced, 100.0 * produced / IN_LEN,
		       t[REPS / 2] / hz, t[0] / hz, t[REPS - 1] / hz,
		       status_str(op->status), ok ? "match" : "MISMATCH");
		rte_comp_op_free(op);

		if (level == 6) {             /* keep a copy for python to check */
			FILE *f = fopen("deflate_l6.bin", "wb");
			if (f) {
				fwrite(rte_pktmbuf_mtod(dst, void *), 1, produced, f);
				fclose(f);
			}
		}
		rte_pktmbuf_free(out);
		rte_pktmbuf_free(dst);
		rte_compressdev_private_xform_free(dev_id, cx);
	}

	/* ---- 5. fixed vs dynamic Huffman -------------------------------- */
	for (int h = 0; h < 2; h++) {
		enum rte_comp_huffman hf = h ? RTE_COMP_HUFFMAN_DYNAMIC : RTE_COMP_HUFFMAN_FIXED;
		void *cx = make_xform(RTE_COMP_COMPRESS, 6, hf);
		struct rte_mbuf *dst = mbuf_with(NULL, BUF_ROOM);
		struct rte_comp_op *op = do_op(cx, src, 0, IN_LEN, dst, 0, RTE_COMP_FLUSH_FINAL);
		printf("level 6, %-7s Huffman: %u -> %u bytes\n", h ? "dynamic" : "fixed",
		       op->consumed, op->produced);
		rte_comp_op_free(op);
		rte_pktmbuf_free(dst);
		rte_compressdev_private_xform_free(dev_id, cx);
	}

	/* ---- 6. destination too small ----------------------------------- */
	{
		void *cx = make_xform(RTE_COMP_COMPRESS, 6, RTE_COMP_HUFFMAN_DYNAMIC);
		struct rte_mbuf *dst = mbuf_with(NULL, 256);  /* far too small */
		struct rte_comp_op *op = do_op(cx, src, 0, IN_LEN, dst, 0, RTE_COMP_FLUSH_FINAL);
		printf("dst=256 B: status=%s consumed=%u produced=%u\n",
		       status_str(op->status), op->consumed, op->produced);
		printf("  -> TERMINATED means: output is unusable, resubmit the whole op with a bigger dst\n");
		rte_comp_op_free(op);
		rte_pktmbuf_free(dst);
		rte_compressdev_private_xform_free(dev_id, cx);
	}

	/* ---- 7. independent chunks vs continued history ----------------- */
	{
		const uint32_t CH = 4096, NCH = IN_LEN / CH;
		uint32_t indep = 0, cont = 0;
		void *cx = make_xform(RTE_COMP_COMPRESS, 6, RTE_COMP_HUFFMAN_DYNAMIC);
		struct rte_mbuf *joined = mbuf_with(NULL, BUF_ROOM);
		uint32_t woff = 0;

		/* (a) four independent streams: each FLUSH_FINAL resets the window */
		for (uint32_t c = 0; c < NCH; c++) {
			struct rte_mbuf *dst = mbuf_with(NULL, BUF_ROOM);
			struct rte_comp_op *op = do_op(cx, src, c * CH, CH, dst, 0, RTE_COMP_FLUSH_FINAL);
			printf("  chunk %u flush=FINAL consumed=%u produced=%u (independent)\n", c,
			       op->consumed, op->produced);
			indep += op->produced;
			rte_comp_op_free(op);
			rte_pktmbuf_free(dst);
		}
		/* (b) one stream in four ops: SYNC keeps the history, FINAL closes it.
		 * CONTRACT VIOLATION, on purpose: rte_comp.h (enum rte_comp_op_type,
		 * RTE_COMP_OP_STATELESS) requires FLUSH_FULL or FLUSH_FINAL for a
		 * stateless op. This only "works" because zlib_pmd.c skips
		 * deflateReset() when flush == SYNC. Do not copy this into real
		 * code: use RTE_COMP_OP_STATEFUL + rte_compressdev_stream_create()
		 * on a device advertising RTE_COMP_FF_STATEFUL_COMPRESSION. */
		for (uint32_t c = 0; c < NCH; c++) {
			struct rte_comp_op *op = do_op(cx, src, c * CH, CH, joined, woff,
				c == NCH - 1 ? RTE_COMP_FLUSH_FINAL : RTE_COMP_FLUSH_SYNC);
			printf("  chunk %u flush=%s consumed=%u produced=%u\n", c,
			       c == NCH - 1 ? "FINAL" : "SYNC ", op->consumed, op->produced);
			woff += op->produced;
			rte_comp_op_free(op);
		}
		cont = woff;
		printf("4 x 4 KB chunks: independent streams %u B, one continued stream %u B\n",
		       indep, cont);
		/* the continued output is ONE valid DEFLATE stream: decode it in one op */
		struct rte_mbuf *out = mbuf_with(NULL, BUF_ROOM);
		struct rte_comp_op *op = do_op(dx, joined, 0, cont, out, 0, RTE_COMP_FLUSH_FINAL);
		printf("decompress continued stream: %s produced=%u %s\n", status_str(op->status),
		       op->produced,
		       (op->produced == IN_LEN &&
			!memcmp(input, rte_pktmbuf_mtod(out, char *), IN_LEN)) ? "match" : "MISMATCH");
		rte_comp_op_free(op);
		rte_pktmbuf_free(out);
		rte_pktmbuf_free(joined);
		rte_compressdev_private_xform_free(dev_id, cx);
	}

	/* ---- teardown --------------------------------------------------- */
	struct rte_compressdev_stats st;
	rte_compressdev_stats_get(dev_id, &st);
	printf("device stats: enqueued=%" PRIu64 " dequeued=%" PRIu64 " enq_err=%" PRIu64
	       " deq_err=%" PRIu64 "\n", st.enqueued_count, st.dequeued_count,
	       st.enqueue_err_count, st.dequeue_err_count);
	rte_pktmbuf_free(src);
	rte_compressdev_private_xform_free(dev_id, dx);
	rte_compressdev_stop(dev_id);
	rte_compressdev_close(dev_id);
	rte_eal_cleanup();
	return 0;
}
