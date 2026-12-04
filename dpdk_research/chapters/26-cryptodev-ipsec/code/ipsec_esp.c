/* SPDX-License-Identifier: BSD-3-Clause
 *
 * ipsec_esp.c - Chapter 26, example 7.
 *
 * lib/ipsec end to end, in "lookaside none" mode (the library builds the ESP
 * headers, a plain cryptodev does the AES-GCM): one IPv4/UDP packet goes
 * through an outbound ESP tunnel SA, is printed byte by byte, then comes back
 * through the matching inbound SA. Finally the same ESP packet is replayed
 * and the inbound SA's anti-replay window rejects it.
 *
 * The per-burst recipe is the one ipsec-secgw uses:
 *   rte_ipsec_pkt_crypto_prepare(ss, mb, cop, n)  build ESP, fill crypto ops
 *   rte_cryptodev_enqueue_burst / dequeue_burst  the lookaside device works
 *   rte_ipsec_pkt_crypto_group(cop, mb, grp, n)   sort results by session
 *   rte_ipsec_pkt_process(grp.id.ptr, grp.m, cnt) finish: trailer, checks
 *
 * Run:
 *   ./ipsec_esp -l 0 --no-pci --no-huge -m 128 --file-prefix=ch26-esp \
 *       --vdev=crypto_openssl0
 */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <netinet/in.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_malloc.h>
#include <rte_mbuf.h>
#include <rte_ip4.h>
#include <rte_udp.h>
#include <rte_esp.h>
#include <rte_cryptodev.h>
#include <rte_ipsec.h>

#define IV_OFFSET (sizeof(struct rte_crypto_op) + sizeof(struct rte_crypto_sym_op))
#define SPI_VAL   0x1000
#define NB_PKT    3

static uint8_t gcm_key[16] = "ch26-gcm-key-16B";

static struct rte_mempool *mbuf_mp, *op_mp, *sess_mp;
static uint8_t cdev;

/* Outer IPv4 header template, copied in front of every outbound packet.
 * lib/ipsec fills total_length and packet_id; the checksum is left to the
 * application (or the NIC's Tx checksum offload). */
static struct rte_ipv4_hdr outer = {
	.version_ihl = RTE_IPV4_VHL_DEF,
	.time_to_live = 64,
	.next_proto_id = IPPROTO_ESP,
};

/* Create SA + crypto session + rte_ipsec_session for one direction. */
static int
make_sa(struct rte_ipsec_session *ss, int inbound)
{
	static struct rte_crypto_sym_xform xfs[2];	/* one per direction */
	struct rte_crypto_sym_xform *xf = &xfs[inbound];
	struct rte_ipsec_sa_prm prm;
	int sz, rc;

	memset(xf, 0, sizeof(*xf));
	xf->type = RTE_CRYPTO_SYM_XFORM_AEAD;
	xf->aead.op = inbound ? RTE_CRYPTO_AEAD_OP_DECRYPT : RTE_CRYPTO_AEAD_OP_ENCRYPT;
	xf->aead.algo = RTE_CRYPTO_AEAD_AES_GCM;
	xf->aead.key.data = gcm_key;
	xf->aead.key.length = sizeof(gcm_key);
	xf->aead.iv.offset = IV_OFFSET;	/* lib/ipsec writes salt|IV here */
	xf->aead.iv.length = 12;
	xf->aead.digest_length = 16;	/* ICV */
	xf->aead.aad_length = 8;	/* AAD = SPI + sequence number */

	memset(&prm, 0, sizeof(prm));
	prm.ipsec_xform.spi = SPI_VAL;
	prm.ipsec_xform.salt = 0xc0ffee26;
	prm.ipsec_xform.direction = inbound ? RTE_SECURITY_IPSEC_SA_DIR_INGRESS
					    : RTE_SECURITY_IPSEC_SA_DIR_EGRESS;
	prm.ipsec_xform.proto = RTE_SECURITY_IPSEC_SA_PROTO_ESP;
	prm.ipsec_xform.mode = RTE_SECURITY_IPSEC_SA_MODE_TUNNEL;
	prm.ipsec_xform.tunnel.type = RTE_SECURITY_IPSEC_TUNNEL_IPV4;
	prm.ipsec_xform.replay_win_sz = inbound ? 64 : 0;
	prm.crypto_xform = xf;
	prm.tun.hdr_len = sizeof(outer);
	prm.tun.hdr_l3_off = 0;			/* no L2 header in this demo */
	prm.tun.next_proto = IPPROTO_IPIP;	/* inner packet is IPv4 */
	prm.tun.hdr = &outer;

	sz = rte_ipsec_sa_size(&prm);		/* depends on the replay window */
	if (sz < 0)
		return sz;
	ss->sa = rte_zmalloc("ch26_sa", sz, RTE_CACHE_LINE_SIZE);
	if (ss->sa == NULL)
		return -ENOMEM;
	rc = rte_ipsec_sa_init(ss->sa, &prm, sz);
	if (rc < 0)
		return rc;
	printf("%s SA: spi 0x%x, sa_size %d bytes, sa_type 0x%" PRIx64 "\n",
	       inbound ? "inbound " : "outbound", SPI_VAL, sz, rte_ipsec_sa_type(ss->sa));

	ss->type = RTE_SECURITY_ACTION_TYPE_NONE;	/* lookaside, no protocol offload */
	ss->crypto.dev_id = cdev;
	ss->crypto.ses = rte_cryptodev_sym_session_create(cdev, xf, sess_mp);
	if (ss->crypto.ses == NULL)
		return -rte_errno;
	/* selects the prepare/process functions for this SA type */
	return rte_ipsec_session_prepare(ss);
}

