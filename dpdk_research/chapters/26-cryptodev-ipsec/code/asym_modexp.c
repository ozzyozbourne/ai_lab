/* SPDX-License-Identifier: BSD-3-Clause
 *
 * asym_modexp.c - Chapter 26, example 4.
 *
 * Asymmetric cryptodev on crypto_openssl: modular exponentiation (the core of
 * RSA and Diffie-Hellman) and modular inverse. Big numbers are big-endian
 * byte strings in rte_crypto_uint = { data, iova, length }. run.sh checks the
 * printed results with Python's pow().
 *
 * Differences from the symmetric API that bite:
 *   - asym session pool has no element size (the library computes it);
 *   - rte_cryptodev_asym_session_create() returns an int and hands the
 *     session back through a void ** out-parameter;
 *   - ALWAYS use designated initialisers for rte_crypto_uint: {buf, len}
 *     puts len into .iova and leaves .length = 0.
 *
 * Run:
 *   ./asym_modexp -l 0 --no-pci --no-huge -m 128 --file-prefix=ch26-asym \
 *       --vdev=crypto_openssl0
 */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_cryptodev.h>
#include <rte_crypto_asym.h>

/* a 128-bit odd modulus, e = 65537, and a base */
static uint8_t mod[16] = { 0xC3,0x51,0x7F,0x11,0x9A,0x2B,0x44,0xE5,
			   0x01,0x6D,0x8E,0x3F,0x77,0x90,0xAB,0xCD };
static uint8_t expo[3] = { 0x01, 0x00, 0x01 };
static uint8_t base[8] = { 0x12,0x34,0x56,0x78,0x9A,0xBC,0xDE,0xF0 };

static void
hexnum(const char *label, const uint8_t *p, size_t n)
{
	printf("%s0x", label);
	for (size_t i = 0; i < n; i++)
		printf("%02x", p[i]);
	printf(" (%zu bytes)\n", n);
}

