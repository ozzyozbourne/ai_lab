/* SPDX-License-Identifier: BSD-3-Clause
 *
 * l3fwd_qos.c - Band 3 project, reference solution (chapter 21).
 *
 * A small IPv4 forwarder that uses band 3 (chapters 14-21):
 *
 *   rx burst -> parse (ch10) -> TTL check -> ACL drop list (ch18, rte_acl)
 *            -> route lookup (ch18, rte_lpm, RCU-protected updates ch14)
 *            -> per-flow srTCM meter in an rte_hash flow table (ch17, ch21)
 *            -> rewrite TTL/checksum/MACs -> tx burst on the output port
 *
 * Lcore 1 runs the data path. The main lcore is the control plane: while
 * traffic flows it deletes and re-adds a /25 route 2000 times. A /25 needs a
 * tbl8 group, the LPM has only 8 of them, and freed groups are recycled only
 * after the data-path lcore reports a quiescent state (rte_lpm_rcu_qsbr_add,
 * RTE_LPM_QSBR_MODE_DQ). Without RCU this would be a use-after-free race;
 * if lcore 1 stopped reporting quiescent states, freed groups could never be
 * recycled and rte_lpm_add() would fail (-ENOSPC) once all 8 were waiting.
 *
 * Meter time comes from the Rx timestamp of each packet (net_pcap gives the
 * pcap capture time), converted from ns to TSC cycles.
 *
 * Every received packet is counted in exactly one bucket:
 *   not_ipv4, ttl, acl, no_route, meter_red, fwd_port0, fwd_port1 (tx_fail)
 *
 * run (see ../run.sh):
 *   ./l3fwd_qos -l 0-1 --no-pci --no-huge -m 256 --file-prefix=ch21-b3 \
 *     --vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=out0.pcap \
 *     --vdev=net_pcap1,rx_pcap=empty.pcap,tx_pcap=out1.pcap
 *   add "-- --perf 2" (and infinite_rx=1, no tx_pcap) to measure packets/s
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <inttypes.h>
#include <stdatomic.h>

#include <rte_eal.h>
#include <rte_lcore.h>
#include <rte_launch.h>
#include <rte_cycles.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_mbuf_dyn.h>
#include <rte_ether.h>
#include <rte_ip.h>
#include <rte_udp.h>
#include <rte_malloc.h>
#include <rte_lpm.h>
#include <rte_acl.h>
#include <rte_hash.h>
#include <rte_jhash.h>
#include <rte_meter.h>
#include <rte_rcu_qsbr.h>

#define BURST       32
#define NB_PORTS    2
#define FLOWS_MAX   1024
#define DSCP_AF12   12

/* ------------------------------------------------------------------ */
/* Routing: next hops and routes                                       */
/* ------------------------------------------------------------------ */
struct next_hop { uint16_t port; struct rte_ether_addr mac; };
static const struct next_hop nh_table[] = {
	{ 0, {{ 0x02, 0x21, 0x00, 0x00, 0x01, 0x01 }} },   /* 0: 10.21.1.0/24  */
	{ 1, {{ 0x02, 0x21, 0x00, 0x00, 0x02, 0x01 }} },   /* 1: 10.21.2.0/24  */
	{ 1, {{ 0x02, 0x21, 0x00, 0x00, 0x02, 0xfe }} },   /* 2: 10.21.0.0/16  */
	{ 0, {{ 0x02, 0x21, 0x00, 0x00, 0x09, 0x01 }} },   /* 3: churn route   */
};
static const struct { uint32_t ip; uint8_t depth; uint32_t nh; } routes[] = {
	{ RTE_IPV4(10, 21, 1, 0), 24, 0 },
	{ RTE_IPV4(10, 21, 2, 0), 24, 1 },
	{ RTE_IPV4(10, 21, 0, 0), 16, 2 },
};
#define CHURN_IP    RTE_IPV4(10, 21, 9, 0)
#define CHURN_DEPTH 25                      /* > 24: needs a tbl8 group */
#define CHURN_NH    3

