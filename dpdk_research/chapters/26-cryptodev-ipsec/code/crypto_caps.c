/* SPDX-License-Identifier: BSD-3-Clause
 *
 * crypto_caps.c - Chapter 26, example 1.
 *
 * Discover every crypto device, decode its feature flags and walk its
 * capability array: symmetric algorithms with key / IV / digest ranges, then
 * the asymmetric transforms. For RSA it prints the 26.11
 * struct rte_crypto_rsa_capa (modulus range, padding types, MGF1 hashes,
 * pss_explicit_salt), so the limits of the device are data you read, not
 * folklore. It ends with three "ask the device" checks whose answer is NO
 * on this machine, and prints the real error each time:
 *   - an EdDSA session on crypto_openssl built against OpenSSL 3.0 (ENOTSUP),
 *   - rte_cryptodev_get_sec_ctx() (no rte_security support: NULL),
 *   - the CPU-crypto and raw data-path feature flags.
 *
 * Run:
 *   ./crypto_caps -l 0 --no-pci --no-huge -m 128 --file-prefix=ch26-caps \
 *       --vdev=crypto_null0 --vdev=crypto_openssl0
 */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <errno.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_cryptodev.h>
#include <rte_crypto_asym.h>

/* Symmetric sizes: "16..32 step 8", "16", or "0 (none)" for a {0,0} range
 * (for example an IV size of 0 means "no IV"). */
static const char *
range(const struct rte_crypto_param_range *r, char *buf, size_t len)
{
	if (r->min == 0 && r->max == 0)
		snprintf(buf, len, "0 (none)");
	else if (r->min == r->max)
		snprintf(buf, len, "%u", r->min);
	else
		snprintf(buf, len, "%u..%u step %u", r->min, r->max, r->increment);
	return buf;
}

/* Asymmetric modulus lengths: here 0 means "no limit" (see the PMD
 * capability tables: "value 0 symbolizes no limit"), per field. */
static const char *
asym_range(const struct rte_crypto_param_range *r, char *buf, size_t len)
{
	char lo[16], hi[16];

	if (r->min == 0 && r->max == 0) {
		snprintf(buf, len, "no limit");
		return buf;
	}
	if (r->min == 0)
		snprintf(lo, sizeof(lo), "no min");
	else
		snprintf(lo, sizeof(lo), "%u", r->min);
	if (r->max == 0)
		snprintf(hi, sizeof(hi), "no max");
	else
		snprintf(hi, sizeof(hi), "%u", r->max);
	snprintf(buf, len, "%s..%s step %u bytes", lo, hi, r->increment);
	return buf;
}

static void
print_feature_flags(uint64_t ff)
{
	printf("  feature flags 0x%" PRIx64 ":\n   ", ff);
	int col = 3;
	for (int b = 0; b < 64; b++) {
		uint64_t f = 1ULL << b;
		if (!(ff & f))
			continue;
		/* rte_cryptodev_get_feature_name() turns one bit into a name */
		const char *n = rte_cryptodev_get_feature_name(f);
		if (col + strlen(n) + 1 > 78) {
			printf("\n   ");
			col = 3;
		}
		col += printf(" %s", n);
	}
	printf("\n");
}

static void
print_sym_cap(const struct rte_cryptodev_symmetric_capability *s)
{
	char a[48], b[48], c[48], d[48];

	switch (s->xform_type) {
	case RTE_CRYPTO_SYM_XFORM_CIPHER:
		printf("    cipher %-16s key %-15s iv %s\n",
		       rte_cryptodev_get_cipher_algo_string(s->cipher.algo),
		       range(&s->cipher.key_size, a, sizeof(a)),
		       range(&s->cipher.iv_size, b, sizeof(b)));
		break;
	case RTE_CRYPTO_SYM_XFORM_AUTH:
		printf("    auth   %-16s key %-15s digest %-14s iv %s\n",
		       rte_cryptodev_get_auth_algo_string(s->auth.algo),
		       range(&s->auth.key_size, a, sizeof(a)),
		       range(&s->auth.digest_size, b, sizeof(b)),
		       range(&s->auth.iv_size, c, sizeof(c)));
		break;
	case RTE_CRYPTO_SYM_XFORM_AEAD:
		printf("    aead   %-16s key %-15s digest %-14s aad %s iv %s\n",
		       rte_cryptodev_get_aead_algo_string(s->aead.algo),
		       range(&s->aead.key_size, a, sizeof(a)),
		       range(&s->aead.digest_size, b, sizeof(b)),
		       range(&s->aead.aad_size, c, sizeof(c)),
		       range(&s->aead.iv_size, d, sizeof(d)));
		break;
	default:
		printf("    (xform type %d)\n", s->xform_type);
	}
}

static const char *rsa_pad_names[] = { "NONE", "PKCS1_5", "OAEP", "PSS" };

