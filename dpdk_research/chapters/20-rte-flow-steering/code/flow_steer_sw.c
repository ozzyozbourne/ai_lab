/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 20 - flow_steer_sw.c
 *
 * 1. Try the hardware: on net_tap, validate and CREATE two rules
 *    "UDP dst 5001 -> queue 0" and "UDP dst 5002 -> queue 1", then try
 *    isolate mode. Validation passes; creation fails with ENOTSUP because
 *    this kernel has no 'multiq' qdisc. We print the real rte_flow_error.
 * 2. Fall back to software: a tiny matcher applies the SAME rte_flow
 *    arrays (attr group/priority, items with spec/last/mask, actions
 *    QUEUE, RSS, DROP, JUMP, PASSTHRU, COUNT, MARK) to packets read from
 *    net_pcap, and steers them into per-"queue" rte_rings.
 *
 * The matcher is a teaching model, not a PMD: it handles ETH, IPV4, UDP,
 * TCP and VXLAN items; ranges (spec+last) are compared as big-endian bytes,
 * which is exact when spec and last differ in one field only.
 *
 * Run (see run.sh):
 *   ./flow_steer_sw -l 0 --no-pci --no-huge -m 128 --file-prefix=ch20-flow \
 *       --vdev=net_tap0,iface=ch20tap0 \
 *       --vdev=net_pcap0,rx_pcap=flows.pcap,tx_pcap=/dev/null [-- isolate]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>
#include <arpa/inet.h>

#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_flow.h>
#include <rte_ring.h>
#include <rte_mbuf.h>
#include <rte_ether.h>
#include <rte_ip.h>
#include <rte_udp.h>
#include <rte_tcp.h>
#include <rte_thash.h>

#include "flow_common.h"

#define NB_Q       4            /* Rx queues on tap = software "queues" */
#define MAX_LAYERS 6
#define FATE_DROP  (-1)

/* ------------------------------------------------------------------ */
/* The rule set. Every spec/mask is a real rte_flow_item_* structure.  */
/* ------------------------------------------------------------------ */
static const struct rte_flow_item_ipv4 ip_src_a = {
	.hdr.src_addr = RTE_BE32(RTE_IPV4(10, 20, 0, 1)) };
static const struct rte_flow_item_ipv4 ip_src_bad = {
	.hdr.src_addr = RTE_BE32(RTE_IPV4(10, 20, 0, 66)) };
static const struct rte_flow_item_ipv4 ip_src_only_mask = {
	.hdr.src_addr = RTE_BE32(0xffffffff) };
static const struct rte_flow_item_udp udp_5001 = { .hdr.dst_port = RTE_BE16(5001) };
static const struct rte_flow_item_udp udp_5002 = { .hdr.dst_port = RTE_BE16(5002) };
static const struct rte_flow_item_udp udp_6000 = { .hdr.dst_port = RTE_BE16(6000) };
static const struct rte_flow_item_udp udp_6009 = { .hdr.dst_port = RTE_BE16(6009) };
static const struct rte_flow_item_udp udp_dst_mask = { .hdr.dst_port = RTE_BE16(0xffff) };
static const struct rte_flow_item_udp udp_4789 = { .hdr.dst_port = RTE_BE16(4789) };
static const struct rte_flow_item_tcp tcp_80 = { .hdr.dst_port = RTE_BE16(80) };
static const struct rte_flow_item_tcp tcp_dst_mask = { .hdr.dst_port = RTE_BE16(0xffff) };

static const struct rte_flow_action_queue q0 = { .index = 0 };
static const struct rte_flow_action_queue q1 = { .index = 1 };
static const struct rte_flow_action_queue q2 = { .index = 2 };
static const struct rte_flow_action_queue q3 = { .index = 3 };
static const struct rte_flow_action_mark mark_vxlan = { .id = 4789 };
static const struct rte_flow_action_mark mark_http = { .id = 80 };
static const struct rte_flow_action_jump to_g1 = { .group = 1 };
static const uint16_t rss_q23[] = { 2, 3 };
static const struct rte_flow_action_rss rss_23 = {
	.func = RTE_ETH_HASH_FUNCTION_TOEPLITZ, .level = 0,
	.types = RTE_ETH_RSS_NONFRAG_IPV4_UDP, .queue_num = 2, .queue = rss_q23,
};

