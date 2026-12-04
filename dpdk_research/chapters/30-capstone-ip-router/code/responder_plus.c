/* SPDX-License-Identifier: BSD-3-Clause
 * responder_plus.c - capstone stage 2: the stage 1 responder made robust.
 *
 * New in stage 2:
 *  1. ARP cache in an rte_hash (ch17). Learned from ARP traffic, used to
 *     address every reply. A miss sends an ARP request and drops the packet
 *     (the simplest unresolved-neighbour policy; stage 3 queues instead).
 *  2. Aging with rte_timer (ch11): a periodic timer deletes entries not
 *     refreshed for --age-ms. A one-shot timer sends a gratuitous ARP 1 s
 *     after start so the kernel learns our MAC before it asks.
 *  3. TX checksum offload when rte_eth_dev_info_get() says the port can do
 *     it (ch19), software fallback otherwise (or with --no-offload), always
 *     through rte_eth_tx_prepare(). ICMP has no offload: its checksum is
 *     patched with the RFC 1624 incremental update (ch10).
 *  4. A fragment policy (ch19): --frag drop (default) or --frag reassemble,
 *     which reassembles with lib/ip_frag, echoes the whole datagram and
 *     fragments the reply again to fit the 1500-byte MTU.
 *
 * Lcores: the main lcore only waits; lcore 1 runs the data path AND the
 * timers, so the ARP cache has exactly one writer and needs no locks.
 *
 * Usage: responder_plus <EAL> -- --ip A [--mac M] [--age-ms N]
 *                                 [--no-offload] [--frag drop|reassemble]
 */
#include <getopt.h>
#include <rte_hash.h>
#include <rte_jhash.h>
#include <rte_timer.h>
#include <rte_cycles.h>
#include <rte_launch.h>
#include <rte_lcore.h>
#include <rte_errno.h>
#include "cap.h"

#define BURST      32
#define ARP_SLOTS  256
#define MTU        1500

struct arp_entry {
	struct rte_ether_addr mac;
	uint64_t last_seen;          /* TSC of the last ARP from this host */
	bool used;
};

static struct rte_ether_addr my_mac = {{ 0x02, 0x30, 0, 0, 0, 0x03 }};
static const struct rte_ether_addr bcast = {{ 0xff, 0xff, 0xff, 0xff, 0xff, 0xff }};
static const struct rte_ether_addr zero_mac;
static rte_be32_t my_ip;
static bool hw_cksum;                 /* offload usable and not disabled */
static bool no_offload, reassemble;
static uint64_t age_ms = 2000;

static struct rte_mempool *pool, *indirect_pool;
static struct rte_hash *arp_hash;
static struct arp_entry arp_tbl[ARP_SLOTS];
static struct rte_timer age_tim, garp_tim;
static struct rte_ip_frag_tbl *frag_tbl;
static struct rte_ip_frag_death_row death_row;

static struct {
	uint64_t rx, tx, arp_reply, arp_learn, arp_aged, arp_req_sent, garp;
	uint64_t arp_miss_drop, icmp_echo, udp_echo, hw_cksum, sw_cksum;
	uint64_t frag_drop, frag_in, reassembled, frag_out, prep_fail, ignored;
	uint64_t bad_ip, tx_full;
} st;

/* ---------- ARP cache --------------------------------------------------- */
static void
arp_learn(rte_be32_t ip, const struct rte_ether_addr *mac)
{
	char ip_s[16], mac_s[RTE_ETHER_ADDR_FMT_SIZE];
	void *data;
	uintptr_t slot;

	if (rte_hash_lookup_data(arp_hash, &ip, &data) >= 0) {
		slot = (uintptr_t)data;                   /* refresh */
		arp_tbl[slot].mac = *mac;
		arp_tbl[slot].last_seen = rte_get_timer_cycles();
		return;
	}
	for (slot = 0; slot < ARP_SLOTS && arp_tbl[slot].used; slot++)
		;
	if (slot == ARP_SLOTS)
		return;
	arp_tbl[slot] = (struct arp_entry){ *mac, rte_get_timer_cycles(), true };
	rte_hash_add_key_data(arp_hash, &ip, (void *)slot);
	st.arp_learn++;
	rte_ether_format_addr(mac_s, sizeof(mac_s), mac);
	printf("[arp] learned %s is at %s\n", cap_ipstr(ip, ip_s), mac_s);
}

static const struct rte_ether_addr *
arp_lookup(rte_be32_t ip)
{
	void *data;

	if (rte_hash_lookup_data(arp_hash, &ip, &data) < 0)
		return NULL;
	return &arp_tbl[(uintptr_t)data].mac;
}