/* One full lookaside round trip for a burst. Returns packets that survived;
 * they are at the front of mb[] (this demo uses one SA per burst, so there
 * is one group). Packets that were rejected are freed here. */
static uint16_t
ipsec_burst(struct rte_ipsec_session *ss, struct rte_mbuf *mb[], uint16_t n)
{
	struct rte_crypto_op *cop[NB_PKT], *done[NB_PKT];
	struct rte_ipsec_group grp[NB_PKT];
	uint16_t k, d = 0, ok = 0;

	if (rte_crypto_op_bulk_alloc(op_mp, RTE_CRYPTO_OP_TYPE_SYMMETRIC, cop, n) == 0)
		return 0;
	k = rte_ipsec_pkt_crypto_prepare(ss, mb, cop, n);
	if (k != n) {
		/* the failed mbufs were moved behind the good ones */
		printf("  crypto_prepare accepted %u of %u (rte_errno %d: %s)\n",
		       k, n, rte_errno, rte_strerror(rte_errno));
		for (uint16_t i = k; i < n; i++) {
			rte_pktmbuf_free(mb[i]);
			rte_crypto_op_free(cop[i]);
		}
	}
	if (k == 0)
		return 0;
	if (rte_cryptodev_enqueue_burst(cdev, 0, cop, k) != k)
		rte_exit(EXIT_FAILURE, "enqueue\n");
	while (d < k)
		d += rte_cryptodev_dequeue_burst(cdev, 0, done + d, k - d);

	/* completions may mix SAs; group them, then finish per group */
	uint16_t ng = rte_ipsec_pkt_crypto_group((const struct rte_crypto_op **)done,
						 mb, grp, d);
	for (uint16_t g = 0; g < ng; g++) {
		struct rte_ipsec_session *gs = grp[g].id.ptr;
		uint16_t good = rte_ipsec_pkt_process(gs, grp[g].m, grp[g].cnt);
		/* rejected packets (bad ICV, replay, ...) were moved behind the
		 * good ones: they are ours to free */
		for (uint16_t i = good; i < grp[g].cnt; i++)
			rte_pktmbuf_free(grp[g].m[i]);
		ok += good;
	}
	for (uint16_t i = 0; i < d; i++)
		rte_crypto_op_free(done[i]);
	return ok;
}

