/* SPDX-License-Identifier: BSD-3-Clause
 * router.c - capstone stage 3: a two-port IPv4 router that lives next to
 * the Linux kernel. (router_mq.c builds the same file with -DROUTER_MQ:
 * the "#ifdef ROUTER_MQ" blocks are exactly the stage 4 changes.)
 *
 *  ports 0,1  "wires": net_af_packet on veths whose peers live in the
 *             netns ch30ns1 (10.30.1.0/24) and ch30ns2 (10.30.2.0/24)
 *  ports 2,3  exception path: net_tap interfaces that mirror wire 0 and 1
 *             for the kernel (same MAC, the router's IP on each)
 *
 * Fast path (per packet from a wire):
 *   ARP                    -> learn the sender (glean), punt to the kernel
 *   IPv4 to us / bcast     -> punt (TCP, ICMP echo, DHCP ... the kernel serves)
 *   bad header             -> drop
 *   TTL <= 1               -> ICMP time exceeded
 *   LPM miss               -> ICMP net unreachable
 *   TTL--, RFC 1624 incremental checksum, neighbour lookup:
 *     hit  -> MAC rewrite, Tx on the next-hop port
 *     miss -> park up to 4 packets per next hop, send ARP, flush on reply,
 *             ICMP host unreachable after 1 s
 * Every punt goes through a per-class srTCM meter (CoPP). Frames the kernel
 * writes into a tap are injected unchanged on the matching wire.
 *
 * Control plane: a netlink thread (registered with rte_thread_register)
 * mirrors kernel IPv4 routes on the taps into the LPM; data lcores report
 * RCU QSBR quiescent states so deleted next hops are freed only after a
 * grace period. Telemetry: /capstone/stats, /capstone/routes. Shell on
 * stdin: show stats|neigh|routes, set copp on|off, set ip <port> <addr>, quit.
 *
 * Usage: router <EAL> -- --ip0 A --ip1 B [--queues N] [--copp on|off]
 *          [--route P/L,port[,gw]]... [--neigh IP,port,MAC]... [--pdump]
 *          [--no-shell] [--mbufs N] [--nl-rcvbuf BYTES] [--nl-delay-us N]
 */
#include <getopt.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <unistd.h>
#include <net/if.h>
#include <sys/socket.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>

#include <rte_cycles.h>
#include <rte_lcore.h>
#include <rte_launch.h>
#include <rte_errno.h>
#include <rte_hash.h>
#include <rte_jhash.h>
#include <rte_lpm.h>
#include <rte_rcu_qsbr.h>
#include <rte_meter.h>
#include <rte_spinlock.h>
#include <rte_malloc.h>
#include <rte_stdatomic.h>
#include <rte_telemetry.h>
#include <rte_pdump.h>
#include <cmdline.h>
#include <cmdline_parse.h>
#include <cmdline_parse_string.h>
#include "cap.h"

#define NB_WIRE     2
#define TAP(w)      ((uint16_t)((w) + NB_WIRE))
#define NB_PORTS    (2 * NB_WIRE)
#define MAX_Q       4
#define BURST       32
#define MAX_NH      256
#define MAX_ROUTES  256
#define NEIGH_MAX   1024
#define PEND_MAX    16
#define PEND_PKTS   4
#define TAP_POLL_EVERY 8      /* a tap Rx poll is a readv() syscall */
#define HIST_N      24

enum { C_ARP, C_ICMP, C_OTHER, C_NUM };
static const char *cls_name[C_NUM] = { "arp", "icmp", "other" };

/* ---------------- shared state ----------------------------------------- */
static uint16_t nq = 1;                          /* queues = data lcores */
static RTE_ATOMIC(uint32_t) my_ip[NB_WIRE];      /* network order */
static struct rte_ether_addr my_mac[NB_WIRE];
static unsigned int tap_ifindex[NB_WIRE];
static RTE_ATOMIC(bool) copp_on = true;
static volatile bool stop_workers, stop_nl;
static bool nl_register = true;             /* false with --pdump */
static int nl_rcvbuf;                       /* --nl-rcvbuf: 0 = kernel default */
static unsigned int nl_delay_us;            /* --nl-delay-us: simulate a slow sync thread */
static struct rte_mempool *pool;

/* routes: LPM next_hop is an index into nh_tbl */
struct nexthop { uint16_t port; rte_be32_t gw; };   /* gw 0 = connected */
static struct nexthop nh_tbl[MAX_NH];
static bool nh_used[MAX_NH];
struct route { uint32_t prefix; uint8_t depth; uint32_t nh; bool used; bool stale; char src[8]; };
static struct route routes[MAX_ROUTES];
static rte_spinlock_t rt_lock = RTE_SPINLOCK_INITIALIZER;   /* writers only */
static struct rte_lpm *lpm;
static struct rte_rcu_qsbr *qsv;

/* neighbours: hash ip -> &neigh_tbl[i]; mac is published with one atomic store */
struct neigh { RTE_ATOMIC(uint64_t) mac; uint16_t port; rte_be32_t ip; };
static struct neigh neigh_tbl[NEIGH_MAX];
static RTE_ATOMIC(uint32_t) neigh_next;
static rte_spinlock_t neigh_lock = RTE_SPINLOCK_INITIALIZER; /* creators only */
static struct rte_hash *neigh_hash;

/* CoPP profiles (shared, read-only) and the ICMP-error rate limit */
static struct rte_meter_srtcm_profile copp_prof[C_NUM], icmperr_prof;
static struct rte_meter_srtcm_params copp_par[C_NUM] = {
	/* ARP: 6000 B/s = ~143 42-byte ARP frames/s (~100/s if padded to 60 B);
	 * color-blind srTCM drops only red, so a burst of CBS+EBS = 2400 B
	 * (~57 ARP frames) passes on top. Per lcore: N lcores punt N x CIR. */
	[C_ARP]   = { .cir = 6000,    .cbs = 1200,  .ebs = 1200 },
	[C_ICMP]  = { .cir = 20000,   .cbs = 4000,  .ebs = 4000 },
	[C_OTHER] = { .cir = 1000000, .cbs = 65536, .ebs = 65536 },
};

/* ---------------- per-lcore state -------------------------------------- */
struct pend {                     /* packets waiting for ARP resolution */
	rte_be32_t ip;
	uint16_t port, n;
	struct rte_mbuf *m[PEND_PKTS];
	uint64_t t_first, t_arp;
	bool used;
};

struct txq { uint16_t n; struct rte_mbuf *m[2 * BURST]; };

struct wstats {
	uint64_t rx_wire, rx_tap, fwd, tx_drop, l2_other, bad_ip, ttl_exceeded, no_route;
	uint64_t icmp_err_sent, icmp_err_limited, punt[C_NUM], copp_drop[C_NUM];
	uint64_t neigh_learn, arp_req, pend_queued, pend_flushed, pend_timeout;
	uint64_t pend_overflow, cyc_tap, cyc_proc, pkts_proc, hist[HIST_N];
	uint64_t flowmask;            /* UDP sport 10000..10063 seen here (stage 4) */
	uint64_t l2_mcast_drop;       /* unicast IP that came as L2 bcast/mcast */
	uint64_t neigh_full;          /* new neighbour refused: table full */
};

struct worker {
	unsigned int lcore;
	uint16_t q;
	struct wstats st;
	struct rte_meter_srtcm copp[C_NUM], icmperr;   /* meters are per lcore */
	struct pend pend[PEND_MAX];
	struct txq tx[NB_PORTS];
} __rte_cache_aligned;
static struct worker workers[MAX_Q];

/* ================ neighbours =========================================== */
static const struct rte_ether_addr bcast = {{ 0xff, 0xff, 0xff, 0xff, 0xff, 0xff }};
static const struct rte_ether_addr zero_mac;

