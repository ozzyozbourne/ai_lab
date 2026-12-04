/* SPDX-License-Identifier: BSD-3-Clause
 *
 * aes_gcm.c - Chapter 26, example 3.
 *
 * AEAD with AES-128-GCM on crypto_openssl:
 *   1. encrypt NIST GCM test case 4 (60 B plaintext, 20 B AAD, 12 B IV) and
 *      compare ciphertext and tag with the published vector;
 *   2. decrypt + verify the result (status SUCCESS);
 *   3. flip one ciphertext bit and decrypt again (status AUTH_FAILED);
 *   4. back-pressure: enqueue 48 ops on a queue pair with 32 descriptors and
 *      never dequeue: enqueue_burst() accepts fewer than asked;
 *   5. ask for synchronous CPU crypto on this device and print the answer;
 *   6. ask for the raw data path (rte_cryptodev_get_raw_dp_ctx_size() and
 *      rte_cryptodev_configure_raw_dp_ctx()) and print the answer.
 *
 * Where things live (the part people get wrong):
 *   IV      -> op private area, at xform.aead.iv.offset (copied per op)
 *   AAD     -> any buffer you own, op->sym->aead.aad.data (+ .phys_addr)
 *   digest  -> right after the ciphertext in the mbuf, op->sym->aead.digest
 *   data    -> op->sym->aead.data.offset / .length inside m_src
 *
 * Run:
 *   ./aes_gcm -l 0 --no-pci --no-huge -m 128 --file-prefix=ch26-gcm \
 *       --vdev=crypto_openssl0
 */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_mbuf.h>
#include <rte_cryptodev.h>

#define IV_OFFSET (sizeof(struct rte_crypto_op) + sizeof(struct rte_crypto_sym_op))
#define TAG_LEN   16

/* NIST / McGrew-Viega GCM spec, test case 4 (AES-128). */
static const uint8_t K[16] = {
	0xfe,0xff,0xe9,0x92,0x86,0x65,0x73,0x1c,0x6d,0x6a,0x8f,0x94,0x67,0x30,0x83,0x08 };
static const uint8_t IV[12] = {
	0xca,0xfe,0xba,0xbe,0xfa,0xce,0xdb,0xad,0xde,0xca,0xf8,0x88 };
static const uint8_t AAD[20] = {
	0xfe,0xed,0xfa,0xce,0xde,0xad,0xbe,0xef,0xfe,0xed,0xfa,0xce,0xde,0xad,0xbe,0xef,
	0xab,0xad,0xda,0xd2 };
static const uint8_t P[60] = {
	0xd9,0x31,0x32,0x25,0xf8,0x84,0x06,0xe5,0xa5,0x59,0x09,0xc5,0xaf,0xf5,0x26,0x9a,
	0x86,0xa7,0xa9,0x53,0x15,0x34,0xf7,0xda,0x2e,0x4c,0x30,0x3d,0x8a,0x31,0x8a,0x72,
	0x1c,0x3c,0x0c,0x95,0x95,0x68,0x09,0x53,0x2f,0xcf,0x0e,0x24,0x49,0xa6,0xb5,0x25,
	0xb1,0x6a,0xed,0xf5,0xaa,0x0d,0xe6,0x57,0xba,0x63,0x7b,0x39 };
static const uint8_t C_expected[60] = {
	0x42,0x83,0x1e,0xc2,0x21,0x77,0x74,0x24,0x4b,0x72,0x21,0xb7,0x84,0xd0,0xd4,0x9c,
	0xe3,0xaa,0x21,0x2f,0x2c,0x02,0xa4,0xe0,0x35,0xc1,0x7e,0x23,0x29,0xac,0xa1,0x2e,
	0x21,0xd5,0x14,0xb2,0x54,0x66,0x93,0x1c,0x7d,0x8f,0x6a,0x5a,0xac,0x84,0xaa,0x05,
	0x1b,0xa3,0x0b,0x39,0x6a,0x0a,0xac,0x97,0x3d,0x58,0xe0,0x91 };
static const uint8_t T_expected[16] = {
	0x5b,0xc9,0x4f,0xbc,0x32,0x21,0xa5,0xdb,0x94,0xfa,0xe9,0x5a,0xe7,0x12,0x1a,0x47 };

static void
hex(const char *label, const uint8_t *p, unsigned n)
{
	printf("%s", label);
	for (unsigned i = 0; i < n; i++)
		printf("%02x", p[i]);
	printf("\n");
}

static const char *
status_str(uint8_t s)
{
	static const char *names[] = { "SUCCESS", "NOT_PROCESSED", "AUTH_FAILED",
		"INVALID_SESSION", "INVALID_ARGS", "ERROR" };
	return s < RTE_DIM(names) ? names[s] : "?";
}