/* ------------------------------------------------------------------ */
/* ACL: IPv4 5-tuple drop list (field layout as in ch18)               */
/* ------------------------------------------------------------------ */
enum { F_PROTO, F_SRC, F_DST, F_SPORT, F_DPORT, NUM_FIELDS };
static const struct rte_acl_field_def acl_defs[NUM_FIELDS] = {
	{ .type = RTE_ACL_FIELD_TYPE_BITMASK, .size = sizeof(uint8_t),
	  .field_index = F_PROTO, .input_index = 0,
	  .offset = offsetof(struct rte_ipv4_hdr, next_proto_id) },
	{ .type = RTE_ACL_FIELD_TYPE_MASK, .size = sizeof(uint32_t),
	  .field_index = F_SRC, .input_index = 1,
	  .offset = offsetof(struct rte_ipv4_hdr, src_addr) },
	{ .type = RTE_ACL_FIELD_TYPE_MASK, .size = sizeof(uint32_t),
	  .field_index = F_DST, .input_index = 2,
	  .offset = offsetof(struct rte_ipv4_hdr, dst_addr) },
	{ .type = RTE_ACL_FIELD_TYPE_RANGE, .size = sizeof(uint16_t),
	  .field_index = F_SPORT, .input_index = 3,
	  .offset = sizeof(struct rte_ipv4_hdr) + offsetof(struct rte_udp_hdr, src_port) },
	{ .type = RTE_ACL_FIELD_TYPE_RANGE, .size = sizeof(uint16_t),
	  .field_index = F_DPORT, .input_index = 3,
	  .offset = sizeof(struct rte_ipv4_hdr) + offsetof(struct rte_udp_hdr, dst_port) },
};
RTE_ACL_RULE_DEF(acl_rule, NUM_FIELDS);

/* one drop rule: src/len, dst/len, dport range; userdata = rule number */
static struct acl_rule
drop_rule(uint32_t id, uint32_t src, uint32_t slen, uint32_t dst, uint32_t dlen,
	  uint16_t dp_lo, uint16_t dp_hi)
{
	struct acl_rule r;
	memset(&r, 0, sizeof(r));
	r.data.category_mask = 1;
	r.data.priority = 100;
	r.data.userdata = id;                 /* returned by classify, must be != 0 */
	r.field[F_PROTO].value.u8 = 0;        /* any protocol */
	r.field[F_PROTO].mask_range.u8 = 0;
	r.field[F_SRC].value.u32 = src;
	r.field[F_SRC].mask_range.u32 = slen;
	r.field[F_DST].value.u32 = dst;
	r.field[F_DST].mask_range.u32 = dlen;
	r.field[F_SPORT].value.u16 = 0;
	r.field[F_SPORT].mask_range.u16 = 0xffff;
	r.field[F_DPORT].value.u16 = dp_lo;
	r.field[F_DPORT].mask_range.u16 = dp_hi;
	return r;
}

/* ------------------------------------------------------------------ */
/* Flow table and meters                                               */
/* ------------------------------------------------------------------ */
struct flow_key {
	uint32_t src, dst;
	uint16_t sport, dport;
	uint8_t proto, pad[3];               /* 16 bytes, padding zeroed */
};
static struct rte_meter_srtcm_params meter_params = {
	.cir = 1000000, .cbs = 10000, .ebs = 10000 };
static struct rte_meter_srtcm_profile meter_profile;
static struct rte_meter_srtcm *meters;   /* indexed by the hash position */

/* ------------------------------------------------------------------ */
/* Shared state                                                        */
/* ------------------------------------------------------------------ */
static struct rte_lpm *lpm;
static struct rte_acl_ctx *acl;
static struct rte_hash *flows;
static struct rte_rcu_qsbr *qsv;
static int ts_off = -1;
static uint64_t ts_flag;
static struct rte_ether_addr port_mac[NB_PORTS];