static inline uint64_t
mac_to_u64(const struct rte_ether_addr *a)
{
	uint64_t v = 0;

	memcpy(&v, a->addr_bytes, RTE_ETHER_ADDR_LEN);
	return v | (1ULL << 63);        /* bit 63 = "resolved" */
}

static inline bool
neigh_lookup(rte_be32_t ip, struct rte_ether_addr *out)
{
	void *d;
	uint64_t v;

	if (rte_hash_lookup_data(neigh_hash, &ip, &d) < 0)
		return false;
	v = rte_atomic_load_explicit(&((struct neigh *)d)->mac, rte_memory_order_acquire);
	if (v == 0)
		return false;
	memcpy(out->addr_bytes, &v, RTE_ETHER_ADDR_LEN);
	return true;
}

/* Refresh a known neighbour, or (only when create is true) add a new one.
 * The table is bounded (NEIGH_MAX) and, in this teaching router, never
 * ages: a slot once taken stays taken. That is why callers must be picky
 * about whom they create entries for (see the ARP glean in route_one()). */
static void
neigh_learn(struct wstats *st, rte_be32_t ip, const struct rte_ether_addr *mac,
	    uint16_t port, bool create, bool verbose)
{
	struct neigh *n;
	void *d;
	uint32_t i;
	char ip_s[16], mac_s[RTE_ETHER_ADDR_FMT_SIZE];

	if (ip == 0 || rte_is_zero_ether_addr(mac))
		return;
	if (rte_hash_lookup_data(neigh_hash, &ip, &d) >= 0) {
		n = d;
		rte_atomic_store_explicit(&n->mac, mac_to_u64(mac), rte_memory_order_release);
		return;
	}
	if (!create)
		return;
	/* Creating is the slow path, so creators take a lock: without it two
	 * lcores (stage 4) learning the same new IP at once would both take a
	 * slot, and the loser's slot would be orphaned. Readers stay lock-free. */
	rte_spinlock_lock(&neigh_lock);
	if (rte_hash_lookup_data(neigh_hash, &ip, &d) >= 0) {   /* lost the race */
		rte_spinlock_unlock(&neigh_lock);
		return;
	}
	i = rte_atomic_load_explicit(&neigh_next, rte_memory_order_relaxed);
	if (i >= NEIGH_MAX) {
		rte_spinlock_unlock(&neigh_lock);
		if (st)
			st->neigh_full++;
		return;
	}
	n = &neigh_tbl[i];
	n->ip = ip;
	n->port = port;
	rte_atomic_store_explicit(&n->mac, mac_to_u64(mac), rte_memory_order_release);
	/* lock-free readers see either no key or a fully written entry */
	if (rte_hash_add_key_data(neigh_hash, &ip, n) < 0) {
		rte_spinlock_unlock(&neigh_lock);
		return;
	}
	rte_atomic_store_explicit(&neigh_next, i + 1, rte_memory_order_release);
	rte_spinlock_unlock(&neigh_lock);
	if (st)
		st->neigh_learn++;
	if (verbose) {
		rte_ether_format_addr(mac_s, sizeof(mac_s), mac);
		printf("[neigh] %s is at %s on port %u\n", cap_ipstr(ip, ip_s), mac_s, port);
		fflush(stdout);
	}
}

/* ================ transmit helpers ===================================== */
static inline void
tx_enqueue(struct worker *wk, uint16_t port, struct rte_mbuf *m)
{
	struct txq *t = &wk->tx[port];

	if (t->n == RTE_DIM(t->m)) {
		rte_pktmbuf_free(m);
		wk->st.tx_drop++;
		return;
	}
	t->m[t->n++] = m;
}

static void
tx_flush(struct worker *wk)
{
	uint16_t p, sent;

	for (p = 0; p < NB_PORTS; p++) {
		struct txq *t = &wk->tx[p];
		uint64_t t0;

		if (t->n == 0)
			continue;
		t0 = rte_rdtsc();
		sent = rte_eth_tx_burst(p, wk->q, t->m, t->n);
		if (p >= NB_WIRE)                  /* a tap Tx is a writev() each */
			wk->st.cyc_tap += rte_rdtsc() - t0;
		wk->st.tx_drop += t->n - sent;
		while (sent < t->n)
			rte_pktmbuf_free(t->m[sent++]);
		t->n = 0;
	}
}

static void
send_arp_request(struct worker *wk, uint16_t port, rte_be32_t tip)
{
	struct rte_mbuf *m = rte_pktmbuf_alloc(pool);

	if (m == NULL)
		return;
	cap_build_arp(m, RTE_ARP_OP_REQUEST, &bcast, &my_mac[port],
		      rte_atomic_load_explicit(&my_ip[port], rte_memory_order_relaxed),
		      &zero_mac, tip);
	tx_enqueue(wk, port, m);
	wk->st.arp_req++;
}

/* ICMP error (RFC 792/1812): IP header + 8 bytes of the offending packet,
 * sent back out the port it came in on, rate-limited by a meter. */
static void
icmp_error(struct worker *wk, struct rte_mbuf *orig, uint8_t type, uint8_t code)
{
	struct rte_ether_hdr *oeth = rte_pktmbuf_mtod(orig, struct rte_ether_hdr *);
	struct rte_ipv4_hdr *oip = (struct rte_ipv4_hdr *)(oeth + 1);
	uint16_t in = orig->port, qlen, olen;
	struct rte_ether_hdr *eth;
	struct rte_ipv4_hdr *ip;
	struct rte_icmp_hdr *icmp;
	struct rte_mbuf *m;

	/* RFC 1812 4.3.2.7: no ICMP error about a non-initial fragment (there
	 * is no transport header to quote, and the first fragment already
	 * caused one) ... */
	if ((rte_be_to_cpu_16(oip->fragment_offset) & RTE_IPV4_HDR_OFFSET_MASK) != 0)
		return;
	/* ... nor to a source that is not one unicast host: 0.0.0.0,
	 * 255.255.255.255, multicast/class E, or loopback */
	{
		uint32_t s = rte_be_to_cpu_32(oip->src_addr);

		if (s == 0 || s == 0xffffffff || (s >> 28) >= 0xe || (s >> 24) == 127)
			return;
	}
	/* never answer an ICMP error with an ICMP error. Only read the ICMP
	 * type if the packet really carries an ICMP header: route_one() checked
	 * the IP header, not that 8 bytes of L4 follow it. */
	if (oip->next_proto_id == IPPROTO_ICMP) {
		uint16_t oihl = rte_ipv4_hdr_len(oip);
		struct rte_icmp_hdr *oi = (struct rte_icmp_hdr *)((char *)oip + oihl);

		if (rte_be_to_cpu_16(oip->total_length) < oihl + 8 ||
		    rte_pktmbuf_data_len(orig) < sizeof(*oeth) + oihl + 8 ||
		    oi->icmp_type != RTE_ICMP_TYPE_ECHO_REQUEST)
			return;
	}
	if (in >= NB_WIRE ||
	    rte_meter_srtcm_color_blind_check(&wk->icmperr, &icmperr_prof,
					      rte_rdtsc(), 64) == RTE_COLOR_RED) {
		wk->st.icmp_err_limited++;
		return;
	}
	m = rte_pktmbuf_alloc(pool);
	if (m == NULL)
		return;
	olen = rte_ipv4_hdr_len(oip) + 8;
	if (olen > rte_be_to_cpu_16(oip->total_length))
		olen = rte_be_to_cpu_16(oip->total_length);
	qlen = sizeof(*ip) + sizeof(*icmp) + olen;
	eth = (struct rte_ether_hdr *)rte_pktmbuf_append(m, sizeof(*eth) + qlen);
	ip = (struct rte_ipv4_hdr *)(eth + 1);
	icmp = (struct rte_icmp_hdr *)(ip + 1);
	eth->dst_addr = oeth->src_addr;
	eth->src_addr = my_mac[in];
	eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);
	memset(ip, 0, sizeof(*ip));
	ip->version_ihl = RTE_IPV4_VHL_DEF;
	ip->type_of_service = 0xc0;                   /* internetwork control */
	ip->total_length = rte_cpu_to_be_16(qlen);
	ip->time_to_live = 64;
	ip->next_proto_id = IPPROTO_ICMP;
	ip->src_addr = rte_atomic_load_explicit(&my_ip[in], rte_memory_order_relaxed);
	ip->dst_addr = oip->src_addr;
	ip->hdr_checksum = rte_ipv4_cksum(ip);
	memset(icmp, 0, sizeof(*icmp));
	icmp->icmp_type = type;
	icmp->icmp_code = code;
	memcpy(icmp + 1, oip, olen);
	icmp->icmp_cksum = ~rte_raw_cksum(icmp, sizeof(*icmp) + olen);
	tx_enqueue(wk, in, m);
	wk->st.icmp_err_sent++;
}