static void
dump_esp(struct rte_mbuf *m)
{
	const uint8_t *p = rte_pktmbuf_mtod(m, const uint8_t *);
	uint32_t len = rte_pktmbuf_pkt_len(m);
	const struct rte_esp_hdr *esp = (const void *)(p + 20);
	uint32_t trailer = len - 16 - 2;	/* pad_len, next_hdr before ICV */

	printf("  ESP packet, %u bytes:\n", len);
	printf("    outer IPv4   [0..19]   ");
	for (int i = 0; i < 20; i++) printf("%02x", p[i]);
	printf("\n    SPI          [20..23]  0x%08x\n", rte_be_to_cpu_32(esp->spi));
	printf("    seq          [24..27]  %u\n", rte_be_to_cpu_32(esp->seq));
	printf("    IV           [28..35]  ");
	for (int i = 28; i < 36; i++) printf("%02x", p[i]);
	printf("\n    ciphertext   [36..%u] %u bytes (inner packet + padding + trailer)\n",
	       len - 17, len - 16 - 36);
	printf("    ICV          [%u..%u] ", len - 16, len - 1);
	for (uint32_t i = len - 16; i < len; i++) printf("%02x", p[i]);
	printf("\n    (pad_len and next_header sit encrypted at [%u..%u])\n",
	       trailer, trailer + 1);
	printf("    hex:");
	for (uint32_t i = 0; i < len; i++) printf("%s%02x", (i % 32) ? "" : "\n      ", p[i]);
	printf("\n");
}

