/* SPDX-License-Identifier: BSD-3-Clause
 *
 * aes_cbc_hmac.c - Chapter 26, example 2.
 *
 * A chained symmetric session on crypto_openssl, the way ESP does it:
 *   outbound: CIPHER(AES-128-CBC encrypt) -> AUTH(SHA1-HMAC generate)
 *             = encrypt-then-MAC, the digest covers the ciphertext
 *   inbound:  AUTH(SHA1-HMAC verify) -> CIPHER(AES-128-CBC decrypt)
 *             out-of-place: the plaintext is written to a second mbuf (m_dst)
 *
 * It walks the whole lookaside life cycle (configure, queue pair, start,
 * session pool, op pool with an IV area, enqueue, dequeue, stats) and adds
 * an enqueue callback that counts every op that enters queue pair 0.
 * run.sh recomputes the ciphertext and HMAC with the openssl command line
 * tool so you can check the bytes yourself.
 *
 * Run:
 *   ./aes_cbc_hmac -l 0 --no-pci --no-huge -m 128 --file-prefix=ch26-cbc \
 *       --vdev=crypto_openssl0
 */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_mbuf.h>
#include <rte_cryptodev.h>

/* The IV lives in the op's private area, right after the sym op. The PMD
 * finds it through xform.cipher.iv.offset, measured from the start of the op. */
#define IV_OFFSET (sizeof(struct rte_crypto_op) + sizeof(struct rte_crypto_sym_op))
#define DATA_LEN  64		/* a multiple of the AES block (16) */
#define DIGEST_LEN 20		/* full SHA1 HMAC; ESP would truncate to 12 */

static uint8_t cipher_key[16] = "0123456789abcdef";
static uint8_t auth_key[20]   = "hmac-sha1-key-20byte";
static uint8_t iv[16]         = "IVIVIVIVIVIVIVIV";
static const char plaintext[DATA_LEN + 1] =
	"DPDK lookaside crypto: 64 bytes of plaintext, exactly 4 blocks!!";

static uint64_t ops_seen_by_callback;

/* Enqueue callback: runs inside rte_cryptodev_enqueue_burst(), before the
 * PMD sees the burst. It may inspect or even drop ops (by returning fewer). */
static uint16_t
count_ops(uint16_t dev_id, uint16_t qp_id, struct rte_crypto_op **ops,
	  uint16_t nb_ops, void *arg)
{
	RTE_SET_USED(dev_id);
	RTE_SET_USED(qp_id);
	RTE_SET_USED(ops);
	*(uint64_t *)arg += nb_ops;
	return nb_ops;
}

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
	switch (s) {
	case RTE_CRYPTO_OP_STATUS_SUCCESS:        return "SUCCESS";
	case RTE_CRYPTO_OP_STATUS_NOT_PROCESSED:  return "NOT_PROCESSED";
	case RTE_CRYPTO_OP_STATUS_AUTH_FAILED:    return "AUTH_FAILED";
	case RTE_CRYPTO_OP_STATUS_INVALID_SESSION:return "INVALID_SESSION";
	case RTE_CRYPTO_OP_STATUS_INVALID_ARGS:   return "INVALID_ARGS";
	default:                                  return "ERROR";
	}
}

/* Enqueue one op and poll until it comes back. A hardware PMD would
 * finish later; the openssl PMD does the work inside enqueue. */
