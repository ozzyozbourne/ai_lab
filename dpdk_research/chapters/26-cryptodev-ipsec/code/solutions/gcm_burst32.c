/* SPDX-License-Identifier: BSD-3-Clause
 *
 * solutions/gcm_burst32.c - Chapter 26, exercise 2 (medium).
 *
 * Process 1000 AES-128-GCM packets in bursts of 32 through a queue pair with
 * only 64 descriptors, and handle partial enqueue correctly:
 *   - keep the refused tail of a burst and retry it (never drop, never
 *     re-allocate it),
 *   - dequeue on every loop iteration so the queue pair drains (only 16 per
 *     iteration here, slower than we fill, so the queue pair does fill up),
 *   - count in-flight ops and never offer more than the free room
 *     (nb_descriptors - 1 - inflight): on crypto_openssl an op that is refused
 *     because the completion ring is full has ALREADY been processed in place
 *     (see aes_gcm.c step 4), so "enqueue and see" corrupts that packet.
 * Every packet is then decrypted on a second session and checked.
 *
 * Run:
 *   ./gcm_burst32 -l 0 --no-pci --no-huge -m 128 --file-prefix=ch26-b32 \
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
#define NB_DESC   64
#define BURST     32
#define TOTAL     1000
#define LEN       256
#define DEQ_MAX   16	/* drain slower than we fill, so the qp really fills up */

static uint8_t key[16] = "gcm-burst32-key!";
static uint8_t aad[16];
static struct rte_mempool *mbuf_mp, *op_mp;