static void
send_arp(uint16_t op, const struct rte_ether_addr *dst, const struct rte_ether_addr *tha,
	 rte_be32_t tip)
{
	struct rte_mbuf *m = rte_pktmbuf_alloc(pool);

	if (m == NULL)
		return;
	cap_build_arp(m, op, dst, &my_mac, my_ip, tha, tip);
	if (rte_eth_tx_burst(0, 0, &m, 1) != 1)
		rte_pktmbuf_free(m);
	else
		st.tx++;
}

/* periodic timer: forget hosts we have not heard from for age_ms */
static void
age_cb(struct rte_timer *t __rte_unused, void *arg __rte_unused)
{
	uint64_t now = rte_get_timer_cycles();
	uint64_t max_age = age_ms * rte_get_timer_hz() / 1000;
	const void *key;
	void *data;
	uint32_t iter = 0;
	rte_be32_t stale[ARP_SLOTS];
	unsigned int n = 0, i;
	char ip_s[16];

	/* collect first: deleting while iterating is not allowed */
	while (rte_hash_iterate(arp_hash, &key, &data, &iter) >= 0)
		if (now - arp_tbl[(uintptr_t)data].last_seen > max_age)
			stale[n++] = *(const rte_be32_t *)key;
	for (i = 0; i < n; i++) {
		void *d;

		rte_hash_lookup_data(arp_hash, &stale[i], &d);
		arp_tbl[(uintptr_t)d].used = false;
		rte_hash_del_key(arp_hash, &stale[i]);
		st.arp_aged++;
		printf("[arp] aged out %s (silent for more than %" PRIu64 " ms)\n",
		       cap_ipstr(stale[i], ip_s), age_ms);
	}
	fflush(stdout);
}

/* one-shot timer: gratuitous ARP = a request for our own address */
static void
garp_cb(struct rte_timer *t __rte_unused, void *arg __rte_unused)
{
	send_arp(RTE_ARP_OP_REQUEST, &bcast, &zero_mac, my_ip);
	st.garp++;
	printf("[arp] gratuitous ARP sent for our own address\n");
	fflush(stdout);
}

/* ---------- packet handlers --------------------------------------------- */
static int
handle_arp(struct rte_ether_hdr *eth)
{
	struct rte_arp_hdr *arp = (struct rte_arp_hdr *)(eth + 1);
	uint16_t op = rte_be_to_cpu_16(arp->arp_opcode);

	if (arp->arp_data.arp_tip != my_ip)
		return 0;
	/* RFC 826 "merge": whoever talks ARP to us goes into the cache */
	arp_learn(arp->arp_data.arp_sip, &arp->arp_data.arp_sha);
	if (op != RTE_ARP_OP_REQUEST)
		return 0;
	arp->arp_opcode = rte_cpu_to_be_16(RTE_ARP_OP_REPLY);
	arp->arp_data.arp_tha = arp->arp_data.arp_sha;
	arp->arp_data.arp_tip = arp->arp_data.arp_sip;
	arp->arp_data.arp_sha = my_mac;
	arp->arp_data.arp_sip = my_ip;
	eth->dst_addr = eth->src_addr;
	eth->src_addr = my_mac;
	st.arp_reply++;
	return 1;
}

/* Fragment a too-big reply. rte_ipv4_fragment_packet() wants the packet to
 * start at the IP header, so strip L2, fragment, then put an Ethernet
 * header in front of every piece. */
static uint16_t
fragment_reply(struct rte_mbuf *m, struct rte_mbuf **out, uint16_t max)
{
	struct rte_ether_hdr eth = *rte_pktmbuf_mtod(m, struct rte_ether_hdr *);
	int32_t n, i;

	rte_pktmbuf_adj(m, sizeof(eth));
	n = rte_ipv4_fragment_packet(m, out, max, MTU, pool, indirect_pool);
	rte_pktmbuf_free(m);                 /* the fragments hold references */
	if (n < 0)
		return 0;
	for (i = 0; i < n; i++) {
		struct rte_ether_hdr *e = (struct rte_ether_hdr *)
			rte_pktmbuf_prepend(out[i], sizeof(eth));
		struct rte_ipv4_hdr *ip = (struct rte_ipv4_hdr *)(e + 1);

		*e = eth;
		/* the library leaves hdr_checksum = 0 in every fragment */
		if (cap_set_tx_cksum(out[i], ip, NULL, hw_cksum))
			st.hw_cksum++;
		else
			st.sw_cksum++;
	}
	st.frag_out += n;
	return n;
}