static void
print_asym_cap(const struct rte_cryptodev_asymmetric_xform_capability *x)
{
	char a[64];
	const char *name = rte_cryptodev_asym_get_xform_string(x->xform_type);

	printf("    asym   %-8s op_types 0x%02x", name ? name : "?", x->op_types);
	switch (x->xform_type) {
	case RTE_CRYPTO_ASYM_XFORM_MODEX:
	case RTE_CRYPTO_ASYM_XFORM_MODINV:
	case RTE_CRYPTO_ASYM_XFORM_DH:
	case RTE_CRYPTO_ASYM_XFORM_DSA:
		/* the union member for "modulus based" transforms */
		printf("  modlen %s\n", asym_range(&x->modlen, a, sizeof(a)));
		break;
	case RTE_CRYPTO_ASYM_XFORM_RSA: {
		/* 26.11: RSA has its own capability struct in the same union */
		const struct rte_crypto_rsa_capa *r = &x->rsa_capa;
		printf("\n      rsa_capa.modlen            min %u max %u inc %u (bytes; 0 = no limit)\n",
		       r->modlen.min, r->modlen.max, r->modlen.increment);
		printf("      rsa_capa.pad_types         0x%02x =", r->pad_types);
		for (unsigned i = 0; i < RTE_DIM(rsa_pad_names); i++)
			if (r->pad_types & (1u << i))
				printf(" %s", rsa_pad_names[i]);
		printf("\n      rsa_capa.mgf1_hash_algos   0x%" PRIx64 " =", r->mgf1_hash_algos);
		for (int i = 0; i < 64; i++)
			if (r->mgf1_hash_algos & (1ULL << i))
				printf(" %s", rte_cryptodev_get_auth_algo_string(i));
		printf("\n      rsa_capa.pss_explicit_salt %s\n",
		       r->pss_explicit_salt ? "true (app may pass the salt)"
					    : "false (PMD always generates the salt)");
		break;
	}
	case RTE_CRYPTO_ASYM_XFORM_EDDSA:
		printf("  hash_algos 0x%" PRIx64 "\n", x->hash_algos);
		break;
	default:
		printf("\n");
	}
}

/* Ask for an EdDSA session: listed in the capabilities, but on
 * OpenSSL < 3.3 the PMD refuses it at session-create time. */
static void
try_eddsa(uint8_t dev)
{
	static uint8_t pkey[32] = { 1 };
	struct rte_crypto_asym_xform x;
	void *sess = NULL;
	struct rte_mempool *mp;
	int ret;

	mp = rte_cryptodev_asym_session_pool_create("ch26_asess", 4, 0, 0,
						    rte_socket_id());
	if (mp == NULL) {
		printf("  asym session pool: %s\n", rte_strerror(rte_errno));
		return;
	}
	memset(&x, 0, sizeof(x));	/* always zero a transform first */
	x.xform_type = RTE_CRYPTO_ASYM_XFORM_EDDSA;
	x.ec.curve_id = RTE_CRYPTO_EC_GROUP_ED25519;
	x.ec.pkey.data = pkey;
	x.ec.pkey.length = sizeof(pkey);

	ret = rte_cryptodev_asym_session_create(dev, &x, mp, &sess);
	printf("  EdDSA (Ed25519) session create -> %d (%s)\n", ret,
	       ret < 0 ? rte_strerror(-ret) : "ok");
	if (ret == 0)
		rte_cryptodev_asym_session_free(dev, sess);
	rte_mempool_free(mp);
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	uint8_t nb = rte_cryptodev_count();
	printf("%u crypto device(s)\n", nb);

	for (uint8_t dev = 0; dev < nb; dev++) {
		struct rte_cryptodev_info info;
		unsigned nsym = 0, nasym = 0;

		rte_cryptodev_info_get(dev, &info);
		printf("\n== dev %u: %s  driver=%s  max_qp=%u  sym.max_nb_sessions=%u\n",
		       dev, rte_cryptodev_name_get(dev), info.driver_name,
		       info.max_nb_queue_pairs, info.sym.max_nb_sessions);
		print_feature_flags(info.feature_flags);

		/* The capability array ends with an entry whose op is UNDEFINED
		 * (RTE_CRYPTODEV_END_OF_CAPABILITIES_LIST). */
		printf("  capabilities:\n");
		for (const struct rte_cryptodev_capabilities *c = info.capabilities;
		     c->op != RTE_CRYPTO_OP_TYPE_UNDEFINED; c++) {
			if (c->op == RTE_CRYPTO_OP_TYPE_SYMMETRIC) {
				print_sym_cap(&c->sym);
				nsym++;
			} else if (c->op == RTE_CRYPTO_OP_TYPE_ASYMMETRIC) {
				print_asym_cap(&c->asym.xform_capa);
				nasym++;
			}
		}
		printf("  -> %u symmetric, %u asymmetric entries\n", nsym, nasym);

		/* Targeted query: "can you do AES-CBC with a 16-byte key and
		 * 16-byte IV?" This is what an app does before creating a session. */
		struct rte_cryptodev_sym_capability_idx idx = {
			.type = RTE_CRYPTO_SYM_XFORM_CIPHER,
			.algo.cipher = RTE_CRYPTO_CIPHER_AES_CBC,
		};
		const struct rte_cryptodev_symmetric_capability *cap =
			rte_cryptodev_sym_capability_get(dev, &idx);
		printf("  query AES-CBC key 16 iv 16: %s",
		       cap == NULL ? "algorithm not offered\n" : "");
		if (cap != NULL) {
			printf("key16/iv16 %s, key 20 %s\n",
			       rte_cryptodev_sym_capability_check_cipher(cap, 16, 16) == 0 ? "OK" : "rejected",
			       rte_cryptodev_sym_capability_check_cipher(cap, 20, 16) == 0 ? "OK" : "rejected");
		}

		/* Optional features: ask, do not assume. */
		printf("  rte_security context: %s\n",
		       rte_cryptodev_get_sec_ctx(dev) ? "yes" : "NULL (no protocol offload)");
		printf("  SYM_CPU_CRYPTO: %s   SYM_RAW_DP: %s\n",
		       (info.feature_flags & RTE_CRYPTODEV_FF_SYM_CPU_CRYPTO) ? "yes" : "no",
		       (info.feature_flags & RTE_CRYPTODEV_FF_SYM_RAW_DP) ? "yes" : "no");
		if (info.feature_flags & RTE_CRYPTODEV_FF_ASYMMETRIC_CRYPTO)
			try_eddsa(dev);
	}

	rte_eal_cleanup();
	return 0;
}
