/* SPDX-License-Identifier: BSD-3-Clause
 *
 * solutions/aes_ctr_inplace.c - Chapter 26, exercise 1 (easy).
 *
 * Check that the device offers AES-CTR with a 16-byte key and 16-byte
 * counter block, then encrypt the UDP payload of a 70-byte IPv4/UDP packet in
 * place: cipher.data.offset skips the 28 bytes of headers, so only the payload
 * changes. CTR needs no padding, so the 42-byte payload is fine as it is.
 * run.sh compares the result with "openssl enc -aes-128-ctr".
 *
 * Run:
 *   ./aes_ctr_inplace -l 0 --no-pci --no-huge -m 128 --file-prefix=ch26-ctr \
 *       --vdev=crypto_openssl0
 */
#include <stdio.h>
#include <string.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_mbuf.h>
#include <rte_cryptodev.h>

#define IV_OFFSET (sizeof(struct rte_crypto_op) + sizeof(struct rte_crypto_sym_op))
#define HDR_LEN   28		/* IPv4 (20) + UDP (8) */
#define PAY_LEN   42

static uint8_t key[16] = "0123456789abcdef";
static uint8_t ctr_block[16] = { 0xf0,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,
				 0xf8,0xf9,0xfa,0xfb,0xfc,0xfd,0xfe,0xff };
static const char payload[PAY_LEN + 1] = "AES-CTR needs no padding: 42 bytes, done..";

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	int dev = rte_cryptodev_get_dev_id("crypto_openssl0");
	if (dev < 0)
		rte_exit(EXIT_FAILURE, "add --vdev=crypto_openssl0\n");

	struct rte_cryptodev_sym_capability_idx idx = {
		.type = RTE_CRYPTO_SYM_XFORM_CIPHER, .algo.cipher = RTE_CRYPTO_CIPHER_AES_CTR };
	const struct rte_cryptodev_symmetric_capability *cap =
		rte_cryptodev_sym_capability_get(dev, &idx);
	int ok = cap != NULL && rte_cryptodev_sym_capability_check_cipher(cap, 16, 16) == 0;
	printf("AES-CTR key 16 iv 16 on %s: %s\n", rte_cryptodev_name_get(dev),
	       ok ? "supported" : "NOT supported");
	if (!ok)
		rte_exit(EXIT_FAILURE, "cannot continue\n");

	struct rte_cryptodev_config conf = { .socket_id = rte_socket_id(), .nb_queue_pairs = 1 };
	struct rte_cryptodev_qp_conf qc = { .nb_descriptors = 64 };
	rte_cryptodev_configure(dev, &conf);
	struct rte_mempool *smp = rte_cryptodev_sym_session_pool_create("ch26_ctrs", 4,
			rte_cryptodev_sym_get_private_session_size(dev), 0, 0, rte_socket_id());
	qc.mp_session = smp;
	rte_cryptodev_queue_pair_setup(dev, 0, &qc, rte_socket_id());
	rte_cryptodev_start(dev);
	struct rte_mempool *mp = rte_pktmbuf_pool_create("ch26_ctrm", 16, 0, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	struct rte_mempool *opmp = rte_crypto_op_pool_create("ch26_ctro",
			RTE_CRYPTO_OP_TYPE_SYMMETRIC, 16, 0, 16, rte_socket_id());

	struct rte_crypto_sym_xform x;
	memset(&x, 0, sizeof(x));
	x.type = RTE_CRYPTO_SYM_XFORM_CIPHER;
	x.cipher.op = RTE_CRYPTO_CIPHER_OP_ENCRYPT;
	x.cipher.algo = RTE_CRYPTO_CIPHER_AES_CTR;
	x.cipher.key.data = key;
	x.cipher.key.length = 16;
	x.cipher.iv.offset = IV_OFFSET;
	x.cipher.iv.length = 16;	/* the full initial counter block */
	void *sess = rte_cryptodev_sym_session_create(dev, &x, smp);
	if (sess == NULL)
		rte_exit(EXIT_FAILURE, "session: %s\n", rte_strerror(rte_errno));

	/* fake headers (0x45 ... ) + payload */
	struct rte_mbuf *m = rte_pktmbuf_alloc(mp);
	static const uint8_t hdr[HDR_LEN] = { 0x45 };
	if (m == NULL || rte_pktmbuf_append(m, HDR_LEN + PAY_LEN) == NULL)
		rte_exit(EXIT_FAILURE, "mbuf\n");
	uint8_t *p = rte_pktmbuf_mtod(m, uint8_t *);
	memcpy(p, hdr, HDR_LEN);
	memcpy(p + HDR_LEN, payload, PAY_LEN);

	struct rte_crypto_op *op = rte_crypto_op_alloc(opmp, RTE_CRYPTO_OP_TYPE_SYMMETRIC), *done;
	memcpy(rte_crypto_op_ctod_offset(op, uint8_t *, IV_OFFSET), ctr_block, 16);
	rte_crypto_op_attach_sym_session(op, sess);
	op->sym->m_src = m;			/* m_dst NULL = in place */
	op->sym->cipher.data.offset = HDR_LEN;	/* headers stay in clear */
	op->sym->cipher.data.length = PAY_LEN;
	rte_cryptodev_enqueue_burst(dev, 0, &op, 1);
	while (rte_cryptodev_dequeue_burst(dev, 0, &done, 1) == 0)
		;
	printf("status=%u, header byte 0 still 0x%02x\n", done->status, p[0]);
	printf("payload ciphertext: ");
	for (int i = 0; i < PAY_LEN; i++)
		printf("%02x", p[HDR_LEN + i]);
	printf("\n");

	rte_crypto_op_free(done);
	rte_pktmbuf_free(m);
	rte_cryptodev_sym_session_free(dev, sess);
	rte_cryptodev_stop(dev);
	rte_cryptodev_close(dev);
	rte_eal_cleanup();
	return 0;
}