/* ================ unresolved next hops ================================= */
static void
pend_add(struct worker *wk, rte_be32_t nhip, uint16_t port, struct rte_mbuf *m)
{
	struct pend *p, *free_slot = NULL;
	unsigned int i;

	for (i = 0; i < PEND_MAX; i++) {
		p = &wk->pend[i];
		if (p->used && p->ip == nhip)
			goto found;
		if (!p->used && free_slot == NULL)
			free_slot = p;
	}
	if (free_slot == NULL)
		goto overflow;
	p = free_slot;
	memset(p, 0, sizeof(*p));
	p->used = true;
	p->ip = nhip;
	p->port = port;
	p->t_first = p->t_arp = rte_get_timer_cycles();
	send_arp_request(wk, port, nhip);
found:
	if (p->n == PEND_PKTS)
		goto overflow;
	p->m[p->n++] = m;
	wk->st.pend_queued++;
	return;
overflow:
	wk->st.pend_overflow++;
	rte_pktmbuf_free(m);
}

static void
pend_check(struct worker *wk, uint64_t now)
{
	uint64_t hz = rte_get_timer_hz();
	struct rte_ether_addr mac;
	unsigned int i, k;

	for (i = 0; i < PEND_MAX; i++) {
		struct pend *p = &wk->pend[i];

		if (!p->used)
			continue;
		if (neigh_lookup(p->ip, &mac)) {          /* resolved: flush */
			for (k = 0; k < p->n; k++) {
				struct rte_ether_hdr *eth =
					rte_pktmbuf_mtod(p->m[k], struct rte_ether_hdr *);
				eth->dst_addr = mac;
				eth->src_addr = my_mac[p->port];
				tx_enqueue(wk, p->port, p->m[k]);
			}
			wk->st.pend_flushed += p->n;
			wk->st.fwd += p->n;
			p->used = false;
		} else if (now - p->t_first > hz) {      /* 1 s: give up */
			if (p->n)
				icmp_error(wk, p->m[0], RTE_ICMP_TYPE_DEST_UNREACHABLE,
					   RTE_ICMP_CODE_UNREACH_HOST);
			for (k = 0; k < p->n; k++)
				rte_pktmbuf_free(p->m[k]);
			wk->st.pend_timeout += p->n;
			p->used = false;
		} else if (now - p->t_arp > hz / 4) {    /* retry ARP every 250 ms */
			send_arp_request(wk, p->port, p->ip);
			p->t_arp = now;
		}
	}
}

/* ================ the fast path ======================================== */
static inline void
punt(struct worker *wk, uint16_t wire, struct rte_mbuf *m, int cls)
{
	if (rte_atomic_load_explicit(&copp_on, rte_memory_order_relaxed) &&
	    rte_meter_srtcm_color_blind_check(&wk->copp[cls], &copp_prof[cls],
			rte_rdtsc(), rte_pktmbuf_pkt_len(m)) == RTE_COLOR_RED) {
		wk->st.copp_drop[cls]++;
		rte_pktmbuf_free(m);
		return;
	}
	wk->st.punt[cls]++;
	tx_enqueue(wk, TAP(wire), m);
}

/* Is ip inside a connected (gateway-less) route out of this wire port?
 * Called from the data path, i.e. inside the lcore's RCU read side. */
static inline bool
on_link(rte_be32_t ip, uint16_t wire)
{
	uint32_t nhid;

	if (ip == 0 || rte_lpm_lookup(lpm, rte_be_to_cpu_32(ip), &nhid) != 0)
		return false;
	return nh_tbl[nhid].port == wire && nh_tbl[nhid].gw == 0;
}

static inline bool
is_for_me(rte_be32_t dst)
{
	uint32_t h = rte_be_to_cpu_32(dst);
	unsigned int w;

	if (h == 0xffffffff || (h >> 28) == 0xe)           /* bcast, multicast */
		return true;
	for (w = 0; w < NB_WIRE; w++)
		if (dst == rte_atomic_load_explicit(&my_ip[w], rte_memory_order_relaxed))
			return true;
	return false;
}

static void
route_one(struct worker *wk, uint16_t wire, struct rte_mbuf *m)
{
	struct rte_ether_hdr *eth = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);
	uint16_t et = rte_be_to_cpu_16(eth->ether_type);
	struct rte_ipv4_hdr *ip;
	struct rte_ether_addr mac;
	struct nexthop nh;
	uint32_t nhid;
	uint16_t ihl, old_w, new_w;
	rte_be32_t nhip;

	/* 0. L2: a router only takes frames addressed to it (or bcast/mcast) */
	if (unlikely(!rte_is_same_ether_addr(&eth->dst_addr, &my_mac[wire]) &&
		     !rte_is_multicast_ether_addr(&eth->dst_addr))) {
		wk->st.l2_other++;
		rte_pktmbuf_free(m);
		return;
	}
	if (et == RTE_ETHER_TYPE_ARP) {
		struct rte_arp_hdr *arp = (struct rte_arp_hdr *)(eth + 1);

		/* Glean, RFC 826 style: any ARP may refresh a sender we already
		 * know, but a NEW entry is created only when the ARP is addressed
		 * to us (a request for our IP, or a reply to our request) and the
		 * sender is on this port's connected subnet. Otherwise an ARP
		 * flood with random sender IPs (or plain chatter between other
		 * hosts) would fill the never-aging 1024-slot table for good. */
		if (rte_pktmbuf_data_len(m) >= sizeof(*eth) + sizeof(*arp)) {
			rte_be32_t sip = arp->arp_data.arp_sip;
			bool create = arp->arp_data.arp_tip ==
				rte_atomic_load_explicit(&my_ip[wire], rte_memory_order_relaxed) &&
				on_link(sip, wire);

			neigh_learn(&wk->st, sip, &arp->arp_data.arp_sha, wire, create, true);
		}
		punt(wk, wire, m, C_ARP);          /* the kernel answers ARP */
		return;
	}
	if (et != RTE_ETHER_TYPE_IPV4) {
		punt(wk, wire, m, C_OTHER);
		return;
	}

	/* 1. validate (RFC 1812 5.2.2): length, version, IHL, checksum */
	ip = (struct rte_ipv4_hdr *)(eth + 1);
	if (rte_pktmbuf_data_len(m) < sizeof(*eth) + sizeof(*ip) ||
	    (ip->version_ihl >> 4) != 4 ||
	    (ihl = rte_ipv4_hdr_len(ip)) < sizeof(*ip) ||
	    rte_pktmbuf_data_len(m) < sizeof(*eth) + ihl ||
	    rte_be_to_cpu_16(ip->total_length) < ihl ||
	    rte_pktmbuf_pkt_len(m) < sizeof(*eth) + rte_be_to_cpu_16(ip->total_length) ||
	    rte_raw_cksum(ip, ihl) != 0xffff) {
		wk->st.bad_ip++;
		rte_pktmbuf_free(m);
		return;
	}

	/* 2. for the router itself (or broadcast/multicast): the kernel's job */
	if (is_for_me(ip->dst_addr)) {
		punt(wk, wire, m, ip->next_proto_id == IPPROTO_ICMP ? C_ICMP : C_OTHER);
		return;
	}

	/* RFC 1812 4.2.2.11 / 5.3.4: a unicast IP packet that arrived as a
	 * link-layer broadcast or multicast is not forwarded */
	if (unlikely(rte_is_multicast_ether_addr(&eth->dst_addr))) {
		wk->st.l2_mcast_drop++;
		rte_pktmbuf_free(m);
		return;
	}

	/* stage 4 instrumentation: which lcore sees which test flow
	 * (only if the UDP header is really there) */
	if (ip->next_proto_id == IPPROTO_UDP &&
	    rte_be_to_cpu_16(ip->total_length) >= ihl + 8 &&
	    rte_pktmbuf_data_len(m) >= sizeof(*eth) + ihl + 8) {
		struct rte_udp_hdr *u = (struct rte_udp_hdr *)((char *)ip + ihl);
		uint16_t sp = rte_be_to_cpu_16(u->src_port) - 10000;

		if (u->dst_port == rte_cpu_to_be_16(9000) && sp < 64)
			wk->st.flowmask |= 1ULL << sp;
	}

	/* 3. TTL: a packet that would leave with TTL 0 dies here */
	if (ip->time_to_live <= 1) {
		icmp_error(wk, m, RTE_ICMP_TYPE_TTL_EXCEEDED, RTE_ICMP_CODE_TTL_EXCEEDED);
		wk->st.ttl_exceeded++;
		rte_pktmbuf_free(m);
		return;
	}

	/* 4. longest-prefix match (ch18); nh_tbl[] is RCU-protected */
	if (rte_lpm_lookup(lpm, rte_be_to_cpu_32(ip->dst_addr), &nhid) != 0) {
		icmp_error(wk, m, RTE_ICMP_TYPE_DEST_UNREACHABLE, RTE_ICMP_CODE_UNREACH_NET);
		wk->st.no_route++;
		rte_pktmbuf_free(m);
		return;
	}
	nh = nh_tbl[nhid];
	nhip = nh.gw ? nh.gw : ip->dst_addr;

	/* 5. TTL-- and RFC 1624: TTL shares a 16-bit word with the protocol */
	memcpy(&old_w, &ip->time_to_live, 2);
	ip->time_to_live--;
	memcpy(&new_w, &ip->time_to_live, 2);
	ip->hdr_checksum = cap_cksum_adjust(ip->hdr_checksum, old_w, new_w);

	/* 6. neighbour: rewrite MACs, or park the packet until ARP answers */
	if (!neigh_lookup(nhip, &mac)) {
		pend_add(wk, nhip, nh.port, m);
		return;
	}
	eth->dst_addr = mac;
	eth->src_addr = my_mac[nh.port];
	tx_enqueue(wk, nh.port, m);
	wk->st.fwd++;
}