static atomic_int stop;
static atomic_uint_fast64_t rx_seen;          /* progress, read by main */
static atomic_uint_fast64_t last_rx_tsc;

enum bucket { B_NOT_IPV4, B_TTL, B_ACL, B_NO_ROUTE, B_METER_RED, B_FWD0, B_FWD1,
	      B_TX_FAIL, B_MAX };
static const char *bucket_name[B_MAX] = {
	"not_ipv4", "ttl", "acl", "no_route", "meter_red", "fwd_port0", "fwd_port1",
	"tx_fail" };
struct wstats { uint64_t rx, b[B_MAX], yellow, acl_rule[4], flows; };
static struct wstats ws;                      /* written by lcore 1 only */

static uint64_t hz, base_cyc, base_ns;
static int have_base;

/* ns (pcap/Rx timestamp) -> TSC cycles on the meter's time line */
static inline uint64_t
meter_time(struct rte_mbuf *m)
{
	uint64_t ns = (m->ol_flags & ts_flag) ?
		*RTE_MBUF_DYNFIELD(m, ts_off, rte_mbuf_timestamp_t *) : 0;
	if (!(m->ol_flags & ts_flag))
		return rte_get_tsc_cycles();
	if (!have_base) {
		base_ns = ns;
		base_cyc = rte_get_tsc_cycles();
		have_base = 1;
	}
	return base_cyc + (uint64_t)((double)(ns - base_ns) * (double)hz / 1e9);
}

/* Meter one packet: find/create its flow, return the colour. */
static inline enum rte_color
meter_packet(struct rte_ipv4_hdr *ip, struct rte_mbuf *m)
{
	struct rte_udp_hdr *l4 = (struct rte_udp_hdr *)(ip + 1);
	struct flow_key k = {
		.src = ip->src_addr, .dst = ip->dst_addr,
		.sport = l4->src_port, .dport = l4->dst_port,
		.proto = ip->next_proto_id,
	};
	int32_t pos = rte_hash_lookup(flows, &k);
	if (pos < 0) {
		pos = rte_hash_add_key(flows, &k);    /* new flow: a fresh meter */
		if (pos < 0)
			return RTE_COLOR_RED;            /* table full: police hard */
		rte_meter_srtcm_config(&meters[pos], &meter_profile);
		ws.flows++;
	}
	return rte_meter_srtcm_color_blind_check(&meters[pos], &meter_profile,
			meter_time(m), rte_be_to_cpu_16(ip->total_length));
}