static struct rte_mempool *mbuf_mp, *op_mp, *sess_mp;

/* Allocate an mbuf and append len bytes; exit on failure. */
static uint8_t *
new_pkt(struct rte_mbuf **mp, uint16_t len)
{
	struct rte_mbuf *m = rte_pktmbuf_alloc(mbuf_mp);
	uint8_t *d = m ? (uint8_t *)rte_pktmbuf_append(m, len) : NULL;
	if (d == NULL)
		rte_exit(EXIT_FAILURE, "mbuf alloc/append failed\n");
	*mp = m;
	return d;
}
static uint8_t aad_buf[32];	/* AAD lives in app memory, padded to 16 B */

/* Build one AEAD op over a packet that holds [data | 16 B tag]. */
static struct rte_crypto_op *
make_op(void *sess, struct rte_mbuf *m, uint32_t len)
{
	struct rte_crypto_op *op = rte_crypto_op_alloc(op_mp, RTE_CRYPTO_OP_TYPE_SYMMETRIC);
	if (op == NULL)
		rte_exit(EXIT_FAILURE, "op pool empty\n");
	memcpy(rte_crypto_op_ctod_offset(op, uint8_t *, IV_OFFSET), IV, sizeof(IV));
	rte_crypto_op_attach_sym_session(op, sess);
	op->sym->m_src = m;
	op->sym->aead.data.offset = 0;
	op->sym->aead.data.length = len;
	op->sym->aead.digest.data = rte_pktmbuf_mtod_offset(m, uint8_t *, len);
	op->sym->aead.digest.phys_addr = rte_pktmbuf_iova_offset(m, len);
	op->sym->aead.aad.data = aad_buf;
	op->sym->aead.aad.phys_addr = rte_mem_virt2iova(aad_buf);
	return op;
}