static int
worker_main(void *arg)
{
	struct worker *wk = arg;
	struct rte_mbuf *pk[BURST];
	uint64_t next_pend = 0, hz = rte_get_timer_hz(), iter = 0;
	unsigned int tid = wk->q, c;
	uint16_t w, n, i;

	for (c = 0; c < C_NUM; c++)
		rte_meter_srtcm_config(&wk->copp[c], &copp_prof[c]);
	rte_meter_srtcm_config(&wk->icmperr, &icmperr_prof);
	rte_rcu_qsbr_thread_register(qsv, tid);
	rte_rcu_qsbr_thread_online(qsv, tid);

	while (!stop_workers) {
		uint64_t now;

		for (w = 0; w < NB_WIRE; w++) {
			uint64_t t0, cyc;

			n = rte_eth_rx_burst(w, wk->q, pk, BURST);
			if (n == 0)
				continue;
			t0 = rte_rdtsc();
			for (i = 0; i < n; i++)
				route_one(wk, w, pk[i]);
			cyc = (rte_rdtsc() - t0) / n;
			wk->st.cyc_proc += cyc * n;
			wk->st.pkts_proc += n;
			wk->st.hist[cyc ? RTE_MIN(63 - __builtin_clzll(cyc), HIST_N - 1) : 0]++;
			wk->st.rx_wire += n;
		}
		/* exception path, kernel -> wire: inject unchanged */
		if ((++iter % TAP_POLL_EVERY) == 0) {
			for (w = 0; w < NB_WIRE; w++) {
				uint64_t t0 = rte_rdtsc();

				n = rte_eth_rx_burst(TAP(w), wk->q, pk, BURST);
				wk->st.cyc_tap += rte_rdtsc() - t0;
				for (i = 0; i < n; i++)
					tx_enqueue(wk, w, pk[i]);
				wk->st.rx_tap += n;
			}
		}
		tx_flush(wk);
		now = rte_get_timer_cycles();
		if (now > next_pend) {
			pend_check(wk, now);
			next_pend = now + hz / 10000;
		}
		/* "I hold no references to routes or next hops right now" */
		rte_rcu_qsbr_quiescent(qsv, tid);
	}
	rte_rcu_qsbr_thread_offline(qsv, tid);
	rte_rcu_qsbr_thread_unregister(qsv, tid);
	return 0;
}

/* ================ route table (control plane) ========================== */
static const char *
route_str(const struct route *r, char *buf, size_t len)
{
	char a[16], g[16];
	rte_be32_t p = rte_cpu_to_be_32(r->prefix);
	const struct nexthop *nh = &nh_tbl[r->nh];

	if (nh->gw)
		snprintf(buf, len, "%s/%u via %s port %u (%s)", cap_ipstr(p, a), r->depth,
			 cap_ipstr(nh->gw, g), nh->port, r->src);
	else
		snprintf(buf, len, "%s/%u dev port %u (%s)", cap_ipstr(p, a), r->depth,
			 nh->port, r->src);
	return buf;
}

/* add or replace prefix/depth -> (port, gw). Writers: main before start,
 * then only the netlink thread (and the shell never). */
static int
route_add(uint32_t prefix, uint8_t depth, uint16_t port, rte_be32_t gw, const char *src)
{
	uint32_t nh, old_nh = UINT32_MAX, i, slot = UINT32_MAX;
	char buf[96];
	int ret;

	prefix &= depth ? ~0u << (32 - depth) : 0;
	rte_spinlock_lock(&rt_lock);
	for (nh = 0; nh < MAX_NH && nh_used[nh]; nh++)
		;
	for (i = 0; i < MAX_ROUTES; i++) {
		if (routes[i].used && routes[i].prefix == prefix && routes[i].depth == depth)
			slot = i, old_nh = routes[i].nh;
		else if (!routes[i].used && slot == UINT32_MAX)
			slot = i;
	}
	if (nh == MAX_NH || slot == UINT32_MAX) {
		rte_spinlock_unlock(&rt_lock);
		return -ENOSPC;
	}
	nh_tbl[nh] = (struct nexthop){ port, gw };
	nh_used[nh] = true;
	/* Publish order: the next hop must be visible before the LPM entry
	 * that points at it. rte_lpm_add() uses release stores for new tbl24
	 * entries, but RELAXED stores when it writes into an existing tbl8
	 * group (lib/lpm/rte_lpm.c: add_depth_small(), add_depth_big()), and
	 * nh_tbl[] is a plain store, so on a weakly ordered
	 * CPU (Arm, POWER) a reader could see the new index first and read a
	 * stale next hop. The release fence orders them (free on x86). Readers
	 * need no fence: nh_tbl[nhid] depends on the nhid they loaded. */
	rte_atomic_thread_fence(rte_memory_order_release);
	ret = rte_lpm_add(lpm, prefix, depth, nh);   /* readers see old or new nh */
	if (ret == 0) {
		routes[slot] = (struct route){ prefix, depth, nh, true, false, "" };
		snprintf(routes[slot].src, sizeof(routes[slot].src), "%s", src);
	} else {
		nh_used[nh] = false;
	}
	rte_spinlock_unlock(&rt_lock);
	if (ret == 0 && old_nh != UINT32_MAX) {
		/* a reader may still hold old_nh: wait one grace period */
		rte_rcu_qsbr_synchronize(qsv, RTE_QSBR_THRID_INVALID);
		nh_used[old_nh] = false;
	}
	if (ret == 0) {
		printf("[route] add %s\n", route_str(&routes[slot], buf, sizeof(buf)));
		fflush(stdout);
	}
	return ret;
}