static void
process_burst(struct rte_mbuf **pkts, uint16_t n)
{
	struct rte_mbuf *ok[BURST], *out[NB_PORTS][BURST];
	const uint8_t *acl_in[BURST];
	uint32_t acl_res[BURST];
	uint16_t nok = 0, nout[NB_PORTS] = {0};

	ws.rx += n;
	/* stage 1: parse, TTL */
	for (uint16_t i = 0; i < n; i++) {
		struct rte_mbuf *m = pkts[i];
		struct rte_ether_hdr *eth = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);
		if (eth->ether_type != rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4) ||
		    m->data_len < sizeof(*eth) + sizeof(struct rte_ipv4_hdr) + 8) {
			ws.b[B_NOT_IPV4]++;
			rte_pktmbuf_free(m);
			continue;
		}
		struct rte_ipv4_hdr *ip = (struct rte_ipv4_hdr *)(eth + 1);
		if (ip->time_to_live <= 1) {
			ws.b[B_TTL]++;                  /* a router would send ICMP */
			rte_pktmbuf_free(m);
			continue;
		}
		acl_in[nok] = (const uint8_t *)ip;
		ok[nok++] = m;
	}
	if (nok == 0)
		return;

	/* stage 2: the ACL drop list, one call for the whole burst */
	rte_acl_classify(acl, acl_in, acl_res, nok, 1);

	for (uint16_t i = 0; i < nok; i++) {
		struct rte_mbuf *m = ok[i];
		struct rte_ether_hdr *eth = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);
		struct rte_ipv4_hdr *ip = (struct rte_ipv4_hdr *)(eth + 1);
		uint32_t nh;

		if (acl_res[i] != 0) {
			ws.b[B_ACL]++;
			ws.acl_rule[acl_res[i] & 3]++;
			rte_pktmbuf_free(m);
			continue;
		}
		/* stage 3: longest prefix match (keys in host byte order) */
		if (rte_lpm_lookup(lpm, rte_be_to_cpu_32(ip->dst_addr), &nh) != 0) {
			ws.b[B_NO_ROUTE]++;
			rte_pktmbuf_free(m);
			continue;
		}
		/* stage 4: per-flow meter + policy (red drop, yellow re-mark) */
		enum rte_color c = meter_packet(ip, m);
		if (c == RTE_COLOR_RED) {
			ws.b[B_METER_RED]++;
			rte_pktmbuf_free(m);
			continue;
		}
		if (c == RTE_COLOR_YELLOW) {
			ws.yellow++;
			ip->type_of_service = (uint8_t)((DSCP_AF12 << 2) |
						       (ip->type_of_service & 3));
		}
		/* stage 5: rewrite and queue for the output port */
		const struct next_hop *h = &nh_table[nh];
		ip->time_to_live--;
		ip->hdr_checksum = 0;
		ip->hdr_checksum = rte_ipv4_cksum(ip);
		rte_ether_addr_copy(&h->mac, &eth->dst_addr);
		rte_ether_addr_copy(&port_mac[h->port], &eth->src_addr);
		out[h->port][nout[h->port]++] = m;
	}
	for (uint16_t p = 0; p < NB_PORTS; p++) {
		if (nout[p] == 0)
			continue;
		uint16_t sent = rte_eth_tx_burst(p, 0, out[p], nout[p]);
		ws.b[p == 0 ? B_FWD0 : B_FWD1] += sent;
		ws.b[B_TX_FAIL] += nout[p] - sent;
		if (sent < nout[p])
			rte_pktmbuf_free_bulk(&out[p][sent], nout[p] - sent);
	}
}

static int
worker(void *arg)
{
	struct rte_mbuf *pkts[BURST];
	(void)arg;
	/* RCU: this lcore is reader thread 0 of the QSBR variable */
	rte_rcu_qsbr_thread_register(qsv, 0);
	rte_rcu_qsbr_thread_online(qsv, 0);
	while (!atomic_load_explicit(&stop, memory_order_relaxed)) {
		for (uint16_t p = 0; p < NB_PORTS; p++) {
			uint16_t n = rte_eth_rx_burst(p, 0, pkts, BURST);
			if (n == 0)
				continue;
			process_burst(pkts, n);
			atomic_store_explicit(&rx_seen, ws.rx, memory_order_relaxed);
			atomic_store_explicit(&last_rx_tsc, rte_get_tsc_cycles(),
					      memory_order_relaxed);
		}
		/* no references to LPM entries are held past this point */
		rte_rcu_qsbr_quiescent(qsv, 0);
	}
	rte_rcu_qsbr_thread_offline(qsv, 0);
	rte_rcu_qsbr_thread_unregister(qsv, 0);
	return 0;
}

static void
port_setup(uint16_t port, struct rte_mempool *mp)
{
	struct rte_eth_conf conf = {0};
	struct rte_eth_dev_info info;
	if (rte_eth_dev_info_get(port, &info) != 0)
		rte_exit(EXIT_FAILURE, "port %u: no info\n", port);
	conf.rxmode.offloads = info.rx_offload_capa & RTE_ETH_RX_OFFLOAD_TIMESTAMP;
	if (rte_eth_dev_configure(port, 1, 1, &conf) != 0 ||
	    rte_eth_rx_queue_setup(port, 0, 1024, rte_eth_dev_socket_id(port), NULL, mp) != 0 ||
	    rte_eth_tx_queue_setup(port, 0, 1024, rte_eth_dev_socket_id(port), NULL) != 0 ||
	    rte_eth_dev_start(port) != 0)
		rte_exit(EXIT_FAILURE, "port %u: setup failed\n", port);
	rte_eth_macaddr_get(port, &port_mac[port]);
}