#define I(t)          { .type = RTE_FLOW_ITEM_TYPE_##t }
#define IS(t, s)      { .type = RTE_FLOW_ITEM_TYPE_##t, .spec = (s) }
#define ISM(t, s, m)  { .type = RTE_FLOW_ITEM_TYPE_##t, .spec = (s), .mask = (m) }
#define END_I         { .type = RTE_FLOW_ITEM_TYPE_END }
#define A(t, c)       { .type = RTE_FLOW_ACTION_TYPE_##t, .conf = (c) }
#define COUNT         { .type = RTE_FLOW_ACTION_TYPE_COUNT }
#define END_A         { .type = RTE_FLOW_ACTION_TYPE_END }

struct sw_rule {
	const char *name;
	struct rte_flow_attr attr;
	struct rte_flow_item pattern[MAX_LAYERS];
	struct rte_flow_action actions[5];
	struct rte_flow_query_count cnt;   /* what rte_flow_query(COUNT) returns */
};

static struct sw_rule rules[] = {
	/* A trap: spec has only src, but NO mask -> the default IPv4 mask
	 * (src AND dst) applies, so dst must equal 0.0.0.0. Never hits.
	 * The same trap hides in UDP/TCP: their default mask covers BOTH
	 * ports, which is why every port rule below passes a mask. */
	{ "src-only-no-mask", { .group = 0, .priority = 0, .ingress = 1 },
	  { I(ETH), IS(IPV4, &ip_src_a), END_I },
	  { COUNT, A(PASSTHRU, NULL), END_A } },
	{ "block-10.20.0.66", { .group = 0, .priority = 0, .ingress = 1 },
	  { I(ETH), ISM(IPV4, &ip_src_bad, &ip_src_only_mask), END_I },
	  { COUNT, A(DROP, NULL), END_A } },
	{ "udp-5001",         { .group = 0, .priority = 1, .ingress = 1 },
	  { I(ETH), I(IPV4), ISM(UDP, &udp_5001, &udp_dst_mask), END_I },
	  { COUNT, A(QUEUE, &q0), END_A } },
	{ "udp-5002",         { .group = 0, .priority = 1, .ingress = 1 },
	  { I(ETH), I(IPV4), ISM(UDP, &udp_5002, &udp_dst_mask), END_I },
	  { COUNT, A(QUEUE, &q1), END_A } },
	{ "udp-6000..6009",   { .group = 0, .priority = 1, .ingress = 1 },
	  { I(ETH), I(IPV4),
	    { .type = RTE_FLOW_ITEM_TYPE_UDP, .spec = &udp_6000,
	      .last = &udp_6009, .mask = &udp_dst_mask }, END_I },
	  { COUNT, A(RSS, &rss_23), END_A } },
	{ "vxlan-4789-mark",  { .group = 0, .priority = 1, .ingress = 1 },
	  { I(ETH), I(IPV4), ISM(UDP, &udp_4789, &udp_dst_mask), END_I },
	  { COUNT, A(MARK, &mark_vxlan), A(QUEUE, &q3), END_A } },
	{ "tcp-jump-g1",      { .group = 0, .priority = 2, .ingress = 1 },
	  { I(ETH), I(IPV4), I(TCP), END_I },
	  { COUNT, A(JUMP, &to_g1), END_A } },
	{ "g1:http-mark",     { .group = 1, .priority = 0, .ingress = 1 },
	  { I(ETH), I(IPV4), ISM(TCP, &tcp_80, &tcp_dst_mask), END_I },
	  { COUNT, A(MARK, &mark_http), A(QUEUE, &q2), END_A } },
	{ "g1:catch-all",     { .group = 1, .priority = 1, .ingress = 1 },
	  { I(ETH), END_I },
	  { COUNT, A(QUEUE, &q0), END_A } },
};
#define NB_RULES RTE_DIM(rules)