static int
route_del(uint32_t prefix, uint8_t depth)
{
	uint32_t i, nh = UINT32_MAX;
	uint64_t t0;
	char buf[96];
	int ret = -ENOENT;

	rte_spinlock_lock(&rt_lock);
	for (i = 0; i < MAX_ROUTES; i++)
		if (routes[i].used && routes[i].prefix == prefix && routes[i].depth == depth)
			break;
	if (i < MAX_ROUTES) {
		ret = rte_lpm_delete(lpm, prefix, depth);
		route_str(&routes[i], buf, sizeof(buf));
		nh = routes[i].nh;
		routes[i].used = false;
	}
	rte_spinlock_unlock(&rt_lock);
	if (nh == UINT32_MAX)
		return ret;
	/* the classic RCU sequence: unlink, wait for readers, then free */
	t0 = rte_rdtsc();
	rte_rcu_qsbr_synchronize(qsv, RTE_QSBR_THRID_INVALID);
	nh_used[nh] = false;
	printf("[route] del %s; next hop %u freed after a %.1f us grace period\n", buf, nh,
	       (double)(rte_rdtsc() - t0) * 1e6 / rte_get_tsc_hz());
	fflush(stdout);
	return ret;
}

/* ================ netlink sync thread =================================== */
static int
oif_to_wire(int oif)
{
	unsigned int w;

	for (w = 0; w < NB_WIRE; w++)
		if (tap_ifindex[w] && (int)tap_ifindex[w] == oif)
			return w;
	return -1;
}

static void
nl_handle(struct nlmsghdr *h)
{
	struct rtmsg *rt = NLMSG_DATA(h);
	struct rtattr *a;
	int len = RTM_PAYLOAD(h), oif = -1, w;
	rte_be32_t dst = 0, gw = 0;
	uint32_t table = rt->rtm_table;

	if (rt->rtm_family != AF_INET)
		return;
	for (a = RTM_RTA(rt); RTA_OK(a, len); a = RTA_NEXT(a, len)) {
		switch (a->rta_type) {
		case RTA_DST:     memcpy(&dst, RTA_DATA(a), 4); break;
		case RTA_GATEWAY: memcpy(&gw, RTA_DATA(a), 4); break;
		case RTA_OIF:     memcpy(&oif, RTA_DATA(a), 4); break;
		case RTA_TABLE:   memcpy(&table, RTA_DATA(a), 4); break;
		}
	}
	/* only unicast routes of the main table that point at one of our taps */
	if (table != RT_TABLE_MAIN || rt->rtm_type != RTN_UNICAST ||
	    (w = oif_to_wire(oif)) < 0)
		return;
	if (h->nlmsg_type == RTM_NEWROUTE)
		route_add(rte_be_to_cpu_32(dst), rt->rtm_dst_len, w, gw, "kernel");
	else
		route_del(rte_be_to_cpu_32(dst), rt->rtm_dst_len);
}

/* Resync after a netlink overrun: mark every route learned from the kernel,
 * dump, let the dump clear the mark (route_add rewrites the entry), and at
 * NLMSG_DONE delete whatever is still marked: the kernel no longer has it. */
static void
routes_mark_stale(void)
{
	unsigned int i;

	rte_spinlock_lock(&rt_lock);
	for (i = 0; i < MAX_ROUTES; i++)
		routes[i].stale = routes[i].used && strcmp(routes[i].src, "kernel") == 0;
	rte_spinlock_unlock(&rt_lock);
}

static unsigned int
routes_sweep_stale(void)
{
	unsigned int i, n = 0;

	for (i = 0; i < MAX_ROUTES; i++) {
		uint32_t prefix = 0;
		uint8_t depth = 0;
		bool del;

		rte_spinlock_lock(&rt_lock);
		del = routes[i].used && routes[i].stale;
		if (del)
			prefix = routes[i].prefix, depth = routes[i].depth;
		rte_spinlock_unlock(&rt_lock);
		if (del && route_del(prefix, depth) == 0)   /* waits a grace period */
			n++;
	}
	return n;
}

/* Full sync from the kernel on a separate, unsubscribed socket: mark the
 * kernel routes stale, dump the main table, then delete what the dump did
 * not mention. Used at start-up and after every overrun of the event
 * socket. A dump on its own socket cannot be starved by a flood of events
 * (on the event socket, a paused dump and a full buffer can stall). Returns
 * the number of stale routes deleted, or -1 if the dump failed. */
static int
nl_dump(void)
{
	struct { struct nlmsghdr h; struct rtmsg r; } req = {
		.h = { .nlmsg_len = NLMSG_LENGTH(sizeof(struct rtmsg)),
		       .nlmsg_type = RTM_GETROUTE,
		       .nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP, .nlmsg_seq = 1 },
		.r = { .rtm_family = AF_INET },
	};
	struct timeval tmo = { .tv_sec = 1 };
	char buf[16384];
	bool done = false, fail = false;
	int fd, n;

	fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
	if (fd < 0)
		return -1;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tmo, sizeof(tmo));
	routes_mark_stale();
	if (send(fd, &req, req.h.nlmsg_len, 0) < 0) {
		close(fd);
		return -1;
	}
	while (!done && !fail && (n = recv(fd, buf, sizeof(buf), 0)) > 0) {
		struct nlmsghdr *h;

		for (h = (struct nlmsghdr *)buf; NLMSG_OK(h, (unsigned int)n);
		     h = NLMSG_NEXT(h, n)) {
			if (h->nlmsg_type == RTM_NEWROUTE)
				nl_handle(h);
			else if (h->nlmsg_type == NLMSG_DONE)
				done = true;
			else if (h->nlmsg_type == NLMSG_ERROR)
				fail = true;
		}
	}
	close(fd);
	/* a failed dump leaves the marks; the next sync retries */
	return done ? (int)routes_sweep_stale() : -1;
}