/* Push TOTAL ops of one session through qp 0; returns ops that came back SUCCESS. */
static unsigned
run_all(uint8_t dev, void *sess, struct rte_mbuf **pkts, unsigned *throttled,
	unsigned *refused)
{
	struct rte_crypto_op *pend[BURST];
	unsigned npend = 0, next = 0, done = 0, good = 0, inflight = 0;

	while (done < TOTAL) {
		/* refill the pending burst from fresh packets */
		while (npend < BURST && next < TOTAL) {
			struct rte_crypto_op *op = rte_crypto_op_alloc(op_mp,
					RTE_CRYPTO_OP_TYPE_SYMMETRIC);
			uint8_t *iv = rte_crypto_op_ctod_offset(op, uint8_t *, IV_OFFSET);
			struct rte_mbuf *m = pkts[next];
			uint8_t nonce[12] = { 0 };
			memcpy(nonce, &next, sizeof(next));	/* unique nonce per packet */
			memcpy(iv, nonce, sizeof(nonce));
			rte_crypto_op_attach_sym_session(op, sess);
			op->sym->m_src = m;
			op->sym->aead.data.offset = 0;
			op->sym->aead.data.length = LEN;
			op->sym->aead.digest.data = rte_pktmbuf_mtod_offset(m, uint8_t *, LEN);
			op->sym->aead.digest.phys_addr = rte_pktmbuf_iova_offset(m, LEN);
			op->sym->aead.aad.data = aad;
			op->sym->aead.aad.phys_addr = rte_mem_virt2iova(aad);
			pend[npend++] = op;
			next++;
		}
		/* offer only what fits: one ring slot always stays empty */
		unsigned room = NB_DESC - 1 - inflight;
		unsigned offer = RTE_MIN(npend, room);
		if (offer < npend)
			(*throttled)++;		/* we held back: no room */
		if (offer > 0) {
			uint16_t k = rte_cryptodev_enqueue_burst(dev, 0, pend, offer);
			if (k < offer)
				(*refused)++;	/* the PMD refused: should stay 0 */
			inflight += k;
			/* keep the refused tail at the front, in order */
			memmove(pend, pend + k, (npend - k) * sizeof(pend[0]));
			npend -= k;
		}
		/* always drain completions (at most DEQ_MAX per loop) */
		struct rte_crypto_op *out[DEQ_MAX];
		uint16_t d = rte_cryptodev_dequeue_burst(dev, 0, out, DEQ_MAX);
		for (uint16_t i = 0; i < d; i++) {
			good += out[i]->status == RTE_CRYPTO_OP_STATUS_SUCCESS;
			rte_crypto_op_free(out[i]);
		}
		inflight -= d;
		done += d;
	}
	return good;
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	int dev = rte_cryptodev_get_dev_id("crypto_openssl0");
	if (dev < 0)
		rte_exit(EXIT_FAILURE, "add --vdev=crypto_openssl0\n");

	struct rte_cryptodev_config conf = { .socket_id = rte_socket_id(), .nb_queue_pairs = 1 };
	rte_cryptodev_configure(dev, &conf);
	struct rte_mempool *smp = rte_cryptodev_sym_session_pool_create("ch26_b32s", 4,
			rte_cryptodev_sym_get_private_session_size(dev), 0, 0, rte_socket_id());
	struct rte_cryptodev_qp_conf qc = { .nb_descriptors = NB_DESC, .mp_session = smp };
	rte_cryptodev_queue_pair_setup(dev, 0, &qc, rte_socket_id());
	rte_cryptodev_start(dev);
	mbuf_mp = rte_pktmbuf_pool_create("ch26_b32m", TOTAL + 64, 0, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	op_mp = rte_crypto_op_pool_create("ch26_b32o", RTE_CRYPTO_OP_TYPE_SYMMETRIC,
			256, 32, 16, rte_socket_id());
	if (mbuf_mp == NULL || op_mp == NULL)
		rte_exit(EXIT_FAILURE, "pools\n");

	struct rte_crypto_sym_xform x;
	memset(&x, 0, sizeof(x));
	x.type = RTE_CRYPTO_SYM_XFORM_AEAD;
	x.aead.op = RTE_CRYPTO_AEAD_OP_ENCRYPT;
	x.aead.algo = RTE_CRYPTO_AEAD_AES_GCM;
	x.aead.key.data = key;
	x.aead.key.length = 16;
	x.aead.iv.offset = IV_OFFSET;
	x.aead.iv.length = 12;
	x.aead.digest_length = 16;
	x.aead.aad_length = 8;
	void *enc = rte_cryptodev_sym_session_create(dev, &x, smp);
	x.aead.op = RTE_CRYPTO_AEAD_OP_DECRYPT;
	void *dec = rte_cryptodev_sym_session_create(dev, &x, smp);

	static struct rte_mbuf *pkts[TOTAL];
	for (unsigned i = 0; i < TOTAL; i++) {
		pkts[i] = rte_pktmbuf_alloc(mbuf_mp);
		uint8_t *p = (uint8_t *)rte_pktmbuf_append(pkts[i], LEN + 16);
		memset(p, i & 0xff, LEN);
	}

	unsigned thr_e = 0, ref_e = 0, thr_d = 0, ref_d = 0;
	unsigned enc_ok = run_all(dev, enc, pkts, &thr_e, &ref_e);
	unsigned dec_ok = run_all(dev, dec, pkts, &thr_d, &ref_d);
	unsigned intact = 0;
	for (unsigned i = 0; i < TOTAL; i++) {
		uint8_t *p = rte_pktmbuf_mtod(pkts[i], uint8_t *);
		unsigned j = 0;
		while (j < LEN && p[j] == (i & 0xff))
			j++;
		intact += j == LEN;
		rte_pktmbuf_free(pkts[i]);
	}
	printf("qp with %d descriptors, enqueue bursts of %d, dequeue bursts of %d, "
	       "%d packets of %d B\n", NB_DESC, BURST, DEQ_MAX, TOTAL, LEN);
	printf("encrypt: %u SUCCESS; %u times the app held back part of a burst "
	       "(no free slots), %u refusals by the PMD\n", enc_ok, thr_e, ref_e);
	printf("decrypt: %u SUCCESS (tag verified); held back %u times, %u refusals\n",
	       dec_ok, thr_d, ref_d);
	printf("plaintext restored for %u of %u packets\n", intact, TOTAL);

	rte_cryptodev_sym_session_free(dev, enc);
	rte_cryptodev_sym_session_free(dev, dec);
	rte_cryptodev_stop(dev);
	rte_cryptodev_close(dev);
	rte_eal_cleanup();
	return 0;
}