static struct rte_crypto_op *
run_one(uint8_t dev, struct rte_crypto_op *op)
{
	struct rte_crypto_op *done = NULL;
	unsigned polls = 0;

	if (rte_cryptodev_enqueue_burst(dev, 0, &op, 1) != 1)
		rte_exit(EXIT_FAILURE, "enqueue refused the op\n");
	while (rte_cryptodev_dequeue_burst(dev, 0, &done, 1) == 0)
		polls++;
	printf("  dequeued after %u empty polls, status=%s\n", polls,
	       status_str(done->status));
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

	/* 1. configure: one queue pair is enough for one lcore */
	struct rte_cryptodev_config conf = {
		.socket_id = rte_socket_id(),
		.nb_queue_pairs = 1,
	};
	if (rte_cryptodev_configure(dev, &conf) < 0)
		rte_exit(EXIT_FAILURE, "configure failed\n");

	/* 2. session pool: element size comes from the driver */
	unsigned sess_sz = rte_cryptodev_sym_get_private_session_size(dev);
	struct rte_mempool *sess_mp = rte_cryptodev_sym_session_pool_create(
		"ch26_sess", 16, sess_sz, 0, 0, rte_socket_id());
	if (sess_mp == NULL)
		rte_exit(EXIT_FAILURE, "session pool: %s\n", rte_strerror(rte_errno));
	printf("session private size for %s: %u bytes\n",
	       rte_cryptodev_name_get(dev), sess_sz);

	/* 3. queue pair: 128 in-flight ops; mp_session is only used by
	 *    session-less ops, but setting it costs nothing */
	struct rte_cryptodev_qp_conf qp_conf = {
		.nb_descriptors = 128,
		.mp_session = sess_mp,
	};
	if (rte_cryptodev_queue_pair_setup(dev, 0, &qp_conf, rte_socket_id()) < 0)
		rte_exit(EXIT_FAILURE, "queue pair setup failed\n");

	/* enqueue callbacks must be added after configure; keep the handle so
	 * the callback can be removed again before the device is stopped */
	struct rte_cryptodev_cb *enq_cb = rte_cryptodev_add_enq_callback(dev, 0,
					count_ops, &ops_seen_by_callback);
	if (enq_cb == NULL)
		printf("enq callback not available: %s\n", rte_strerror(rte_errno));

	if (rte_cryptodev_start(dev) < 0)
		rte_exit(EXIT_FAILURE, "start failed\n");

	/* 4. pools for packets and for ops. The op pool's private size (16)
	 *    is the room for the IV behind each op. */
	struct rte_mempool *mbuf_mp = rte_pktmbuf_pool_create("ch26_mbuf", 64, 0, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	struct rte_mempool *op_mp = rte_crypto_op_pool_create("ch26_ops",
			RTE_CRYPTO_OP_TYPE_SYMMETRIC, 64, 0, 16, rte_socket_id());
	if (mbuf_mp == NULL || op_mp == NULL)
		rte_exit(EXIT_FAILURE, "pool create failed\n");

	/* 5. outbound session: CIPHER then AUTH. Zero every xform first. */
	struct rte_crypto_sym_xform enc_cipher, enc_auth;
	memset(&enc_cipher, 0, sizeof(enc_cipher));
	memset(&enc_auth, 0, sizeof(enc_auth));
	enc_cipher.type = RTE_CRYPTO_SYM_XFORM_CIPHER;
	enc_cipher.next = &enc_auth;			/* chain order = processing order */
	enc_cipher.cipher.op = RTE_CRYPTO_CIPHER_OP_ENCRYPT;
	enc_cipher.cipher.algo = RTE_CRYPTO_CIPHER_AES_CBC;
	enc_cipher.cipher.key.data = cipher_key;
	enc_cipher.cipher.key.length = sizeof(cipher_key);
	enc_cipher.cipher.iv.offset = IV_OFFSET;
	enc_cipher.cipher.iv.length = 16;
	enc_auth.type = RTE_CRYPTO_SYM_XFORM_AUTH;
	enc_auth.auth.op = RTE_CRYPTO_AUTH_OP_GENERATE;
	enc_auth.auth.algo = RTE_CRYPTO_AUTH_SHA1_HMAC;
	enc_auth.auth.key.data = auth_key;
	enc_auth.auth.key.length = sizeof(auth_key);
	enc_auth.auth.digest_length = DIGEST_LEN;

	void *enc_sess = rte_cryptodev_sym_session_create(dev, &enc_cipher, sess_mp);
	if (enc_sess == NULL)
		rte_exit(EXIT_FAILURE, "session create: %s\n", rte_strerror(rte_errno));

	/* 6. the packet: 64 bytes of data plus room for the digest */
	struct rte_mbuf *m = rte_pktmbuf_alloc(mbuf_mp);
	if (m == NULL)
		rte_exit(EXIT_FAILURE, "mbuf alloc failed\n");
	uint8_t *data = (uint8_t *)rte_pktmbuf_append(m, DATA_LEN + DIGEST_LEN);
	if (data == NULL)
		rte_exit(EXIT_FAILURE, "mbuf append failed\n");
	memcpy(data, plaintext, DATA_LEN);
	memset(data + DATA_LEN, 0, DIGEST_LEN);
	printf("plaintext:  \"%.*s\"\n", DATA_LEN, plaintext);

	/* 7. the op: everything that changes per packet */
	struct rte_crypto_op *op = rte_crypto_op_alloc(op_mp, RTE_CRYPTO_OP_TYPE_SYMMETRIC);
	if (op == NULL)
		rte_exit(EXIT_FAILURE, "op alloc failed\n");
	memcpy(rte_crypto_op_ctod_offset(op, uint8_t *, IV_OFFSET), iv, 16);
	rte_crypto_op_attach_sym_session(op, enc_sess);
	op->sym->m_src = m;
	op->sym->cipher.data.offset = 0;
	op->sym->cipher.data.length = DATA_LEN;
	op->sym->auth.data.offset = 0;		/* MAC covers the ciphertext */
	op->sym->auth.data.length = DATA_LEN;
	op->sym->auth.digest.data = data + DATA_LEN;
	op->sym->auth.digest.phys_addr = rte_pktmbuf_iova_offset(m, DATA_LEN);

	printf("[encrypt-then-MAC, in place]\n");
	op = run_one(dev, op);
	hex("  ciphertext: ", data, DATA_LEN);
	hex("  hmac-sha1:  ", data + DATA_LEN, DIGEST_LEN);
	hex("  HMAC-SHA1-96, the 12 bytes ESP sends: ", data + DATA_LEN, 12);
	rte_crypto_op_free(op);

	/* 8. inbound session: AUTH verify first, then decrypt */
	struct rte_crypto_sym_xform dec_auth = enc_auth, dec_cipher = enc_cipher;
	dec_auth.next = &dec_cipher;
	dec_auth.auth.op = RTE_CRYPTO_AUTH_OP_VERIFY;
	dec_cipher.next = NULL;
	dec_cipher.cipher.op = RTE_CRYPTO_CIPHER_OP_DECRYPT;
	void *dec_sess = rte_cryptodev_sym_session_create(dev, &dec_auth, sess_mp);
	if (dec_sess == NULL)
		rte_exit(EXIT_FAILURE, "session create: %s\n", rte_strerror(rte_errno));

	for (int tamper = 0; tamper <= 1; tamper++) {
		/* out-of-place: plaintext goes to a fresh mbuf, m_src is untouched */
		struct rte_mbuf *dst = rte_pktmbuf_alloc(mbuf_mp);
		if (dst == NULL)
			rte_exit(EXIT_FAILURE, "mbuf alloc failed\n");
		uint8_t *out = (uint8_t *)rte_pktmbuf_append(dst, DATA_LEN);
		if (out == NULL)
			rte_exit(EXIT_FAILURE, "mbuf append failed\n");
		memset(out, 0, DATA_LEN);
		if (tamper)
			data[5] ^= 0x01;	/* one flipped bit "on the wire" */

		op = rte_crypto_op_alloc(op_mp, RTE_CRYPTO_OP_TYPE_SYMMETRIC);
		if (op == NULL)
			rte_exit(EXIT_FAILURE, "op alloc failed\n");
		memcpy(rte_crypto_op_ctod_offset(op, uint8_t *, IV_OFFSET), iv, 16);
		rte_crypto_op_attach_sym_session(op, dec_sess);
		op->sym->m_src = m;
		op->sym->m_dst = dst;
		op->sym->cipher.data.offset = 0;
		op->sym->cipher.data.length = DATA_LEN;
		op->sym->auth.data.offset = 0;
		op->sym->auth.data.length = DATA_LEN;
		/* for VERIFY the digest pointer is where the received ICV is */
		op->sym->auth.digest.data = data + DATA_LEN;
		op->sym->auth.digest.phys_addr = rte_pktmbuf_iova_offset(m, DATA_LEN);

		printf("[verify-then-decrypt, out of place%s]\n",
		       tamper ? ", ciphertext byte 5 flipped" : "");
		op = run_one(dev, op);
		if (op->status == RTE_CRYPTO_OP_STATUS_SUCCESS)
			printf("  m_dst:      \"%.*s\"\n", DATA_LEN, out);
		else
			printf("  -> drop the packet: never trust the m_dst bytes of a failed op\n");
		rte_crypto_op_free(op);
		rte_pktmbuf_free(dst);
	}

	struct rte_cryptodev_stats st;
	rte_cryptodev_stats_get(dev, &st);
	printf("stats: enqueued=%" PRIu64 " dequeued=%" PRIu64 " enq_err=%" PRIu64
	       " deq_err=%" PRIu64 "; enq callback counted %" PRIu64 " ops\n",
	       st.enqueued_count, st.dequeued_count, st.enqueue_err_count,
	       st.dequeue_err_count, ops_seen_by_callback);

	/* teardown: sessions before the device, stop before close */
	rte_pktmbuf_free(m);
	rte_cryptodev_sym_session_free(dev, enc_sess);
	rte_cryptodev_sym_session_free(dev, dec_sess);
	if (enq_cb != NULL && rte_cryptodev_remove_enq_callback(dev, 0, enq_cb) < 0)
		printf("enq callback remove failed\n");
	rte_cryptodev_stop(dev);
	rte_cryptodev_close(dev);
	rte_eal_cleanup();
	return 0;
}