static void *
nl_main(void *arg __rte_unused)
{
	struct sockaddr_nl sa = { .nl_family = AF_NETLINK, .nl_groups = RTMGRP_IPV4_ROUTE };
	char buf[16384];
	unsigned int overruns = 0;
	int fd;

	/* A registered non-EAL thread gets an lcore id, so it may use mempool
	 * caches and APIs that need rte_lcore_id(). The price: registering
	 * calls rte_mp_disable(), and from then on the primary refuses every
	 * secondary process (dpdk-dumpcap, dpdk-proc-info). This thread needs
	 * no lcore id (LPM writes and rte_rcu_qsbr_synchronize work without
	 * one), so with --pdump we skip the registration. */
	if (nl_register) {
		if (rte_thread_register() != 0)
			printf("[nl] rte_thread_register failed: %s\n", rte_strerror(rte_errno));
		else
			printf("[nl] netlink sync thread registered as lcore %u "
			       "(multi-process is now disabled)\n", rte_lcore_id());
	} else {
		printf("[nl] netlink sync thread NOT registered (keeps multi-process for dumpcap)\n");
	}
	fflush(stdout);

	fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
	if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		perror("[nl] netlink");
		return NULL;
	}
	/* a small receive buffer makes overruns easy to provoke (test T8) */
	if (nl_rcvbuf > 0 &&
	    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &nl_rcvbuf, sizeof(nl_rcvbuf)) < 0)
		perror("[nl] SO_RCVBUF");
	/* subscribe first, then dump: no event can fall between the two */
	if (nl_dump() < 0)
		printf("[nl] initial route dump failed\n");
	while (!stop_nl) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		struct nlmsghdr *h;
		int n = recv(fd, buf, sizeof(buf), MSG_DONTWAIT);

		if (n < 0 && errno == ENOBUFS) {
			/* The kernel dropped route events: our socket buffer
			 * was full. The LPM may now miss adds AND deletes.
			 * While the queue stays non-empty the kernel drops
			 * more without reporting ENOBUFS again, so first
			 * drain the queue, then resync from a full dump. */
			overruns++;
			continue;
		}
		if (n < 0) {                            /* EAGAIN: queue empty */
			if (overruns != 0) {
				int del = nl_dump();

				printf("[nl] netlink overrun (ENOBUFS x%u): %s, %d stale "
				       "route(s) deleted\n", overruns, del < 0 ?
				       "resync dump FAILED" : "resynced from a full dump",
				       del < 0 ? 0 : del);
				fflush(stdout);
				overruns = del < 0;             /* failed: retry */
			} else {
				poll(&pfd, 1, 100);
			}
			continue;
		}
		/* events queued behind the loss are replayed in order */
		for (h = (struct nlmsghdr *)buf; NLMSG_OK(h, (unsigned int)n);
		     h = NLMSG_NEXT(h, n)) {
			if (h->nlmsg_type == RTM_NEWROUTE || h->nlmsg_type == RTM_DELROUTE)
				nl_handle(h);
			if (nl_delay_us)                /* test T8 only */
				usleep(nl_delay_us);
		}
	}
	close(fd);
	if (nl_register)
		rte_thread_unregister();
	return NULL;
}

/* ================ statistics, telemetry, shell ========================= */
static void
sum_stats(struct wstats *t)
{
	unsigned int q, k;

	memset(t, 0, sizeof(*t));
	for (q = 0; q < nq; q++) {
		const uint64_t *s = (const uint64_t *)&workers[q].st;
		uint64_t *d = (uint64_t *)t;

		for (k = 0; k < sizeof(*t) / sizeof(uint64_t); k++)
			d[k] += s[k];
	}
}

/* hist[b] counts bursts whose cycles per packet were in [2^b, 2^(b+1) - 1]:
 * report the bucket's exclusive upper bound 2^(b+1) */
static uint64_t
hist_pct(const struct wstats *t, double pct)
{
	uint64_t tot = 0, acc = 0;
	unsigned int b;

	for (b = 0; b < HIST_N; b++)
		tot += t->hist[b];
	for (b = 0; b < HIST_N && tot; b++) {
		acc += t->hist[b];
		if (acc >= pct * tot)
			return 2ULL << b;
	}
	return 0;
}

static void
print_stats(FILE *f, const char *tag)
{
	struct wstats t;
	unsigned int q;

	sum_stats(&t);
	fprintf(f, "%s rx_wire=%" PRIu64 " fwd=%" PRIu64 " l2_other=%" PRIu64
		" bad_ip=%" PRIu64 " ttl_exceeded=%" PRIu64 " no_route=%" PRIu64
		" icmp_err_sent=%" PRIu64 " tx_drop=%" PRIu64 "\n", tag, t.rx_wire,
		t.fwd, t.l2_other, t.bad_ip, t.ttl_exceeded, t.no_route,
		t.icmp_err_sent, t.tx_drop);
	fprintf(f, "%s punt arp/icmp/other=%" PRIu64 "/%" PRIu64 "/%" PRIu64
		" copp_drop=%" PRIu64 "/%" PRIu64 "/%" PRIu64 " inject=%" PRIu64
		" copp=%s\n", tag, t.punt[0], t.punt[1], t.punt[2], t.copp_drop[0],
		t.copp_drop[1], t.copp_drop[2], t.rx_tap,
		rte_atomic_load_explicit(&copp_on, rte_memory_order_relaxed) ? "on" : "off");
	for (q = 0; q < NB_WIRE; q++) {
		struct rte_eth_stats es;

		/* af_packet: imissed = frames the kernel dropped because this
		 * socket's ring was full (PACKET_STATISTICS tp_drops) */
		if (rte_eth_stats_get(q, &es) == 0)
			fprintf(f, "%s wire%u ipackets=%" PRIu64 " imissed=%" PRIu64
				" opackets=%" PRIu64 "\n", tag, q, es.ipackets,
				es.imissed, es.opackets);
	}
	fprintf(f, "%s neigh_learn=%" PRIu64 " arp_req=%" PRIu64 " pend_queued=%" PRIu64
		" pend_flushed=%" PRIu64 " pend_timeout=%" PRIu64 " pend_overflow=%" PRIu64
		" neigh_full=%" PRIu64 " l2_mcast_drop=%" PRIu64 "\n", tag, t.neigh_learn,
		t.arp_req, t.pend_queued, t.pend_flushed, t.pend_timeout, t.pend_overflow,
		t.neigh_full, t.l2_mcast_drop);
	if (nq > 1) {
		for (q = 0; q < nq; q++)
			fprintf(f, "%s lcore%u (queue %u): rx_wire=%" PRIu64 " fwd=%" PRIu64
				" test_flows=%d\n", tag, workers[q].lcore, q,
				workers[q].st.rx_wire, workers[q].st.fwd,
				__builtin_popcountll(workers[q].st.flowmask));
		fprintf(f, "%s test flows seen by more than one lcore: %d\n", tag,
			__builtin_popcountll(workers[0].st.flowmask & workers[1].st.flowmask));
	}
	fflush(f);
}

static int
tel_stats(const char *cmd __rte_unused, const char *p __rte_unused, struct rte_tel_data *d)
{
	struct wstats t;
	unsigned int q, c;
	char name[32];

	sum_stats(&t);
	rte_tel_data_start_dict(d);
	rte_tel_data_add_dict_uint(d, "rx_wire", t.rx_wire);
	rte_tel_data_add_dict_uint(d, "fwd", t.fwd);
	rte_tel_data_add_dict_uint(d, "inject", t.rx_tap);
	rte_tel_data_add_dict_uint(d, "ttl_exceeded", t.ttl_exceeded);
	rte_tel_data_add_dict_uint(d, "no_route", t.no_route);
	rte_tel_data_add_dict_uint(d, "tx_drop", t.tx_drop);
	for (c = 0; c < C_NUM; c++) {
		snprintf(name, sizeof(name), "punt_%s", cls_name[c]);
		rte_tel_data_add_dict_uint(d, name, t.punt[c]);
		snprintf(name, sizeof(name), "copp_drop_%s", cls_name[c]);
		rte_tel_data_add_dict_uint(d, name, t.copp_drop[c]);
	}
	for (q = 0; q < NB_WIRE; q++) {
		struct rte_eth_stats es;

		if (rte_eth_stats_get(q, &es) == 0) {
			snprintf(name, sizeof(name), "wire%u_imissed", q);
			rte_tel_data_add_dict_uint(d, name, es.imissed);
		}
	}
	rte_tel_data_add_dict_uint(d, "cyc_tap", t.cyc_tap);
	rte_tel_data_add_dict_uint(d, "cyc_per_pkt_mean",
				   t.pkts_proc ? t.cyc_proc / t.pkts_proc : 0);
	rte_tel_data_add_dict_uint(d, "cyc_per_pkt_p50", hist_pct(&t, 0.50));
	rte_tel_data_add_dict_uint(d, "cyc_per_pkt_p99", hist_pct(&t, 0.99));
	rte_tel_data_add_dict_uint(d, "tsc_hz", rte_get_tsc_hz());
	rte_tel_data_add_dict_string(d, "copp",
		rte_atomic_load_explicit(&copp_on, rte_memory_order_relaxed) ? "on" : "off");
	for (q = 0; q < nq; q++) {
		struct rte_tel_data *l = rte_tel_data_alloc();

		if (l == NULL)
			continue;
		rte_tel_data_start_dict(l);
		rte_tel_data_add_dict_uint(l, "rx_wire", workers[q].st.rx_wire);
		rte_tel_data_add_dict_uint(l, "fwd", workers[q].st.fwd);
		snprintf(name, sizeof(name), "lcore%u", workers[q].lcore);
		rte_tel_data_add_dict_container(d, name, l, 0);
	}
	return 0;
}