/* returns how many mbufs were put into out[] (0 = consumed or dropped) */
static uint16_t
handle_ipv4(struct rte_mbuf *m, struct rte_mbuf **out, uint16_t room)
{
	struct rte_ether_hdr *eth = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);
	struct rte_ipv4_hdr *ip = (struct rte_ipv4_hdr *)(eth + 1);
	const struct rte_ether_addr *dmac;
	uint16_t ihl, tot;
	rte_be32_t a;

	/* Never trust a header before checking it (RFC 1812 5.2.2, the same
	 * checks stage 3's route_one() does): the caller only guaranteed 14+20
	 * bytes. Version 4, 20 <= IHL <= what we hold, total length covers the
	 * header and fits in the frame, header checksum correct. Without this,
	 * a forged IHL of 15 makes us read the "UDP header" past the data. */
	if ((ip->version_ihl >> 4) != 4 ||
	    (ihl = rte_ipv4_hdr_len(ip)) < sizeof(*ip) ||
	    rte_pktmbuf_data_len(m) < sizeof(*eth) + ihl ||
	    (tot = rte_be_to_cpu_16(ip->total_length)) < ihl ||
	    rte_pktmbuf_pkt_len(m) < sizeof(*eth) + tot ||
	    rte_raw_cksum(ip, ihl) != 0xffff) {
		st.bad_ip++;
		goto drop;
	}
	/* drop Ethernet padding (frames shorter than 60 B are padded) */
	if (rte_pktmbuf_pkt_len(m) > sizeof(*eth) + tot)
		rte_pktmbuf_trim(m, rte_pktmbuf_pkt_len(m) - sizeof(*eth) - tot);
	if (ip->dst_addr != my_ip)
		goto drop;
	if (rte_ipv4_frag_pkt_is_fragmented(ip)) {
		struct rte_mbuf *r;

		st.frag_in++;
		if (!reassemble) {                    /* policy: drop */
			st.frag_drop++;
			goto drop;
		}
		m->l2_len = sizeof(*eth);
		m->l3_len = ihl;
		r = rte_ipv4_frag_reassemble_packet(frag_tbl, &death_row, m,
						    rte_rdtsc(), ip);
		if (r == NULL)                        /* kept until complete */
			return 0;
		st.reassembled++;
		m = r;
		eth = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);
		ip = (struct rte_ipv4_hdr *)(eth + 1);
	}

	dmac = arp_lookup(ip->src_addr);
	if (dmac == NULL) {                           /* policy: ask, then drop */
		send_arp(RTE_ARP_OP_REQUEST, &bcast, &zero_mac, ip->src_addr);
		st.arp_req_sent++;
		st.arp_miss_drop++;
		goto drop;
	}

	/* ICMP and UDP headers are 8 bytes; after reassembly the whole
	 * datagram may span segments, but its first 8 L4 bytes are in segment 0 */
	if (rte_pktmbuf_data_len(m) < sizeof(*eth) + ihl + 8) {
		st.bad_ip++;
		goto drop;
	}
	if (ip->next_proto_id == IPPROTO_ICMP) {
		struct rte_icmp_hdr *icmp = (struct rte_icmp_hdr *)((char *)ip + ihl);
		uint16_t old_w, new_w;

		if (icmp->icmp_type != RTE_ICMP_TYPE_ECHO_REQUEST)
			goto drop;
		/* type 8 -> 0 changes one 16-bit word: patch, do not recompute */
		memcpy(&old_w, icmp, 2);
		icmp->icmp_type = RTE_ICMP_TYPE_ECHO_REPLY;
		memcpy(&new_w, icmp, 2);
		icmp->icmp_cksum = cap_cksum_adjust(icmp->icmp_cksum, old_w, new_w);
		st.icmp_echo++;
	} else if (ip->next_proto_id == IPPROTO_UDP) {
		struct rte_udp_hdr *udp = (struct rte_udp_hdr *)((char *)ip + ihl);
		rte_be16_t p = udp->src_port;

		udp->src_port = udp->dst_port;
		udp->dst_port = p;
		st.udp_echo++;
	} else {
		goto drop;
	}

	a = ip->src_addr;
	ip->src_addr = ip->dst_addr;
	ip->dst_addr = a;
	ip->time_to_live = 64;
	ip->fragment_offset = 0;
	eth->dst_addr = *dmac;
	eth->src_addr = my_mac;

	/* Bound the output: out[] has only `room` free slots. One Rx burst
	 * can complete many reassembled datagrams (up to 8 fragments each),
	 * and each may re-fragment into ~9 pieces, so a burst can produce far
	 * more replies than tx[] holds. Drop instead of writing past it. */
	if (room == 0) {
		st.tx_full++;
		goto drop;
	}
	if (rte_pktmbuf_pkt_len(m) > sizeof(*eth) + MTU)
		return fragment_reply(m, out, room);  /* only after reassembly */

	if (cap_set_tx_cksum(m, ip, ip->next_proto_id == IPPROTO_UDP ?
			     (struct rte_udp_hdr *)((char *)ip + ihl) : NULL, hw_cksum))
		st.hw_cksum++;
	else
		st.sw_cksum++;
	out[0] = m;
	return 1;