static unsigned int order[NB_RULES];   /* rules sorted by group, priority */
static unsigned int marks_ignored;     /* MARK actions seen but not applied */
static int isolate_mode;

/* ------------------------------------------------------------------ */
/* Exercise 2: implement MARK.                                         */
/* A NIC that executes MARK writes the id into the mbuf (hash.fdir.hi) */
/* and sets RTE_MBUF_F_RX_FDIR | RTE_MBUF_F_RX_FDIR_ID in ol_flags.     */
/* solutions/flow_steer_mark.c defines SW_MARK_IMPLEMENTED and its own */
/* sw_mark(), then #includes this file.                                */
/* ------------------------------------------------------------------ */
#ifndef SW_MARK_IMPLEMENTED
static void
sw_mark(struct rte_mbuf *m, const struct rte_flow_action_mark *mark)
{
	RTE_SET_USED(m);
	RTE_SET_USED(mark);
	marks_ignored++;        /* TODO (exercise 2): deliver the mark */
}
#endif

/* ------------------------------------------------------------------ */
/* Parsing: turn the packet into a stack of rte_flow_item_* "layers".  */
/* Each layer is laid out exactly like the item spec, so matching is a */
/* byte-by-byte masked compare.                                        */
/* ------------------------------------------------------------------ */
struct layer {
	enum rte_flow_item_type type;
	uint8_t buf[64];
	size_t size;
};

static size_t
item_size(enum rte_flow_item_type t)
{
	size_t sz = 0;
	if (rte_flow_conv(RTE_FLOW_CONV_OP_ITEM_SIZE, &sz, sizeof(sz),
			  (const void *)(uintptr_t)t, NULL) < 0)
		return 0;
	return sz;
}

static const uint8_t *
item_default_mask(enum rte_flow_item_type t)
{
	const void *m = NULL;
	rte_flow_conv(RTE_FLOW_CONV_OP_ITEM_DEFAULT_MASK_PTR, &m, sizeof(m),
		      (const void *)(uintptr_t)t, NULL);
	return m;
}

static int
push_layer(struct layer *l, int n, enum rte_flow_item_type t,
	   const void *hdr, size_t hdr_len)
{
	if (n >= MAX_LAYERS)
		return n;
	memset(&l[n], 0, sizeof(l[n]));
	l[n].type = t;
	l[n].size = item_size(t);
	/* every item spec we use starts with the protocol header ('hdr') */
	memcpy(l[n].buf, hdr, RTE_MIN(hdr_len, sizeof(l[n].buf)));
	return n + 1;
}

static int
parse_layers(struct rte_mbuf *m, struct layer *l)
{
	const struct rte_ether_hdr *eth = rte_pktmbuf_mtod(m, void *);
	const struct rte_ipv4_hdr *ip;
	int n = 0;

	n = push_layer(l, n, RTE_FLOW_ITEM_TYPE_ETH, eth, sizeof(*eth));
	if (eth->ether_type != RTE_BE16(RTE_ETHER_TYPE_IPV4))
		return n;
	ip = (const void *)(eth + 1);
	n = push_layer(l, n, RTE_FLOW_ITEM_TYPE_IPV4, ip, sizeof(*ip));
	const uint8_t *l4 = (const uint8_t *)ip + rte_ipv4_hdr_len(ip);
	if (ip->next_proto_id == IPPROTO_UDP) {
		const struct rte_udp_hdr *u = (const void *)l4;
		n = push_layer(l, n, RTE_FLOW_ITEM_TYPE_UDP, u, sizeof(*u));
		if (u->dst_port == RTE_BE16(4789))
			n = push_layer(l, n, RTE_FLOW_ITEM_TYPE_VXLAN, u + 1, 8);
	} else if (ip->next_proto_id == IPPROTO_TCP) {
		n = push_layer(l, n, RTE_FLOW_ITEM_TYPE_TCP, l4,
			       sizeof(struct rte_tcp_hdr));
	}
	return n;
}