/* enqueue one op, poll for it, return it */
static struct rte_crypto_op *
run_one(uint8_t dev, struct rte_crypto_op *op)
{
	struct rte_crypto_op *done;
	if (rte_cryptodev_enqueue_burst(dev, 0, &op, 1) != 1)
		rte_exit(EXIT_FAILURE, "enqueue refused\n");
	while (rte_cryptodev_dequeue_burst(dev, 0, &done, 1) == 0)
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

	struct rte_cryptodev_info info;
	rte_cryptodev_info_get(dev, &info);
	if (!(info.feature_flags & RTE_CRYPTODEV_FF_ASYMMETRIC_CRYPTO))
		rte_exit(EXIT_FAILURE, "device has no asymmetric support\n");

	/* Capability lookup by transform type; modlen 0..0 means "no limit". */
	struct rte_cryptodev_asym_capability_idx idx = { .type = RTE_CRYPTO_ASYM_XFORM_MODEX };
	const struct rte_cryptodev_asymmetric_xform_capability *cap =
		rte_cryptodev_asym_capability_get(dev, &idx);
	if (cap == NULL)
		rte_exit(EXIT_FAILURE, "no MODEX capability\n");
	printf("MODEX capability: modlen min %u max %u (0 = no limit); "
	       "16-byte modulus %s\n", cap->modlen.min, cap->modlen.max,
	       rte_cryptodev_asym_xform_capability_check_modlen(cap, sizeof(mod)) == 0 ?
	       "accepted" : "rejected");

	struct rte_cryptodev_config conf = { .socket_id = rte_socket_id(), .nb_queue_pairs = 1 };
	struct rte_cryptodev_qp_conf qc = { .nb_descriptors = 64 };
	if (rte_cryptodev_configure(dev, &conf) < 0 ||
	    rte_cryptodev_queue_pair_setup(dev, 0, &qc, rte_socket_id()) < 0 ||
	    rte_cryptodev_start(dev) < 0)
		rte_exit(EXIT_FAILURE, "device setup failed\n");

	struct rte_mempool *smp = rte_cryptodev_asym_session_pool_create("ch26_as",
			4, 0, 0, rte_socket_id());
	struct rte_mempool *opmp = rte_crypto_op_pool_create("ch26_aop",
			RTE_CRYPTO_OP_TYPE_ASYMMETRIC, 16, 0, 0, rte_socket_id());
	if (smp == NULL || opmp == NULL)
		rte_exit(EXIT_FAILURE, "pool create failed\n");

	/* ---- modular exponentiation: result = base ^ e mod n ---- */
	struct rte_crypto_asym_xform x;
	memset(&x, 0, sizeof(x));
	x.xform_type = RTE_CRYPTO_ASYM_XFORM_MODEX;
	x.modex.modulus = (rte_crypto_uint){ .data = mod, .length = sizeof(mod) };
	x.modex.exponent = (rte_crypto_uint){ .data = expo, .length = sizeof(expo) };
	void *sess = NULL;
	int ret = rte_cryptodev_asym_session_create(dev, &x, smp, &sess);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "modex session: %s\n", rte_strerror(-ret));

	uint8_t result[sizeof(mod)] = { 0 };
	struct rte_crypto_op *op = rte_crypto_op_alloc(opmp, RTE_CRYPTO_OP_TYPE_ASYMMETRIC);
	if (op == NULL)
		rte_exit(EXIT_FAILURE, "op alloc failed\n");
	rte_crypto_op_attach_asym_session(op, sess);
	op->asym->modex.base = (rte_crypto_uint){ .data = base, .length = sizeof(base) };
	/* result.length is the buffer size going in, the real length coming out */
	op->asym->modex.result = (rte_crypto_uint){ .data = result, .length = sizeof(result) };
	op = run_one(dev, op);
	hexnum("modulus n = ", mod, sizeof(mod));
	hexnum("base b    = ", base, sizeof(base));
	printf("exponent  = 65537\n");
	printf("MODEX status=%u\n", op->status);
	hexnum("b^e mod n = ", op->asym->modex.result.data, op->asym->modex.result.length);
	rte_crypto_op_free(op);
	rte_cryptodev_asym_session_free(dev, sess);

	/* ---- modular inverse: result = b^-1 mod n ---- */
	memset(&x, 0, sizeof(x));
	x.xform_type = RTE_CRYPTO_ASYM_XFORM_MODINV;
	x.modinv.modulus = (rte_crypto_uint){ .data = mod, .length = sizeof(mod) };
	ret = rte_cryptodev_asym_session_create(dev, &x, smp, &sess);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "modinv session: %s\n", rte_strerror(-ret));
	memset(result, 0, sizeof(result));
	op = rte_crypto_op_alloc(opmp, RTE_CRYPTO_OP_TYPE_ASYMMETRIC);
	if (op == NULL)
		rte_exit(EXIT_FAILURE, "op alloc failed\n");
	rte_crypto_op_attach_asym_session(op, sess);
	op->asym->modinv.base = (rte_crypto_uint){ .data = base, .length = sizeof(base) };
	op->asym->modinv.result = (rte_crypto_uint){ .data = result, .length = sizeof(result) };
	op = run_one(dev, op);
	printf("MODINV status=%u\n", op->status);
	hexnum("b^-1 mod n = ", op->asym->modinv.result.data, op->asym->modinv.result.length);
	rte_crypto_op_free(op);
	rte_cryptodev_asym_session_free(dev, sess);

	/* ---- the classic bug, on purpose: positional initialiser ---- */
	memset(&x, 0, sizeof(x));
	x.xform_type = RTE_CRYPTO_ASYM_XFORM_MODEX;
	/* gcc -Wextra flags this line ("missing initializer for field
	 * 'length'"); the pragma only keeps the build log quiet for the demo. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
	x.modex.modulus = (rte_crypto_uint){ mod, sizeof(mod) };	/* WRONG */
#pragma GCC diagnostic pop
	x.modex.exponent = (rte_crypto_uint){ .data = expo, .length = sizeof(expo) };
	printf("positional {mod, 16}: .iova=%" PRIu64 " .length=%zu -> ",
	       (uint64_t)x.modex.modulus.iova, x.modex.modulus.length);
	ret = rte_cryptodev_asym_session_create(dev, &x, smp, &sess);
	printf("session create %d (%s)\n", ret, ret < 0 ? rte_strerror(-ret) : "ok");
	if (ret == 0) {
		memset(result, 0, sizeof(result));
		op = rte_crypto_op_alloc(opmp, RTE_CRYPTO_OP_TYPE_ASYMMETRIC);
		if (op == NULL)
			rte_exit(EXIT_FAILURE, "op alloc failed\n");
		rte_crypto_op_attach_asym_session(op, sess);
		op->asym->modex.base = (rte_crypto_uint){ .data = base, .length = sizeof(base) };
		op->asym->modex.result = (rte_crypto_uint){ .data = result, .length = sizeof(result) };
		op = run_one(dev, op);
		printf("  op status=%u (0=SUCCESS, 4=INVALID_ARGS, 5=ERROR), result length %zu\n",
		       op->status, op->asym->modex.result.length);
		rte_crypto_op_free(op);
		rte_cryptodev_asym_session_free(dev, sess);
	}

	rte_cryptodev_stop(dev);
	rte_cryptodev_close(dev);
	rte_eal_cleanup();
	return 0;
}
