/* SPDX-License-Identifier: BSD-3-Clause
 *
 * Exercise 2 solution: "drop UDP to port 53, except from 10.0.0.0/8".
 * Two rules in one category; the exception gets the HIGHER priority.
 *
 * Run: ./dns_acl -l 0 --no-pci --no-huge -m 64 --file-prefix=ch18-dns
 */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include <rte_errno.h>
#include <rte_eal.h>
#include <rte_acl.h>
#include <rte_ip.h>
#include <rte_udp.h>
#include <rte_byteorder.h>

enum { F_PROTO, F_SRC, F_DST, F_SPORT, F_DPORT, NF };
static const struct rte_acl_field_def defs[NF] = {
	{ RTE_ACL_FIELD_TYPE_BITMASK, 1, F_PROTO, 0, offsetof(struct rte_ipv4_hdr, next_proto_id) },
	{ RTE_ACL_FIELD_TYPE_MASK, 4, F_SRC, 1, offsetof(struct rte_ipv4_hdr, src_addr) },
	{ RTE_ACL_FIELD_TYPE_MASK, 4, F_DST, 2, offsetof(struct rte_ipv4_hdr, dst_addr) },
	{ RTE_ACL_FIELD_TYPE_RANGE, 2, F_SPORT, 3, sizeof(struct rte_ipv4_hdr) },
	{ RTE_ACL_FIELD_TYPE_RANGE, 2, F_DPORT, 3, sizeof(struct rte_ipv4_hdr) + 2 },
};
RTE_ACL_RULE_DEF(rule5, NF);
enum { ALLOW = 1, DROP = 2 };

static struct rule5 dns_rule(int prio, uint32_t res, uint32_t src, uint8_t len)
{
	struct rule5 r;
	memset(&r, 0, sizeof(r));
	r.data = (struct rte_acl_rule_data){ .category_mask = 1, .priority = prio, .userdata = res };
	r.field[F_PROTO].value.u8 = IPPROTO_UDP;  r.field[F_PROTO].mask_range.u8 = 0xff;
	r.field[F_SRC].value.u32 = src;           r.field[F_SRC].mask_range.u32 = len;
	r.field[F_SPORT].mask_range.u16 = 65535;  /* any source port */
	r.field[F_DPORT].value.u16 = 53;          r.field[F_DPORT].mask_range.u16 = 53;
	return r;
}

int main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		return 1;
	struct rule5 rules[] = {
		dns_rule(10, DROP, 0, 0),                          /* any UDP -> :53 */
		dns_rule(20, ALLOW, RTE_IPV4(10, 0, 0, 0), 8),     /* ...unless from 10/8 */
	};
	struct rte_acl_param p = { "dns", SOCKET_ID_ANY, RTE_ACL_RULE_SZ(NF), 8 };
	struct rte_acl_ctx *ctx = rte_acl_create(&p);
	if (ctx == NULL)
		rte_exit(EXIT_FAILURE, "rte_acl_create: %s\n", rte_strerror(rte_errno));
	int ret = rte_acl_add_rules(ctx, (struct rte_acl_rule *)rules, RTE_DIM(rules));
	if (ret != 0)
		rte_exit(EXIT_FAILURE, "rte_acl_add_rules: %s\n", rte_strerror(-ret));
	struct rte_acl_config cfg = { .num_categories = 1, .num_fields = NF };
	memcpy(cfg.defs, defs, sizeof(defs));
	ret = rte_acl_build(ctx, &cfg);
	printf("build: %d\n", ret);
	if (ret != 0)
		rte_exit(EXIT_FAILURE, "rte_acl_build: %s\n", rte_strerror(-ret));

	static const struct { const char *d; uint8_t pr; uint32_t s; uint16_t dp; } t[] = {
		{ "udp 203.0.113.5 -> :53", IPPROTO_UDP, RTE_IPV4(203, 0, 113, 5), 53 },
		{ "udp 10.9.8.7    -> :53", IPPROTO_UDP, RTE_IPV4(10, 9, 8, 7), 53 },
		{ "tcp 203.0.113.5 -> :53", IPPROTO_TCP, RTE_IPV4(203, 0, 113, 5), 53 },
		{ "udp 203.0.113.5 -> :123", IPPROTO_UDP, RTE_IPV4(203, 0, 113, 5), 123 },
	};
	for (unsigned i = 0; i < RTE_DIM(t); i++) {
		struct { struct rte_ipv4_hdr ip; struct rte_udp_hdr u; } pk;
		memset(&pk, 0, sizeof(pk));
		pk.ip.next_proto_id = t[i].pr;
		pk.ip.src_addr = rte_cpu_to_be_32(t[i].s);       /* packet: network order */
		pk.ip.dst_addr = rte_cpu_to_be_32(RTE_IPV4(198, 51, 100, 53));
		pk.u.src_port = rte_cpu_to_be_16(40000);
		pk.u.dst_port = rte_cpu_to_be_16(t[i].dp);
		const uint8_t *d = (const uint8_t *)&pk;
		uint32_t res;
		rte_acl_classify(ctx, &d, &res, 1, 1);
		printf("  %-26s -> %s\n", t[i].d,
		       res == DROP ? "DROP" : res == ALLOW ? "ALLOW (exception)" : "no match (forward)");
	}
	rte_acl_free(ctx);
	rte_eal_cleanup();
	return 0;
}