/* ------------------------------------------------------------------ */
/* Matching one item against one layer: the spec/last/mask rules.      */
/* ------------------------------------------------------------------ */
static int
match_item(const struct rte_flow_item *it, const struct layer *ly)
{
	const uint8_t *spec = it->spec, *last = it->last, *mask = it->mask;
	uint8_t p[64], s[64], e[64];
	size_t i;

	if (it->type != ly->type)
		return 0;
	if (spec == NULL)               /* no spec: any packet with this layer */
		return 1;
	if (mask == NULL)               /* spec without mask: default mask */
		mask = item_default_mask(it->type);
	for (i = 0; i < ly->size; i++) {
		p[i] = ly->buf[i] & mask[i];
		s[i] = spec[i] & mask[i];
		e[i] = last ? (last[i] & mask[i]) : s[i];
	}
	if (last == NULL)               /* exact (masked) match */
		return memcmp(p, s, ly->size) == 0;
	/* range: spec <= packet <= last, all masked, big-endian compare */
	return memcmp(p, s, ly->size) >= 0 && memcmp(p, e, ly->size) <= 0;
}

static int
match_pattern(const struct rte_flow_item *pat, const struct layer *l, int n)
{
	int li = 0;

	for (; pat->type != RTE_FLOW_ITEM_TYPE_END; pat++) {
		if (pat->type == RTE_FLOW_ITEM_TYPE_VOID)
			continue;
		if (li >= n || !match_item(pat, &l[li]))
			return 0;
		li++;
	}
	return 1;
}

/* ------------------------------------------------------------------ */
/* Software RSS (the ch15 Toeplitz hash) for the RSS action and misses */
/* ------------------------------------------------------------------ */
static const uint8_t rss_key[40] = {
	0x6d, 0x5a, 0x56, 0xda, 0x25, 0x5b, 0x0e, 0xc2, 0x41, 0x67,
	0x25, 0x3d, 0x43, 0xa3, 0x8f, 0xb0, 0xd0, 0xca, 0x2b, 0xcb,
	0xae, 0x7b, 0x30, 0xb4, 0x77, 0xcb, 0x2d, 0xa3, 0x80, 0x30,
	0xf2, 0x0c, 0x6a, 0x42, 0xb7, 0x3b, 0xbe, 0xac, 0x01, 0xfa,
};

static uint32_t
sw_rss_hash(const struct layer *l, int n)
{
	struct rte_ipv4_tuple t;
	const struct rte_ipv4_hdr *ip;
	uint32_t len = RTE_THASH_V4_L3_LEN;

	if (n < 2 || l[1].type != RTE_FLOW_ITEM_TYPE_IPV4)
		return 0;                       /* non-IP: hash 0 */
	ip = (const void *)l[1].buf;
	memset(&t, 0, sizeof(t));
	t.src_addr = rte_be_to_cpu_32(ip->src_addr);
	t.dst_addr = rte_be_to_cpu_32(ip->dst_addr);
	if (n >= 3 && (l[2].type == RTE_FLOW_ITEM_TYPE_UDP ||
		       l[2].type == RTE_FLOW_ITEM_TYPE_TCP)) {
		const struct rte_udp_hdr *u = (const void *)l[2].buf;
		t.sport = rte_be_to_cpu_16(u->src_port);
		t.dport = rte_be_to_cpu_16(u->dst_port);
		len = RTE_THASH_V4_L4_LEN;
	}
	return rte_softrss((uint32_t *)&t, len, rss_key);
}

/* ------------------------------------------------------------------ */
/* The lookup: groups, priorities, terminating and non-terminating     */
/* actions. Returns a queue index or FATE_DROP.                        */
/* ------------------------------------------------------------------ */
static unsigned int miss_rss, miss_dropped, rule_dropped;