drop:
	st.ignored++;
	rte_pktmbuf_free(m);
	return 0;
}

/* ---------- lcore 1: data path + timers --------------------------------- */
static int
worker(void *arg __rte_unused)
{
	uint64_t next_tim = 0, hz = rte_get_timer_hz();

	/* timers are per lcore: they run where they were armed */
	rte_timer_reset(&age_tim, hz / 4, PERIODICAL, rte_lcore_id(), age_cb, NULL);
	rte_timer_reset(&garp_tim, hz, SINGLE, rte_lcore_id(), garp_cb, NULL);

	while (!cap_quit) {
		struct rte_mbuf *rx[BURST], *tx[BURST * 4];
		uint16_t nrx = rte_eth_rx_burst(0, 0, rx, BURST), ntx = 0, nprep, sent, i;
		uint64_t now = rte_get_timer_cycles();

		st.rx += nrx;
		for (i = 0; i < nrx; i++) {
			struct rte_mbuf *m = rx[i];
			struct rte_ether_hdr *eth = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);
			uint16_t et = rte_be_to_cpu_16(eth->ether_type);

			if (et == RTE_ETHER_TYPE_ARP &&
			    rte_pktmbuf_data_len(m) >= sizeof(*eth) + sizeof(struct rte_arp_hdr)) {
				if (!handle_arp(eth)) {
					rte_pktmbuf_free(m);
				} else if (ntx < RTE_DIM(tx)) {
					tx[ntx++] = m;
				} else {              /* tx[] full: never overrun it */
					st.tx_full++;
					rte_pktmbuf_free(m);
				}
			} else if (et == RTE_ETHER_TYPE_IPV4 &&
				   rte_pktmbuf_data_len(m) >= sizeof(*eth) + sizeof(struct rte_ipv4_hdr)) {
				ntx += handle_ipv4(m, tx + ntx, RTE_DIM(tx) - ntx);
			} else {
				st.ignored++;
				rte_pktmbuf_free(m);
			}
		}
		rte_ip_frag_free_death_row(&death_row, 3);
		if (ntx) {
			/* tx_prepare checks offload requests and fixes headers
			 * the way this PMD needs them (a no-op for tap) */
			nprep = rte_eth_tx_prepare(0, 0, tx, ntx);
			if (nprep < ntx) {
				st.prep_fail += ntx - nprep;
				printf("tx_prepare stopped at %u: %s\n", nprep,
				       rte_strerror(rte_errno));
				for (i = nprep; i < ntx; i++)
					rte_pktmbuf_free(tx[i]);
			}
			sent = rte_eth_tx_burst(0, 0, tx, nprep);
			st.tx += sent;
			while (sent < nprep)
				rte_pktmbuf_free(tx[sent++]);
		}
		if (now > next_tim) {                 /* run timers every ~100 us */
			rte_timer_manage();
			next_tim = now + hz / 10000;
			fflush(stdout);
		}
	}
	rte_timer_stop_sync(&age_tim);
	rte_timer_stop_sync(&garp_tim);
	return 0;
}