static int
tel_routes(const char *cmd __rte_unused, const char *p __rte_unused, struct rte_tel_data *d)
{
	char buf[96];
	unsigned int i;

	rte_tel_data_start_array(d, RTE_TEL_STRING_VAL);
	rte_spinlock_lock(&rt_lock);
	for (i = 0; i < MAX_ROUTES; i++)
		if (routes[i].used)
			rte_tel_data_add_array_string(d, route_str(&routes[i], buf, sizeof(buf)));
	rte_spinlock_unlock(&rt_lock);
	return 0;
}

static volatile bool shell_quit;
struct cmd_res { cmdline_fixed_string_t w1, w2, w3, w4; };

static void
cmd_show_cb(void *parsed, struct cmdline *cl __rte_unused, void *data __rte_unused)
{
	struct cmd_res *r = parsed;
	char buf[96], a[16], mac_s[RTE_ETHER_ADDR_FMT_SIZE];
	uint32_t i, n;

	if (strcmp(r->w2, "stats") == 0) {
		print_stats(stdout, "[shell]");
	} else if (strcmp(r->w2, "routes") == 0) {
		rte_spinlock_lock(&rt_lock);
		for (i = 0; i < MAX_ROUTES; i++)
			if (routes[i].used)
				printf("[shell] route %s\n", route_str(&routes[i], buf, sizeof(buf)));
		rte_spinlock_unlock(&rt_lock);
	} else {
		n = RTE_MIN(rte_atomic_load_explicit(&neigh_next, rte_memory_order_acquire),
			    (uint32_t)NEIGH_MAX);
		for (i = 0; i < n; i++) {
			struct rte_ether_addr m;
			uint64_t v = rte_atomic_load_explicit(&neigh_tbl[i].mac,
							      rte_memory_order_acquire);

			memcpy(m.addr_bytes, &v, RTE_ETHER_ADDR_LEN);
			rte_ether_format_addr(mac_s, sizeof(mac_s), &m);
			printf("[shell] neigh %s %s port %u\n",
			       cap_ipstr(neigh_tbl[i].ip, a), mac_s, neigh_tbl[i].port);
		}
	}
	fflush(stdout);
}
static cmdline_parse_token_string_t t_show =
	TOKEN_STRING_INITIALIZER(struct cmd_res, w1, "show");
static cmdline_parse_token_string_t t_what =
	TOKEN_STRING_INITIALIZER(struct cmd_res, w2, "stats#neigh#routes");
static cmdline_parse_inst_t cmd_show = {
	.f = cmd_show_cb, .help_str = "show stats|neigh|routes",
	.tokens = { (void *)&t_show, (void *)&t_what, NULL },
};

static void
cmd_copp_cb(void *parsed, struct cmdline *cl __rte_unused, void *data __rte_unused)
{
	struct cmd_res *r = parsed;
	bool on = strcmp(r->w3, "on") == 0;

	rte_atomic_store_explicit(&copp_on, on, rte_memory_order_relaxed);
	printf("[shell] control-plane policing %s\n", on ? "on" : "off");
	fflush(stdout);
}
static cmdline_parse_token_string_t t_set =
	TOKEN_STRING_INITIALIZER(struct cmd_res, w1, "set");
static cmdline_parse_token_string_t t_copp =
	TOKEN_STRING_INITIALIZER(struct cmd_res, w2, "copp");
static cmdline_parse_token_string_t t_onoff =
	TOKEN_STRING_INITIALIZER(struct cmd_res, w3, "on#off");
static cmdline_parse_inst_t cmd_copp = {
	.f = cmd_copp_cb, .help_str = "set copp on|off",
	.tokens = { (void *)&t_set, (void *)&t_copp, (void *)&t_onoff, NULL },
};

static void
cmd_setip_cb(void *parsed, struct cmdline *cl __rte_unused, void *data __rte_unused)
{
	struct cmd_res *r = parsed;
	unsigned int w = atoi(r->w3);
	rte_be32_t a;

	if (w >= NB_WIRE || inet_pton(AF_INET, r->w4, &a) != 1) {
		printf("[shell] usage: set ip <0|1> <a.b.c.d>\n");
	} else {
		rte_atomic_store_explicit(&my_ip[w], a, rte_memory_order_relaxed);
		printf("[shell] port %u address is now %s (also give it to the tap!)\n",
		       w, r->w4);
	}
	fflush(stdout);
}
static cmdline_parse_token_string_t t_ip =
	TOKEN_STRING_INITIALIZER(struct cmd_res, w2, "ip");
static cmdline_parse_token_string_t t_any3 =
	TOKEN_STRING_INITIALIZER(struct cmd_res, w3, NULL);
static cmdline_parse_token_string_t t_any4 =
	TOKEN_STRING_INITIALIZER(struct cmd_res, w4, NULL);
static cmdline_parse_inst_t cmd_setip = {
	.f = cmd_setip_cb, .help_str = "set ip <port> <addr>",
	.tokens = { (void *)&t_set, (void *)&t_ip, (void *)&t_any3, (void *)&t_any4, NULL },
};

static void
cmd_quit_cb(void *parsed __rte_unused, struct cmdline *cl __rte_unused, void *d __rte_unused)
{
	shell_quit = true;
}
static cmdline_parse_token_string_t t_quit =
	TOKEN_STRING_INITIALIZER(struct cmd_res, w1, "quit");
static cmdline_parse_inst_t cmd_quit = {
	.f = cmd_quit_cb, .help_str = "quit",
	.tokens = { (void *)&t_quit, NULL },
};
static cmdline_parse_ctx_t shell_ctx[] = {
	(cmdline_parse_inst_t *)&cmd_show, (cmdline_parse_inst_t *)&cmd_copp,
	(cmdline_parse_inst_t *)&cmd_setip, (cmdline_parse_inst_t *)&cmd_quit, NULL
};

static void
shell_poll(struct cmdline *cl)
{
	struct pollfd pfd = { .fd = 0, .events = POLLIN };
	char buf[256];
	ssize_t n;

	if (poll(&pfd, 1, 50) <= 0)
		return;
	n = read(0, buf, sizeof(buf));
	if (n <= 0)
		shell_quit = true;              /* EOF: the controlling script is done */
	else
		cmdline_in(cl, buf, n);
}

/* ================ setup ================================================ */
static void
parse_route(const char *s)
{
	char pfx[32];
	unsigned int len, port;
	char gws[32] = "";
	rte_be32_t a, g = 0;

	if (sscanf(s, "%31[0-9.]/%u,%u,%31s", pfx, &len, &port, gws) < 3 ||
	    inet_pton(AF_INET, pfx, &a) != 1 || len > 32 || port >= NB_WIRE ||
	    (gws[0] && inet_pton(AF_INET, gws, &g) != 1))
		rte_exit(EXIT_FAILURE, "bad --route %s\n", s);
	route_add(rte_be_to_cpu_32(a), len, port, g, "static");
}

static void
parse_neigh(const char *s)
{
	char ips[32], macs[32];
	unsigned int port;
	struct rte_ether_addr m;
	rte_be32_t a;

	if (sscanf(s, "%31[0-9.],%u,%31s", ips, &port, macs) != 3 ||
	    inet_pton(AF_INET, ips, &a) != 1 || port >= NB_WIRE ||
	    rte_ether_unformat_addr(macs, &m) != 0)
		rte_exit(EXIT_FAILURE, "bad --neigh %s\n", s);
	neigh_learn(NULL, a, &m, port, true, true);
}