static int
classify(struct rte_mbuf *m, const struct layer *l, int n)
{
	uint32_t group = 0;
	int hops = 0;
	unsigned int k;

restart:
	for (k = 0; k < NB_RULES; k++) {
		struct sw_rule *r = &rules[order[k]];
		const struct rte_flow_action *a;

		if (r->attr.group != group || !match_pattern(r->pattern, l, n))
			continue;
		for (a = r->actions; a->type != RTE_FLOW_ACTION_TYPE_END; a++) {
			switch (a->type) {
			case RTE_FLOW_ACTION_TYPE_COUNT:
				r->cnt.hits++;
				r->cnt.bytes += rte_pktmbuf_pkt_len(m);
				break;
			case RTE_FLOW_ACTION_TYPE_MARK:
				sw_mark(m, a->conf);
				break;
			case RTE_FLOW_ACTION_TYPE_FLAG:
				m->ol_flags |= RTE_MBUF_F_RX_FDIR;
				break;
			case RTE_FLOW_ACTION_TYPE_QUEUE:
				return ((const struct rte_flow_action_queue *)
					a->conf)->index;
			case RTE_FLOW_ACTION_TYPE_RSS: {
				const struct rte_flow_action_rss *rss = a->conf;
				/* real NICs build a small RETA from rss->queue[] */
				return rss->queue[(sw_rss_hash(l, n) & 127) %
						  rss->queue_num];
			}
			case RTE_FLOW_ACTION_TYPE_DROP:
				rule_dropped++;
				return FATE_DROP;
			case RTE_FLOW_ACTION_TYPE_JUMP:
				group = ((const struct rte_flow_action_jump *)
					 a->conf)->group;
				if (++hops > 8)         /* loop guard */
					return FATE_DROP;
				goto restart;
			case RTE_FLOW_ACTION_TYPE_PASSTHRU:
			default:
				break;
			}
		}
		/* no fate action ran (PASSTHRU): keep looking in this group */
	}
	/* Miss. Normal mode: the port's RSS spreads it. Isolate mode: the
	 * application only receives what a rule asked for, so it is dropped.
	 *
	 * SIMPLIFICATION: we treat a miss in a non-zero group (after a JUMP)
	 * the same as a miss in group 0. rte_flow does not: flow_offload.rst
	 * (Action: JUMP) says such a miss is UNDEFINED and device-specific.
	 * Real code gives every non-zero group a lowest-priority catch-all
	 * rule (like g1:catch-all in our table) or sets the group's miss
	 * actions with rte_flow_group_set_miss_actions(). */
	if (isolate_mode) {
		miss_dropped++;
		return FATE_DROP;
	}
	miss_rss++;
	return (sw_rss_hash(l, n) & 127) % NB_Q;   /* RETA[i] = i % NB_Q */
}

/* A sanity check like a PMD's validate(), reported with rte_flow_error. */
static int
sw_validate(const struct sw_rule *r, struct rte_flow_error *err)
{
	const struct rte_flow_item *it;
	const struct rte_flow_action *a;

	for (it = r->pattern; it->type != RTE_FLOW_ITEM_TYPE_END; it++) {
		if (it->spec == NULL && (it->mask || it->last))
			return rte_flow_error_set(err, EINVAL,
				RTE_FLOW_ERROR_TYPE_ITEM, it,
				"mask or last without spec");
		switch (it->type) {
		case RTE_FLOW_ITEM_TYPE_ETH: case RTE_FLOW_ITEM_TYPE_IPV4:
		case RTE_FLOW_ITEM_TYPE_UDP: case RTE_FLOW_ITEM_TYPE_TCP:
		case RTE_FLOW_ITEM_TYPE_VXLAN: case RTE_FLOW_ITEM_TYPE_VOID:
			break;
		default:
			return rte_flow_error_set(err, ENOTSUP,
				RTE_FLOW_ERROR_TYPE_ITEM, it,
				"item not supported by the software matcher");
		}
	}
	for (a = r->actions; a->type != RTE_FLOW_ACTION_TYPE_END; a++)
		if (a->type == RTE_FLOW_ACTION_TYPE_QUEUE &&
		    ((const struct rte_flow_action_queue *)a->conf)->index >= NB_Q)
			return rte_flow_error_set(err, ERANGE,
				RTE_FLOW_ERROR_TYPE_ACTION, a,
				"queue index out of range");
	return 0;
}