int
main(int argc, char **argv)
{
	static const struct option lo[] = {
		{"ip", required_argument, NULL, 'i'},
		{"mac", required_argument, NULL, 'm'},
		{"age-ms", required_argument, NULL, 'a'},
		{"no-offload", no_argument, NULL, 'n'},
		{"frag", required_argument, NULL, 'f'},
		{NULL, 0, NULL, 0}
	};
	struct rte_hash_parameters hp = {
		.name = "arp_cache", .entries = 1024, .key_len = sizeof(rte_be32_t),
		.hash_func = rte_jhash, .socket_id = (int)rte_socket_id(),
	};
	uint64_t want = RTE_ETH_TX_OFFLOAD_IPV4_CKSUM | RTE_ETH_TX_OFFLOAD_UDP_CKSUM |
			RTE_ETH_TX_OFFLOAD_MULTI_SEGS, got;
	char ip_s[16], mac_s[RTE_ETHER_ADDR_FMT_SIZE];
	unsigned int lcore;
	int ret, c;

	ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	while ((c = getopt_long(argc, argv, "", lo, NULL)) != -1) {
		switch (c) {
		case 'i': if (inet_pton(AF_INET, optarg, &my_ip) != 1)
				  rte_exit(EXIT_FAILURE, "bad --ip\n");
			  break;
		case 'm': if (rte_ether_unformat_addr(optarg, &my_mac) != 0)
				  rte_exit(EXIT_FAILURE, "bad --mac\n");
			  break;
		case 'a': age_ms = strtoull(optarg, NULL, 0); break;
		case 'n': no_offload = true; break;
		case 'f': reassemble = strcmp(optarg, "reassemble") == 0; break;
		default: rte_exit(EXIT_FAILURE, "bad option\n");
		}
	}
	if (my_ip == 0 || rte_eth_dev_count_avail() != 1 || rte_lcore_count() != 2)
		rte_exit(EXIT_FAILURE, "need --ip, one port and -l <main>,<worker>\n");

	pool = rte_pktmbuf_pool_create("s2_pool", 4095, 64, 0,
				       RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	/* indirect mbufs for the fragmenter: no data room needed */
	indirect_pool = rte_pktmbuf_pool_create("s2_indirect", 1023, 32, 0, 0,
						rte_socket_id());
	arp_hash = rte_hash_create(&hp);
	/* 64 flows, 4 fragments each, give up on a datagram after 1 s */
	frag_tbl = rte_ip_frag_table_create(64, 4, 256, rte_get_tsc_hz(),
					    rte_socket_id());
	if (!pool || !indirect_pool || !arp_hash || !frag_tbl)
		rte_exit(EXIT_FAILURE, "allocation failed: %s\n", rte_strerror(rte_errno));
	if (cap_port_init(0, pool, 1, no_offload ? 0 : want, &got) != 0)
		rte_exit(EXIT_FAILURE, "port init failed\n");
	hw_cksum = (got & (RTE_ETH_TX_OFFLOAD_IPV4_CKSUM | RTE_ETH_TX_OFFLOAD_UDP_CKSUM)) ==
		   (RTE_ETH_TX_OFFLOAD_IPV4_CKSUM | RTE_ETH_TX_OFFLOAD_UDP_CKSUM);
	rte_timer_subsystem_init();
	rte_timer_init(&age_tim);
	rte_timer_init(&garp_tim);
	cap_signals();

	rte_ether_format_addr(mac_s, sizeof(mac_s), &my_mac);
	printf("stage2 responder: ip %s mac %s\n", cap_ipstr(my_ip, ip_s), mac_s);
	printf("  tx checksum: %s; fragments: %s; ARP age %" PRIu64 " ms\n",
	       hw_cksum ? "offload (port supports IPV4_CKSUM+UDP_CKSUM)" :
	       no_offload ? "software (--no-offload)" : "software (port cannot offload)",
	       reassemble ? "reassemble" : "drop", age_ms);
	fflush(stdout);

	lcore = rte_get_next_lcore(-1, 1, 0);
	rte_eal_remote_launch(worker, NULL, lcore);
	rte_eal_mp_wait_lcore();

	printf("stage2 counters: rx=%" PRIu64 " tx=%" PRIu64 " arp_reply=%" PRIu64
	       " arp_learn=%" PRIu64 " arp_aged=%" PRIu64 " garp=%" PRIu64
	       " arp_req_sent=%" PRIu64 " arp_miss_drop=%" PRIu64 "\n",
	       st.rx, st.tx, st.arp_reply, st.arp_learn, st.arp_aged, st.garp,
	       st.arp_req_sent, st.arp_miss_drop);
	printf("                 icmp_echo=%" PRIu64 " udp_echo=%" PRIu64
	       " hw_cksum=%" PRIu64 " sw_cksum=%" PRIu64 " frag_in=%" PRIu64
	       " frag_drop=%" PRIu64 " reassembled=%" PRIu64 " frag_out=%" PRIu64
	       " prep_fail=%" PRIu64 " bad_ip=%" PRIu64 " tx_full=%" PRIu64 "\n",
	       st.icmp_echo, st.udp_echo, st.hw_cksum, st.sw_cksum, st.frag_in,
	       st.frag_drop, st.reassembled, st.frag_out, st.prep_fail, st.bad_ip, st.tx_full);
	rte_eth_dev_stop(0);
	rte_eth_dev_close(0);
	rte_ip_frag_table_destroy(frag_tbl);
	rte_hash_free(arp_hash);
	rte_eal_cleanup();
	return 0;
}