int
main(int argc, char **argv)
{
	static const struct option lo[] = {
		{"ip0", required_argument, NULL, '0'}, {"ip1", required_argument, NULL, '1'},
		{"queues", required_argument, NULL, 'q'}, {"copp", required_argument, NULL, 'c'},
		{"route", required_argument, NULL, 'r'}, {"neigh", required_argument, NULL, 'n'},
		{"pdump", no_argument, NULL, 'p'}, {"no-shell", no_argument, NULL, 's'},
		{"mbufs", required_argument, NULL, 'm'},
		{"nl-rcvbuf", required_argument, NULL, 'b'},
		{"nl-delay-us", required_argument, NULL, 'd'},
		{NULL, 0, NULL, 0}
	};
	struct rte_hash_parameters hp = {
		.name = "neigh", .entries = 2 * NEIGH_MAX, .key_len = sizeof(rte_be32_t),
		.hash_func = rte_jhash, .socket_id = (int)rte_socket_id(),
		/* readers never block, writers never wait for readers */
		.extra_flag = RTE_HASH_EXTRA_FLAGS_RW_CONCURRENCY_LF
#ifdef ROUTER_MQ
			/* stage 4: every data lcore learns neighbours */
			| RTE_HASH_EXTRA_FLAGS_MULTI_WRITER_ADD
#endif
	};
	struct rte_lpm_config lc = { .max_rules = 1024, .number_tbl8s = 256 };
	struct rte_lpm_rcu_config rc = { .mode = RTE_LPM_QSBR_MODE_DQ };
	struct rte_meter_srtcm_params ep = { .cir = 6400, .cbs = 640, .ebs = 640 };
	char *route_args[16], *neigh_args[16];
	unsigned int n_routes = 0, n_neigh = 0, i, lcore, q = 0, mbufs = 8191;
	bool want_pdump = false, no_shell = false;
	struct cmdline *cl = NULL;
	pthread_t nl_tid;
	size_t sz;
	uint16_t p;
	int ret, c;

#ifdef ROUTER_MQ
	nq = 2;
#endif
	ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	while ((c = getopt_long(argc, argv, "", lo, NULL)) != -1) {
		rte_be32_t a;

		switch (c) {
		case '0': case '1':
			if (inet_pton(AF_INET, optarg, &a) != 1)
				rte_exit(EXIT_FAILURE, "bad --ip%c\n", c);
			my_ip[c - '0'] = a;
			break;
		case 'q': nq = atoi(optarg); break;
		case 'c': copp_on = strcmp(optarg, "off") != 0; break;
		case 'r': if (n_routes < 16) route_args[n_routes++] = optarg; break;
		case 'n': if (n_neigh < 16) neigh_args[n_neigh++] = optarg; break;
		case 'p': want_pdump = true; break;
		case 's': no_shell = true; break;
		case 'm': mbufs = atoi(optarg); break;
		case 'b': nl_rcvbuf = atoi(optarg); break;
		case 'd': nl_delay_us = atoi(optarg); break;
		default: rte_exit(EXIT_FAILURE, "bad option\n");
		}
	}
	if (!my_ip[0] || !my_ip[1] || nq < 1 || nq > MAX_Q ||
	    rte_eth_dev_count_avail() != NB_PORTS || rte_lcore_count() != nq + 1U)
		rte_exit(EXIT_FAILURE, "need --ip0/--ip1, 4 ports (2 wires, 2 taps) and "
			 "-l with 1 main + %u data lcores\n", nq);
	cap_signals();

	/* pool: Rx rings of 4 ports x nq queues + Tx + parked packets + slack */
	pool = rte_pktmbuf_pool_create("rt_pool", mbufs, 256, 0,
				       RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	neigh_hash = rte_hash_create(&hp);
	lpm = rte_lpm_create("rt_lpm", rte_socket_id(), &lc);
	sz = rte_rcu_qsbr_get_memsize(nq);
	qsv = rte_zmalloc("rt_qsbr", sz, RTE_CACHE_LINE_SIZE);
	if (!pool || !neigh_hash || !lpm || !qsv || rte_rcu_qsbr_init(qsv, nq) != 0)
		rte_exit(EXIT_FAILURE, "allocation failed: %s\n", rte_strerror(rte_errno));
	rc.v = qsv;
	/* tbl8 groups freed by rte_lpm_delete are recycled after a grace period */
	if (rte_lpm_rcu_qsbr_add(lpm, &rc) != 0)
		rte_exit(EXIT_FAILURE, "rte_lpm_rcu_qsbr_add failed\n");
	for (c = 0; c < C_NUM; c++)
		if (rte_meter_srtcm_profile_config(&copp_prof[c], &copp_par[c]) != 0)
			rte_exit(EXIT_FAILURE, "meter profile\n");
	rte_meter_srtcm_profile_config(&icmperr_prof, &ep);   /* ~100 errors/s */

	for (p = 0; p < NB_PORTS; p++) {
		struct rte_eth_dev_info info;

		if (cap_port_init(p, pool, nq, 0, NULL) != 0)
			rte_exit(EXIT_FAILURE, "port %u init failed (queues=%u)\n", p, nq);
		if (rte_eth_dev_info_get(p, &info) != 0)
			rte_exit(EXIT_FAILURE, "dev_info port %u\n", p);
		if (p < NB_WIRE) {
			rte_eth_macaddr_get(p, &my_mac[p]);
		} else {
			tap_ifindex[p - NB_WIRE] = info.if_index;
		}
	}
	for (p = 0; p < NB_WIRE; p++) {
		char a[16], m[RTE_ETHER_ADDR_FMT_SIZE], tn[IF_NAMESIZE] = "?";

		rte_ether_format_addr(m, sizeof(m), &my_mac[p]);
		if_indextoname(tap_ifindex[p], tn);
		printf("port %u: %s mac %s, exception path port %u = kernel if %s\n", p,
		       cap_ipstr(my_ip[p], a), m, TAP(p), tn);
	}
	for (i = 0; i < n_routes; i++)
		parse_route(route_args[i]);
	for (i = 0; i < n_neigh; i++)
		parse_neigh(neigh_args[i]);
	nl_register = !want_pdump;
	if (want_pdump && rte_pdump_init() != 0)
		printf("rte_pdump_init failed: %s\n", rte_strerror(rte_errno));
	rte_telemetry_register_cmd("/capstone/stats", tel_stats,
		"Capstone router counters, CoPP and per-lcore stats");
	rte_telemetry_register_cmd("/capstone/routes", tel_routes,
		"Capstone router: routes mirrored into the LPM");

	RTE_LCORE_FOREACH_WORKER(lcore) {
		workers[q].lcore = lcore;
		workers[q].q = q;
		rte_eal_remote_launch(worker_main, &workers[q], lcore);
		q++;
	}
	printf("router: %u data lcore(s), %u queue(s) per port, CoPP %s\n", nq, nq,
	       copp_on ? "on" : "off");
	if (pthread_create(&nl_tid, NULL, nl_main, NULL) != 0)
		rte_exit(EXIT_FAILURE, "pthread_create\n");
	printf("READY\n");
	fflush(stdout);

	if (!no_shell)
		cl = cmdline_new(shell_ctx, "", 0, 1);
	while (!cap_quit && !shell_quit) {
		if (cl)
			shell_poll(cl);
		else
			usleep(50000);
	}

	stop_nl = true;                     /* the RCU writer goes first */
	pthread_join(nl_tid, NULL);
	stop_workers = true;
	rte_eal_mp_wait_lcore();
	print_stats(stdout, "final:");
	if (cl)
		cmdline_free(cl);
	for (p = 0; p < NB_PORTS; p++) {
		rte_eth_dev_stop(p);
		rte_eth_dev_close(p);
	}
	if (want_pdump)
		rte_pdump_uninit();
	rte_lpm_free(lpm);
	rte_hash_free(neigh_hash);
	rte_eal_cleanup();
	return 0;
}