static int
cmp_rules(const void *pa, const void *pb)
{
	const struct sw_rule *a = &rules[*(const unsigned int *)pa];
	const struct sw_rule *b = &rules[*(const unsigned int *)pb];

	if (a->attr.group != b->attr.group)
		return a->attr.group < b->attr.group ? -1 : 1;
	if (a->attr.priority != b->attr.priority)
		return a->attr.priority < b->attr.priority ? -1 : 1;
	/* Same group and priority: real hardware order is UNDEFINED.
	 * We use table order so that the demo is repeatable. */
	return (*(const unsigned int *)pa < *(const unsigned int *)pb) ? -1 : 1;
}

static void
describe(struct rte_mbuf *m, char *buf, size_t len)
{
	struct layer l[MAX_LAYERS];
	int n = parse_layers(m, l);
	const char *p = "eth";
	uint16_t sp = 0, dp = 0;

	if (n >= 3) {
		const struct rte_udp_hdr *u = (const void *)l[2].buf;
		p = l[2].type == RTE_FLOW_ITEM_TYPE_UDP ? "udp" : "tcp";
		sp = rte_be_to_cpu_16(u->src_port);
		dp = rte_be_to_cpu_16(u->dst_port);
		snprintf(buf, len, "%s %u>%u", p, sp, dp);
	} else {
		snprintf(buf, len, n >= 2 ? "ipv4" : "arp");
	}
}

/* ------------------------------------------------------------------ */
/* Step 1: try real rte_flow rules on the tap port.                    */
/* ------------------------------------------------------------------ */
/* Names for the item/action types used in this file (for messages). */
static const char *
item_name(enum rte_flow_item_type t)
{
	switch (t) {
	case RTE_FLOW_ITEM_TYPE_ETH:  return "ETH";
	case RTE_FLOW_ITEM_TYPE_IPV4: return "IPV4";
	case RTE_FLOW_ITEM_TYPE_UDP:  return "UDP";
	case RTE_FLOW_ITEM_TYPE_TCP:  return "TCP";
	case RTE_FLOW_ITEM_TYPE_END:  return "END";
	default:                      return "other";
	}
}

static const char *
action_name(enum rte_flow_action_type t)
{
	switch (t) {
	case RTE_FLOW_ACTION_TYPE_COUNT:    return "COUNT";
	case RTE_FLOW_ACTION_TYPE_QUEUE:    return "QUEUE";
	case RTE_FLOW_ACTION_TYPE_RSS:      return "RSS";
	case RTE_FLOW_ACTION_TYPE_MARK:     return "MARK";
	case RTE_FLOW_ACTION_TYPE_DROP:     return "DROP";
	case RTE_FLOW_ACTION_TYPE_JUMP:     return "JUMP";
	case RTE_FLOW_ACTION_TYPE_PASSTHRU: return "PASSTHRU";
	case RTE_FLOW_ACTION_TYPE_END:      return "END";
	default:                            return "other";
	}
}