static void
tables_setup(void)
{
	/* LPM with only 8 tbl8 groups, so the churn MUST recycle them */
	struct rte_lpm_config lc = { .max_rules = 64, .number_tbl8s = 8 };
	lpm = rte_lpm_create("b3_lpm", SOCKET_ID_ANY, &lc);
	if (lpm == NULL)
		rte_exit(EXIT_FAILURE, "rte_lpm_create failed\n");
	size_t sz = rte_rcu_qsbr_get_memsize(1);
	qsv = rte_zmalloc("b3_qsbr", sz, RTE_CACHE_LINE_SIZE);
	if (qsv == NULL || rte_rcu_qsbr_init(qsv, 1) != 0)
		rte_exit(EXIT_FAILURE, "QSBR init failed\n");
	struct rte_lpm_rcu_config rc = { .v = qsv, .mode = RTE_LPM_QSBR_MODE_DQ };
	if (rte_lpm_rcu_qsbr_add(lpm, &rc) != 0)
		rte_exit(EXIT_FAILURE, "rte_lpm_rcu_qsbr_add failed\n");
	for (unsigned int i = 0; i < RTE_DIM(routes); i++)
		if (rte_lpm_add(lpm, routes[i].ip, routes[i].depth, routes[i].nh) != 0)
			rte_exit(EXIT_FAILURE, "route add failed\n");

	/* ACL: three drop rules */
	struct acl_rule rules[3] = {
		drop_rule(1, RTE_IPV4(10, 21, 66, 0), 24, 0, 0, 0, 0xffff),
		drop_rule(2, 0, 0, 0, 0, 23, 23),
		drop_rule(3, 0, 0, RTE_IPV4(10, 21, 2, 99), 32, 0, 0xffff),
	};
	struct rte_acl_param ap = {
		.name = "b3_acl", .socket_id = SOCKET_ID_ANY,
		.rule_size = RTE_ACL_RULE_SZ(NUM_FIELDS), .max_rule_num = 16 };
	acl = rte_acl_create(&ap);
	if (acl == NULL || rte_acl_add_rules(acl, (struct rte_acl_rule *)rules, 3) != 0)
		rte_exit(EXIT_FAILURE, "ACL create/add failed\n");
	struct rte_acl_config cfg = { .num_categories = 1, .num_fields = NUM_FIELDS };
	memcpy(cfg.defs, acl_defs, sizeof(acl_defs));
	if (rte_acl_build(acl, &cfg) != 0)
		rte_exit(EXIT_FAILURE, "rte_acl_build failed\n");

	/* flow table + one srTCM context per possible hash position */
	struct rte_hash_parameters hp = {
		.name = "b3_flows", .entries = FLOWS_MAX, .key_len = sizeof(struct flow_key),
		.hash_func = rte_jhash, .socket_id = SOCKET_ID_ANY };
	flows = rte_hash_create(&hp);
	meters = rte_zmalloc("b3_meters", sizeof(*meters) * FLOWS_MAX, RTE_CACHE_LINE_SIZE);
	if (flows == NULL || meters == NULL)
		rte_exit(EXIT_FAILURE, "flow table alloc failed\n");
	if (rte_meter_srtcm_profile_config(&meter_profile, &meter_params) != 0)
		rte_exit(EXIT_FAILURE, "meter profile failed\n");
}