static struct rte_crypto_op *
run_one(uint8_t dev, uint16_t qp, struct rte_crypto_op *op)
{
	struct rte_crypto_op *done;
	if (rte_cryptodev_enqueue_burst(dev, qp, &op, 1) != 1)
		rte_exit(EXIT_FAILURE, "enqueue refused\n");
	while (rte_cryptodev_dequeue_burst(dev, qp, &done, 1) == 0)
		;
	return done;
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	int dev = rte_cryptodev_get_dev_id("crypto_openssl0");
	if (dev < 0)
		rte_exit(EXIT_FAILURE, "add --vdev=crypto_openssl0\n");

	/* Check the exact parameters before building anything. */
	struct rte_cryptodev_sym_capability_idx idx = {
		.type = RTE_CRYPTO_SYM_XFORM_AEAD, .algo.aead = RTE_CRYPTO_AEAD_AES_GCM };
	const struct rte_cryptodev_symmetric_capability *cap =
		rte_cryptodev_sym_capability_get(dev, &idx);
	if (cap == NULL || rte_cryptodev_sym_capability_check_aead(cap, 16, TAG_LEN,
							sizeof(AAD), sizeof(IV)) != 0)
		rte_exit(EXIT_FAILURE, "AES-GCM key16/tag16/aad20/iv12 not supported\n");
	printf("capability check: AES-GCM key 16, tag 16, aad 20, iv 12 -> OK\n");

	/* Two queue pairs: qp 0 for normal work, qp 1 (32 descriptors) for
	 * the back-pressure test. */
	struct rte_cryptodev_config conf = { .socket_id = rte_socket_id(), .nb_queue_pairs = 2 };
	if (rte_cryptodev_configure(dev, &conf) < 0)
		rte_exit(EXIT_FAILURE, "configure\n");
	sess_mp = rte_cryptodev_sym_session_pool_create("ch26_gsess", 8,
		rte_cryptodev_sym_get_private_session_size(dev), 0, 0, rte_socket_id());
	if (sess_mp == NULL)
		rte_exit(EXIT_FAILURE, "session pool: %s\n", rte_strerror(rte_errno));
	struct rte_cryptodev_qp_conf qc = { .nb_descriptors = 128, .mp_session = sess_mp };
	if (rte_cryptodev_queue_pair_setup(dev, 0, &qc, rte_socket_id()) < 0)
		rte_exit(EXIT_FAILURE, "qp 0 setup\n");
	qc.nb_descriptors = 32;
	if (rte_cryptodev_queue_pair_setup(dev, 1, &qc, rte_socket_id()) < 0)
		rte_exit(EXIT_FAILURE, "qp 1 setup\n");
	if (rte_cryptodev_start(dev) < 0)
		rte_exit(EXIT_FAILURE, "start\n");

	mbuf_mp = rte_pktmbuf_pool_create("ch26_gmbuf", 128, 0, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	op_mp = rte_crypto_op_pool_create("ch26_gops", RTE_CRYPTO_OP_TYPE_SYMMETRIC,
			128, 0, 16, rte_socket_id());
	if (mbuf_mp == NULL || op_mp == NULL)
		rte_exit(EXIT_FAILURE, "pool create: %s\n", rte_strerror(rte_errno));
	memcpy(aad_buf, AAD, sizeof(AAD));

	/* One AEAD xform replaces the cipher+auth chain. */
	struct rte_crypto_sym_xform x;
	memset(&x, 0, sizeof(x));
	x.type = RTE_CRYPTO_SYM_XFORM_AEAD;
	x.aead.op = RTE_CRYPTO_AEAD_OP_ENCRYPT;
	x.aead.algo = RTE_CRYPTO_AEAD_AES_GCM;
	x.aead.key.data = K;
	x.aead.key.length = sizeof(K);
	x.aead.iv.offset = IV_OFFSET;
	x.aead.iv.length = sizeof(IV);
	x.aead.digest_length = TAG_LEN;
	x.aead.aad_length = sizeof(AAD);
	void *enc = rte_cryptodev_sym_session_create(dev, &x, sess_mp);
	x.aead.op = RTE_CRYPTO_AEAD_OP_DECRYPT;
	void *dec = rte_cryptodev_sym_session_create(dev, &x, sess_mp);
	if (enc == NULL || dec == NULL)
		rte_exit(EXIT_FAILURE, "session: %s\n", rte_strerror(rte_errno));

	/* --- 1. encrypt --- */
	struct rte_mbuf *m;
	uint8_t *d = new_pkt(&m, sizeof(P) + TAG_LEN);
	memcpy(d, P, sizeof(P));
	struct rte_crypto_op *op = run_one(dev, 0, make_op(enc, m, sizeof(P)));
	printf("[1] encrypt          status=%s\n", status_str(op->status));
	hex("    ciphertext ", d, 16);
	hex("    tag        ", d + sizeof(P), TAG_LEN);
	printf("    matches NIST test case 4: ciphertext %s, tag %s\n",
	       memcmp(d, C_expected, sizeof(C_expected)) ? "NO" : "yes",
	       memcmp(d + sizeof(P), T_expected, TAG_LEN) ? "NO" : "yes");
	rte_crypto_op_free(op);

	/* --- 2. decrypt + verify (in place: plaintext replaces ciphertext) --- */
	op = run_one(dev, 0, make_op(dec, m, sizeof(P)));
	printf("[2] decrypt+verify   status=%s, plaintext %s\n", status_str(op->status),
	       memcmp(d, P, sizeof(P)) ? "differs" : "restored");
	rte_crypto_op_free(op);

	/* --- 3. tamper: re-encrypt, flip one bit, decrypt --- */
	rte_crypto_op_free(run_one(dev, 0, make_op(enc, m, sizeof(P))));
	d[10] ^= 0x80;
	op = run_one(dev, 0, make_op(dec, m, sizeof(P)));
	printf("[3] bit 7 of byte 10 flipped -> status=%s (%u)\n",
	       status_str(op->status), op->status);
	rte_crypto_op_free(op);
	aad_buf[0] ^= 1;	/* and the AAD is covered too */
	d[10] ^= 0x80;
	op = run_one(dev, 0, make_op(dec, m, sizeof(P)));
	printf("    ciphertext fixed, AAD byte 0 changed -> status=%s\n",
	       status_str(op->status));
	aad_buf[0] ^= 1;
	rte_crypto_op_free(op);
	rte_pktmbuf_free(m);

	/* --- 4. partial enqueue: 48 ops into a 32-descriptor qp, no dequeue --- */
	struct rte_crypto_op *burst[48];
	struct rte_mbuf *pk[48];
	uint8_t ref[48][32];	/* 16 B of ciphertext + the tag, computed one by one */
	unsigned n = 0;
	for (; n < 48; n++) {
		d = new_pkt(&m, 64 + TAG_LEN);
		memset(d, n, 64);
		rte_crypto_op_free(run_one(dev, 0, make_op(enc, m, 64)));
		memcpy(ref[n], d, 16);
		memcpy(ref[n] + 16, d + 64, TAG_LEN);
		rte_pktmbuf_free(m);
	}
	for (n = 0; n < 48; n++) {
		uint8_t *p = new_pkt(&pk[n], 64 + TAG_LEN);
		memset(p, n, 64);
		burst[n] = make_op(enc, pk[n], 64);
	}
	uint16_t acc = rte_cryptodev_enqueue_burst(dev, 1, burst, 48);
	printf("[4] qp1 has 32 descriptors: enqueue 48 without dequeuing -> accepted %u\n", acc);
	/* The right reaction: dequeue (make room), then retry from burst[acc]. */
	unsigned sent = acc, done = 0, rounds = 0;
	while (done < 48) {
		struct rte_crypto_op *out[32];
		uint16_t k = rte_cryptodev_dequeue_burst(dev, 1, out, 32);
		for (uint16_t i = 0; i < k; i++) {
			uint8_t *c = rte_pktmbuf_mtod(out[i]->sym->m_src, uint8_t *);
			/* which packet is this? find its mbuf in pk[] */
			for (unsigned j = 0; j < 48; j++)
				if (pk[j] == out[i]->sym->m_src &&
				    (memcmp(c, ref[j], 16) != 0 || memcmp(c + 64, ref[j] + 16, TAG_LEN) != 0))
					printf("    op %u: status %s but ciphertext %s, tag %s: the PMD had"
					       " already processed it when it refused it\n", j,
					       status_str(out[i]->status),
					       memcmp(c, ref[j], 16) ? "WRONG" : "ok",
					       memcmp(c + 64, ref[j] + 16, TAG_LEN) ? "WRONG" : "ok");
			rte_pktmbuf_free(out[i]->sym->m_src);
			rte_crypto_op_free(out[i]);
		}
		done += k;
		if (sent < 48)
			sent += rte_cryptodev_enqueue_burst(dev, 1, burst + sent, 48 - sent);
		rounds++;
	}
	printf("    dequeue-then-retry loop: all 48 done in %u rounds\n", rounds);

	/* --- 5. synchronous CPU crypto: same session, no queue pair --- */
	{
		uint8_t buf[64] = { 0 }, tag[TAG_LEN], ivb[16];
		struct rte_crypto_vec v = { .base = buf, .len = 64, .tot_len = 64 };
		struct rte_crypto_sgl sgl = { .vec = &v, .num = 1 };
		struct rte_crypto_va_iova_ptr ivp = { .va = ivb }, dg = { .va = tag },
			ad = { .va = aad_buf };
		int32_t st = 0;
		struct rte_crypto_sym_vec vec = { .num = 1, .src_sgl = &sgl, .iv = &ivp,
			.digest = &dg, .aad = &ad, .status = &st };
		union rte_crypto_sym_ofs ofs = { .raw = 0 };
		memcpy(ivb, IV, sizeof(IV));
		uint32_t ok = rte_cryptodev_sym_cpu_crypto_process(dev, enc, ofs, &vec);
		printf("[5] rte_cryptodev_sym_cpu_crypto_process -> %u done, status[0]=%d (%s)\n",
		       ok, st, rte_strerror(st));
	}

	/* --- 6. raw data path: buffers as vectors, no mbufs and no ops ---
	 * Both setup calls check RTE_CRYPTODEV_FF_SYM_RAW_DP and return
	 * -ENOTSUP when the PMD lacks it. rte_cryptodev_raw_enqueue_burst()
	 * itself never returns -ENOTSUP: it just calls ctx->enqueue_burst, so
	 * it may only be used with a ctx that configure_raw_dp_ctx() filled. */
	{
		struct rte_cryptodev_info info;
		rte_cryptodev_info_get(dev, &info);
		printf("[6] FF_SYM_RAW_DP advertised: %s\n",
		       (info.feature_flags & RTE_CRYPTODEV_FF_SYM_RAW_DP) ? "yes" : "no");
		int sz = rte_cryptodev_get_raw_dp_ctx_size(dev);
		printf("    rte_cryptodev_get_raw_dp_ctx_size -> %d (%s)\n",
		       sz, sz < 0 ? rte_strerror(-sz) : "bytes");
		struct rte_crypto_raw_dp_ctx ctx;	/* would need sz bytes */
		union rte_cryptodev_session_ctx sctx = { .crypto_sess = enc };
		memset(&ctx, 0, sizeof(ctx));
		int r = rte_cryptodev_configure_raw_dp_ctx(dev, 0, &ctx,
				RTE_CRYPTO_OP_WITH_SESSION, sctx, 0);
		printf("    rte_cryptodev_configure_raw_dp_ctx -> %d (%s)\n",
		       r, r < 0 ? rte_strerror(-r) : "ok");
	}

	struct rte_cryptodev_stats s;
	rte_cryptodev_stats_get(dev, &s);
	printf("stats: enqueued=%" PRIu64 " dequeued=%" PRIu64 " enqueue_err=%" PRIu64 "\n",
	       s.enqueued_count, s.dequeued_count, s.enqueue_err_count);

	rte_cryptodev_sym_session_free(dev, enc);
	rte_cryptodev_sym_session_free(dev, dec);
	rte_cryptodev_stop(dev);
	rte_cryptodev_close(dev);
	rte_eal_cleanup();
	return 0;
}