static void
try_hardware(uint16_t port)
{
	static const struct rte_flow_attr attr = { .ingress = 1 };
	static const struct rte_flow_item pat5001[] = {
		I(ETH), I(IPV4), ISM(UDP, &udp_5001, &udp_dst_mask), END_I };
	static const struct rte_flow_item pat5002[] = {
		I(ETH), I(IPV4), ISM(UDP, &udp_5002, &udp_dst_mask), END_I };
	static const struct rte_flow_action act_q0[] = { A(QUEUE, &q0), END_A };
	static const struct rte_flow_action act_q1[] = { A(QUEUE, &q1), END_A };
	const struct rte_flow_item *pats[] = { pat5001, pat5002 };
	const struct rte_flow_action *acts[] = { act_q0, act_q1 };
	struct rte_flow_error err;
	struct rte_flow *f;
	int i, ret;

	printf("== Step 1: real rte_flow on port %u (net_tap, %d Rx queues) ==\n",
	       port, NB_Q);
	for (i = 0; i < 2; i++) {
		printf("rule udp dst %d -> queue %d\n", 5001 + i, i);
		ret = rte_flow_validate(port, &attr, pats[i], acts[i], &err);
		printf("  rte_flow_validate: %s\n", ret == 0 ? "OK" : "failed");
		f = rte_flow_create(port, &attr, pats[i], acts[i], &err);
		printf("  rte_flow_create:   ");
		if (f != NULL) {
			printf("OK (handle %p)\n", (void *)f);
		} else {
			/* create returns NULL and sets rte_errno */
			flow_print_error(-rte_errno, &err, pats[i], 4,
					 acts[i], 2);
		}
	}
	/* NOTE: deliberately LATE. The port is already configured and
	 * started here, only so that this demo can show the call failing.
	 * Real code calls rte_flow_isolate() BEFORE rte_eth_dev_configure()
	 * (rte_flow.h: "ideally before the first call to
	 * rte_eth_dev_configure()"), see Figure 3 in the chapter. */
	printf("rte_flow_isolate(port %u, 1): ", port);
	ret = rte_flow_isolate(port, 1, &err);
	if (ret == 0)
		printf("OK\n");
	else
		flow_print_error(ret, &err, NULL, 0, NULL, 0);

	/* A MARK rule WITHOUT a leading COUNT, so that the error tap
	 * returns really is about MARK (in the table below, tap stops at
	 * the first thing it rejects, which for most rules is COUNT). */
	{
		static const struct rte_flow_item pat4789[] = {
			I(ETH), I(IPV4), ISM(UDP, &udp_4789, &udp_dst_mask),
			END_I };
		static const struct rte_flow_action act_mark[] = {
			A(MARK, &mark_vxlan), A(QUEUE, &q3), END_A };

		printf("rule udp dst 4789 -> mark 4789 / queue 3 (no COUNT)\n");
		ret = rte_flow_validate(port, &attr, pat4789, act_mark, &err);
		printf("  rte_flow_validate: ");
		if (ret == 0)
			printf("OK\n");
		else
			flow_print_error(ret, &err, pat4789, 4, act_mark, 3);
		f = rte_flow_create(port, &attr, pat4789, act_mark, &err);
		printf("  rte_flow_create:   ");
		if (f != NULL)
			printf("OK (handle %p)\n", (void *)f);
		else
			flow_print_error(-rte_errno, &err, pat4789, 4,
					 act_mark, 3);
	}

	/* The table: for each rule, show WHICH element tap rejected
	 * (err.cause points into our pattern[] or actions[] array) and
	 * its type, not only err.message. */
	printf("\nThe software rule table, checked by tap's validate():\n");
	for (unsigned int k = 0; k < NB_RULES; k++) {
		const struct rte_flow_item *pat = rules[k].pattern;
		const struct rte_flow_action *act = rules[k].actions;
		const char *c;
		char where[48] = "?";

		memset(&err, 0, sizeof(err));
		ret = rte_flow_validate(port, &rules[k].attr, pat, act, &err);
		c = err.cause;
		if (ret == 0) {
			printf("  %-18s g%u p%u  tap: valid\n", rules[k].name,
			       rules[k].attr.group, rules[k].attr.priority);
			continue;
		}
		if (c >= (const char *)pat &&
		    c < (const char *)(pat + MAX_LAYERS)) {
			int i = (const struct rte_flow_item *)c - pat;
			snprintf(where, sizeof(where), "pattern[%d]=%s", i,
				 item_name(pat[i].type));
		} else if (c >= (const char *)act &&
			   c < (const char *)(act + RTE_DIM(rules[k].actions))) {
			int i = (const struct rte_flow_action *)c - act;
			snprintf(where, sizeof(where), "actions[%d]=%s", i,
				 action_name(act[i].type));
		}
		printf("  %-18s g%u p%u  tap: %-20s at %s\n", rules[k].name,
		       rules[k].attr.group, rules[k].attr.priority,
		       err.message ? err.message : "(none)", where);
	}
}