int
main(int argc, char **argv)
{
	int ret = rte_eal_init(argc, argv);
	double perf_secs = 0;
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	if (argc >= 3 && strcmp(argv[1], "--perf") == 0)
		perf_secs = atof(argv[2]);
	if (rte_eth_dev_count_avail() != NB_PORTS || rte_lcore_count() < 2)
		rte_exit(EXIT_FAILURE, "need 2 ports and 2 lcores (-l 0-1)\n");

	hz = rte_get_tsc_hz();
	struct rte_mempool *mp = rte_pktmbuf_pool_create("b3_pool", 8191, 256, 0,
			RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "mbuf pool failed\n");
	for (uint16_t p = 0; p < NB_PORTS; p++)
		port_setup(p, mp);
	if (rte_mbuf_dyn_rx_timestamp_register(&ts_off, &ts_flag) != 0)
		rte_exit(EXIT_FAILURE, "no Rx timestamp dynfield\n");
	tables_setup();

	unsigned int wl = rte_get_next_lcore(-1, 1, 0);
	rte_eal_remote_launch(worker, NULL, wl);

	uint64_t start = rte_get_tsc_cycles();
	unsigned int churn = 0, churn_fail = 0;
	if (perf_secs == 0) {
		/* control plane: delete and re-add a /25 while lcore 1 forwards */
		for (churn = 0; churn < 2000; churn++) {
			if (rte_lpm_add(lpm, CHURN_IP, CHURN_DEPTH, CHURN_NH) != 0)
				churn_fail++;
			if (rte_lpm_delete(lpm, CHURN_IP, CHURN_DEPTH) != 0)
				churn_fail++;
			rte_delay_us_block(20);
		}
		/* wait until the pcap is consumed: 200 ms without packets */
		uint64_t deadline = start + 10 * hz;
		while (rte_get_tsc_cycles() < deadline) {
			uint64_t last = atomic_load(&last_rx_tsc);
			if (atomic_load(&rx_seen) && rte_get_tsc_cycles() - last > hz / 5)
				break;
			rte_delay_us_sleep(10000);
		}
	} else {
		rte_delay_us_sleep((unsigned int)(perf_secs * 1e6));
	}
	atomic_store(&stop, 1);
	rte_eal_wait_lcore(wl);
	double secs = (double)(rte_get_tsc_cycles() - start) / hz;

	if (perf_secs > 0) {
		printf("PERF rx=%" PRIu64 " secs=%.2f rate=%.3f Mpps (fwd %" PRIu64
		       ", meter_red %" PRIu64 ", acl %" PRIu64 ")\n", ws.rx, secs,
		       ws.rx / secs / 1e6, ws.b[B_FWD0] + ws.b[B_FWD1], ws.b[B_METER_RED],
		       ws.b[B_ACL]);
	} else {
		uint64_t sum = 0;
		printf("route churn: %u add+delete of 10.21.9.0/25 with 8 tbl8 groups, "
		       "failures %u\n", churn, churn_fail);
		printf("flows metered: %" PRIu64 "; ACL hits by rule: src 10.21.66/24 %" PRIu64
		       ", dport 23 %" PRIu64 ", host 10.21.2.99 %" PRIu64 "\n", ws.flows,
		       ws.acl_rule[1], ws.acl_rule[2], ws.acl_rule[3]);
		printf("RESULT rx=%" PRIu64, ws.rx);
		for (int b = 0; b < B_MAX; b++) {
			printf(" %s=%" PRIu64, bucket_name[b], ws.b[b]);
			sum += ws.b[b];
		}
		printf(" yellow=%" PRIu64 "\n", ws.yellow);
		printf("buckets add up: %s (%" PRIu64 " of %" PRIu64 ")\n",
		       sum == ws.rx ? "yes" : "NO", sum, ws.rx);
	}

	for (uint16_t p = 0; p < NB_PORTS; p++) {
		rte_eth_dev_stop(p);
		rte_eth_dev_close(p);   /* closes the pcap dumpers: out*.pcap complete */
	}
	rte_acl_free(acl);
	rte_hash_free(flows);
	rte_lpm_free(lpm);
	rte_free(meters);
	rte_free(qsv);
	rte_eal_cleanup();
	return 0;
}