int
main(int argc, char **argv)
{
	struct rte_ipsec_session out_ss, in_ss;
	struct rte_mbuf *mb[NB_PKT];
	int rc;

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	rc = rte_cryptodev_get_dev_id("crypto_openssl0");
	if (rc < 0)
		rte_exit(EXIT_FAILURE, "add --vdev=crypto_openssl0\n");
	cdev = rc;

	struct rte_cryptodev_config conf = { .socket_id = rte_socket_id(), .nb_queue_pairs = 1 };
	struct rte_cryptodev_qp_conf qc = { .nb_descriptors = 128 };
	if (rte_cryptodev_configure(cdev, &conf) < 0)
		rte_exit(EXIT_FAILURE, "cryptodev configure\n");
	sess_mp = rte_cryptodev_sym_session_pool_create("ch26_esess", 8,
			rte_cryptodev_sym_get_private_session_size(cdev), 0, 0, rte_socket_id());
	if (sess_mp == NULL)
		rte_exit(EXIT_FAILURE, "session pool: %s\n", rte_strerror(rte_errno));
	qc.mp_session = sess_mp;
	if (rte_cryptodev_queue_pair_setup(cdev, 0, &qc, rte_socket_id()) < 0)
		rte_exit(EXIT_FAILURE, "qp setup\n");
	if (rte_cryptodev_start(cdev) < 0)
		rte_exit(EXIT_FAILURE, "cryptodev start\n");
	mbuf_mp = rte_pktmbuf_pool_create("ch26_embuf", 64, 0, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	/* 32 bytes of private room: lib/ipsec stores the GCM nonce there */
	op_mp = rte_crypto_op_pool_create("ch26_eop", RTE_CRYPTO_OP_TYPE_SYMMETRIC,
			64, 0, 32, rte_socket_id());
	if (mbuf_mp == NULL || op_mp == NULL)
		rte_exit(EXIT_FAILURE, "pool create: %s\n", rte_strerror(rte_errno));

	outer.src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 26, 9, 1));	/* gateway A */
	outer.dst_addr = rte_cpu_to_be_32(RTE_IPV4(10, 26, 9, 2));	/* gateway B */
	if ((rc = make_sa(&out_ss, 0)) < 0 || (rc = make_sa(&in_ss, 1)) < 0)
		rte_exit(EXIT_FAILURE, "SA setup: %s\n", rte_strerror(-rc));

	/* Build NB_PKT inner packets: IPv4/UDP 10.26.1.10 -> 10.26.2.20, 32 B payload. */
	for (int i = 0; i < NB_PKT; i++) {
		mb[i] = rte_pktmbuf_alloc(mbuf_mp);
		if (mb[i] == NULL || rte_pktmbuf_append(mb[i], 60) == NULL)
			rte_exit(EXIT_FAILURE, "mbuf\n");
		struct rte_ipv4_hdr *ip = rte_pktmbuf_mtod(mb[i], struct rte_ipv4_hdr *);
		struct rte_udp_hdr *udp = (struct rte_udp_hdr *)(ip + 1);
		memset(ip, 0, 60);
		ip->version_ihl = RTE_IPV4_VHL_DEF;
		ip->total_length = rte_cpu_to_be_16(60);
		ip->time_to_live = 64;
		ip->next_proto_id = IPPROTO_UDP;
		ip->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 26, 1, 10));
		ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(10, 26, 2, 20));
		ip->hdr_checksum = rte_ipv4_cksum(ip);
		udp->src_port = rte_cpu_to_be_16(5000);
		udp->dst_port = rte_cpu_to_be_16(6000);
		udp->dgram_len = rte_cpu_to_be_16(40);
		snprintf((char *)(udp + 1), 32, "secret payload number %d", i);
		mb[i]->l2_len = 0;			/* lib/ipsec reads these */
		mb[i]->l3_len = sizeof(*ip);
	}
	uint8_t inner_copy[60];
	memcpy(inner_copy, rte_pktmbuf_mtod(mb[0], void *), 60);
	printf("\ninner packet 0: 60 bytes IPv4/UDP, payload \"%s\"\n",
	       (char *)inner_copy + 28);
	printf("    hex: ");
	for (int i = 0; i < 60; i++)
		printf("%02x", inner_copy[i]);
	printf("\n");

	/* ---------------- outbound ---------------- */
	uint16_t n = ipsec_burst(&out_ss, mb, NB_PKT);
	printf("\n[outbound] %u of %u packets encapsulated\n", n, NB_PKT);
	for (int i = 0; i < n; i++) {
		struct rte_ipv4_hdr *oh = rte_pktmbuf_mtod(mb[i], struct rte_ipv4_hdr *);
		oh->hdr_checksum = 0;
		oh->hdr_checksum = rte_ipv4_cksum(oh);	/* lib/ipsec leaves it to us */
		const struct rte_esp_hdr *e = (const void *)(oh + 1);
		printf("  pkt %d: %u -> %u bytes, seq %u\n", i, 60,
		       rte_pktmbuf_pkt_len(mb[i]), rte_be_to_cpu_32(e->seq));
	}
	dump_esp(mb[0]);

	/* keep a copy of ESP packet 0 for the replay test */
	struct rte_mbuf *replay = rte_pktmbuf_copy(mb[0], mbuf_mp, 0, UINT32_MAX);
	if (replay == NULL)
		rte_exit(EXIT_FAILURE, "mbuf copy\n");
	replay->l2_len = 0;
	replay->l3_len = 20;

	/* ---------------- inbound ---------------- */
	for (int i = 0; i < n; i++) {
		mb[i]->l2_len = 0;		/* outer header lengths, for lib/ipsec */
		mb[i]->l3_len = 20;
	}
	uint16_t back = ipsec_burst(&in_ss, mb, n);
	printf("\n[inbound] %u of %u packets decapsulated and verified\n", back, n);
	if (back > 0) {
		printf("  pkt 0: %u bytes, identical to the original inner packet: %s\n",
		       rte_pktmbuf_pkt_len(mb[0]),
		       (rte_pktmbuf_pkt_len(mb[0]) == 60 &&
			memcmp(rte_pktmbuf_mtod(mb[0], void *), inner_copy, 60) == 0) ? "yes" : "NO");
		printf("  payload: \"%s\"\n", rte_pktmbuf_mtod_offset(mb[0], char *, 28));
	}
	for (int i = 0; i < back; i++)	/* the rejected ones were freed in ipsec_burst */
		rte_pktmbuf_free(mb[i]);

	/* ---------------- replay ---------------- */
	printf("\n[replay] the captured ESP packet with seq 1 is sent again\n");
	struct rte_mbuf *r[1] = { replay };
	back = ipsec_burst(&in_ss, r, 1);
	printf("  -> %u packet(s) accepted\n", back);
	if (back)		/* if rejected, ipsec_burst already freed it */
		rte_pktmbuf_free(r[0]);

	rte_cryptodev_sym_session_free(cdev, out_ss.crypto.ses);
	rte_cryptodev_sym_session_free(cdev, in_ss.crypto.ses);
	rte_ipsec_sa_fini(out_ss.sa);
	rte_ipsec_sa_fini(in_ss.sa);
	rte_free(out_ss.sa);
	rte_free(in_ss.sa);
	rte_cryptodev_stop(cdev);
	rte_cryptodev_close(cdev);
	rte_eal_cleanup();
	return 0;
}