int
main(int argc, char **argv)
{
	struct rte_mempool *mp;
	struct rte_ring *rings[NB_Q];
	uint16_t port, tap = UINT16_MAX, pcap = UINT16_MAX;
	unsigned int k, q, total = 0, idle = 0;
	int ret;

	ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	if (argc > 1 && strcmp(argv[1], "isolate") == 0)
		isolate_mode = 1;

	RTE_ETH_FOREACH_DEV(port) {
		struct rte_eth_dev_info di;
		if (rte_eth_dev_info_get(port, &di) != 0)
			continue;
		if (strcmp(di.driver_name, "net_tap") == 0)
			tap = port;
		else if (strcmp(di.driver_name, "net_pcap") == 0)
			pcap = port;
	}
	if (tap == UINT16_MAX || pcap == UINT16_MAX)
		rte_exit(EXIT_FAILURE, "need a net_tap and a net_pcap vdev\n");

	mp = rte_pktmbuf_pool_create("mp", 2047, 64, 0,
				     RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "mempool: %s\n", rte_strerror(rte_errno));
	if (flow_port_init(tap, NB_Q, mp, 1) < 0 ||
	    flow_port_init(pcap, 1, mp, 1) < 0)
		rte_exit(EXIT_FAILURE, "port init failed\n");

	if (!isolate_mode)
		try_hardware(tap);

	/* ---- Step 2: the software matcher ---- */
	for (k = 0; k < NB_RULES; k++) {
		struct rte_flow_error err;
		order[k] = k;
		if (sw_validate(&rules[k], &err) < 0)
			rte_exit(EXIT_FAILURE, "rule %s: %s\n", rules[k].name,
				 err.message);
	}
	qsort(order, NB_RULES, sizeof(order[0]), cmp_rules);
	for (q = 0; q < NB_Q; q++) {
		char name[16];
		snprintf(name, sizeof(name), "swq%u", q);
		rings[q] = rte_ring_create(name, 256, rte_socket_id(),
					   RING_F_SP_ENQ | RING_F_SC_DEQ);
		if (rings[q] == NULL)
			rte_exit(EXIT_FAILURE, "ring create failed\n");
	}

	printf("\n== Step 2: software matcher, same rte_flow arrays%s ==\n",
	       isolate_mode ? ", ISOLATE mode" : "");
	/* net_pcap delivers the file once, then returns 0 packets */
	while (idle < 1000) {
		struct rte_mbuf *pkts[32];
		uint16_t nb = rte_eth_rx_burst(pcap, 0, pkts, 32), i;

		if (nb == 0) {
			idle++;
			continue;
		}
		for (i = 0; i < nb; i++) {
			struct layer l[MAX_LAYERS];
			int n = parse_layers(pkts[i], l);
			int fate = classify(pkts[i], l, n);

			total++;
			if (fate == FATE_DROP ||
			    rte_ring_enqueue(rings[fate], pkts[i]) != 0)
				rte_pktmbuf_free(pkts[i]);
		}
	}

	printf("%u packets read from pcap\n\n", total);
	for (q = 0; q < NB_Q; q++) {
		struct rte_mbuf *m;
		printf("queue %u: %u packets\n", q, rte_ring_count(rings[q]));
		while (rte_ring_dequeue(rings[q], (void **)&m) == 0) {
			char d[48];
			describe(m, d, sizeof(d));
			if (m->ol_flags & RTE_MBUF_F_RX_FDIR_ID)
				printf("    %-16s mark=%u\n", d, m->hash.fdir.hi);
			else if (m->ol_flags & RTE_MBUF_F_RX_FDIR)
				printf("    %-16s flag\n", d);
			else
				printf("    %-16s -\n", d);
			rte_pktmbuf_free(m);
		}
	}
	printf("\nper-rule COUNT (what rte_flow_query(COUNT) would return):\n");
	for (k = 0; k < NB_RULES; k++)
		printf("  %-18s g%u p%u  hits=%-3" PRIu64 " bytes=%" PRIu64 "\n",
		       rules[k].name, rules[k].attr.group,
		       rules[k].attr.priority, rules[k].cnt.hits,
		       rules[k].cnt.bytes);
	printf("dropped by rule: %u, misses sent to port RSS: %u, "
	       "misses dropped (isolate): %u\n",
	       rule_dropped, miss_rss, miss_dropped);
	if (marks_ignored)
		printf("MARK actions requested but not applied: %u "
		       "(exercise 2: implement sw_mark)\n", marks_ignored);

	rte_eth_dev_stop(tap);
	rte_eth_dev_close(tap);
	rte_eth_dev_stop(pcap);
	rte_eth_dev_close(pcap);
	rte_eal_cleanup();
	return 0;
}
