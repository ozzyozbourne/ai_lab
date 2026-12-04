/* SPDX-License-Identifier: BSD-3-Clause
 *
 * flow_aging.c - Chapter 17, exercise 1 (easy) solution: flow_table.c plus
 * flow aging. Every flow remembers when it was last seen (last_seen). Every
 * AGE_EVERY bursts we walk the table with rte_hash_iterate(), collect the
 * flows idle for more than AGE_LIMIT, then delete them and clear their
 * stats slot (the position may be handed to a new flow later).
 *
 * Time: a pcap file is replayed as fast as possible, so wall-clock time is
 * meaningless here. We use the burst number as a logical clock. Real code
 * would store rte_rdtsc() and compare with AGE_SECONDS * rte_get_tsc_hz().
 *
 * Why collect first and delete afterwards? Deleting while iterating can
 * move entries (an extendable bucket is compacted into the freed slot), and
 * the iterator could then skip or repeat a flow.
 *
 * Original header of flow_table.c follows.
 *
 * flow_table.c - Chapter 17: per-flow packet and byte counters.
 *
 * Packets come from a pcap file through net_pcap. For every burst we:
 *   1. parse Ethernet/IPv4/TCP|UDP into a zero-padded 16-byte 5-tuple key,
 *   2. look up all keys of the burst with ONE rte_hash_lookup_bulk() call,
 *   3. add the misses with rte_hash_add_key(),
 *   4. use the returned position as an index into our own stats array.
 * At the end, rte_hash_iterate() walks every flow and we print the top 10.
 *
 * The "position" pattern: rte_hash hands out a unique index in
 * [0, entries) for every key. Keeping the per-flow data in a plain array
 * indexed by position avoids a pointer per key and keeps it cache friendly.
 *
 * Run:
 *   python3 -I mkflows.py flows.pcap
 *   ./flow_table -l 0 --no-pci --no-huge -m 128 --file-prefix=ch17-flow \
 *       --vdev=net_pcap0,rx_pcap=flows.pcap,tx_pcap=/dev/null
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_ether.h>
#include <rte_ip.h>
#include <rte_tcp.h>
#include <rte_udp.h>
#include <rte_hash.h>
#include <rte_hash_crc.h>

#define MAX_FLOWS   4096
#define BURST       32
#define IDLE_POLLS  1000	/* stop after this many empty polls in a row */
#define AGE_EVERY   8		/* run the aging scan every 8 bursts      */
#define AGE_LIMIT   12		/* idle for more than 12 bursts -> expire */

/* 5-tuple key: 13 bytes of data, 3 bytes of explicit zero padding. */
struct flow_key {
	uint32_t src_ip;	/* big endian, copied from the header */
	uint32_t dst_ip;
	uint16_t src_port;
	uint16_t dst_port;
	uint8_t  proto;
	uint8_t  pad[3];
};
_Static_assert(sizeof(struct flow_key) == 16, "flow_key must be 16 bytes");

struct flow_stats {
	uint64_t pkts;
	uint64_t bytes;
	uint64_t first_seen;	/* logical time: burst number */
	uint64_t last_seen;
};

static struct flow_stats stats[MAX_FLOWS];	/* indexed by hash position */

/* Fill *k from an mbuf. Returns 0 for IPv4 TCP/UDP, -1 otherwise. */
static int parse(struct rte_mbuf *m, struct flow_key *k)
{
	const struct rte_ether_hdr *eth;
	const struct rte_ipv4_hdr *ip;
	uint32_t l3 = sizeof(*eth);

	memset(k, 0, sizeof(*k));	/* zero the padding: keys are memcmp'd */
	if (rte_pktmbuf_data_len(m) < l3 + sizeof(*ip))
		return -1;
	eth = rte_pktmbuf_mtod(m, const struct rte_ether_hdr *);
	if (eth->ether_type != rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4))
		return -1;
	ip = rte_pktmbuf_mtod_offset(m, const struct rte_ipv4_hdr *, l3);
	k->src_ip = ip->src_addr;
	k->dst_ip = ip->dst_addr;
	k->proto  = ip->next_proto_id;
	uint32_t l4 = l3 + rte_ipv4_hdr_len(ip);
	if (k->proto == IPPROTO_TCP || k->proto == IPPROTO_UDP) {
		/* TCP and UDP both start with src port, dst port */
		if (rte_pktmbuf_data_len(m) < l4 + 4)
			return -1;
		const uint16_t *ports = rte_pktmbuf_mtod_offset(m, const uint16_t *, l4);
		k->src_port = ports[0];
		k->dst_port = ports[1];
		return 0;
	}
	return -1;
}

static void fmt_key(const struct flow_key *k, char *buf, size_t len)
{
	uint32_t s = rte_be_to_cpu_32(k->src_ip), d = rte_be_to_cpu_32(k->dst_ip);
	snprintf(buf, len, "%s %u.%u.%u.%u:%u -> %u.%u.%u.%u:%u",
		 k->proto == IPPROTO_TCP ? "TCP" : "UDP",
		 s >> 24, (s >> 16) & 255, (s >> 8) & 255, s & 255,
		 rte_be_to_cpu_16(k->src_port),
		 d >> 24, (d >> 16) & 255, (d >> 8) & 255, d & 255,
		 rte_be_to_cpu_16(k->dst_port));
}

struct top { int32_t pos; const struct flow_key *key; };

static int by_pkts(const void *a, const void *b)
{
	uint64_t x = stats[((const struct top *)a)->pos].pkts;
	uint64_t y = stats[((const struct top *)b)->pos].pkts;
	return x < y ? 1 : x > y ? -1 : 0;
}

static int port_init(uint16_t port, struct rte_mempool *mp)
{
	struct rte_eth_conf conf = {0};
	int ret = rte_eth_dev_configure(port, 1, 1, &conf);
	if (ret == 0)
		ret = rte_eth_rx_queue_setup(port, 0, 256,
				rte_eth_dev_socket_id(port), NULL, mp);
	if (ret == 0)
		ret = rte_eth_tx_queue_setup(port, 0, 256,
				rte_eth_dev_socket_id(port), NULL);
	if (ret == 0)
		ret = rte_eth_dev_start(port);
	return ret;
}

int main(int argc, char **argv)
{
	struct rte_mbuf *pkts[BURST];
	struct flow_key keys[BURST];
	const void *kp[BURST];
	int32_t pos[BURST];
	uint64_t total = 0, skipped = 0, bulk_calls = 0, adds = 0, idle = 0;
	uint64_t clock_bursts = 0, aged = 0;
	unsigned int scans_shown = 0;
	uint16_t port = 0;

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	if (rte_eth_dev_count_avail() == 0)
		rte_exit(EXIT_FAILURE, "no port: pass --vdev=net_pcap0,rx_pcap=...\n");

	struct rte_mempool *mp = rte_pktmbuf_pool_create("ch17_age_pool", 2047,
			64, 0, RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "mbuf pool: %s\n", rte_strerror(rte_errno));
	if (port_init(port, mp) != 0)
		rte_exit(EXIT_FAILURE, "port %u init failed\n", port);

	struct rte_hash_parameters hp = {
		.name = "flow_aging",
		.entries = MAX_FLOWS,
		.key_len = sizeof(struct flow_key),
		.hash_func = rte_hash_crc,	/* CRC32C instruction on x86/Arm */
		.hash_func_init_val = 0,
		.socket_id = (int)rte_socket_id(),
		.extra_flag = RTE_HASH_EXTRA_FLAGS_EXT_TABLE,	/* never -ENOSPC below entries */
	};
	struct rte_hash *h = rte_hash_create(&hp);
	if (h == NULL)
		rte_exit(EXIT_FAILURE, "rte_hash_create: %s\n", rte_strerror(rte_errno));

	while (idle < IDLE_POLLS) {
		uint16_t nb = rte_eth_rx_burst(port, 0, pkts, BURST);
		if (nb == 0) {
			idle++;
			continue;
		}
		idle = 0;
		uint64_t now = ++clock_bursts;

		/* 1. parse; keep only the packets that have a 5-tuple */
		uint16_t nk = 0;
		struct rte_mbuf *valid[BURST];
		for (uint16_t i = 0; i < nb; i++) {
			if (parse(pkts[i], &keys[nk]) == 0) {
				kp[nk] = &keys[nk];
				valid[nk++] = pkts[i];
			} else {
				skipped++;
			}
		}
		/* 2. one bulk lookup for the whole burst */
		if (nk > 0) {
			rte_hash_lookup_bulk(h, kp, nk, pos);
			bulk_calls++;
		}
		/* 3. + 4. add the misses, then update counters by position */
		for (uint16_t i = 0; i < nk; i++) {
			if (pos[i] < 0) {
				/* A new flow. If the same new flow appears twice in
				 * this burst, the second add simply returns the
				 * position of the first: adds are idempotent. */
				pos[i] = rte_hash_add_key(h, kp[i]);
				if (pos[i] < 0) {
					printf("add failed: %d\n", pos[i]);
					continue;
				}
				adds++;
			}
			struct flow_stats *s = &stats[pos[i]];
			if (s->pkts == 0)
				s->first_seen = now;
			s->pkts++;
			s->bytes += rte_pktmbuf_pkt_len(valid[i]);
			s->last_seen = now;
		}
		total += nb;
		rte_pktmbuf_free_bulk(pkts, nb);

		/* aging scan */
		if (now % AGE_EVERY == 0) {
			struct flow_key expired[MAX_FLOWS];
			uint32_t it = 0, ne = 0;
			const void *ek;
			void *ed;
			int32_t ep;
			while ((ep = rte_hash_iterate(h, &ek, &ed, &it)) >= 0)
				if (now - stats[ep].last_seen > AGE_LIMIT)
					expired[ne++] = *(const struct flow_key *)ek;
			for (uint32_t e = 0; e < ne; e++) {
				ep = rte_hash_del_key(h, &expired[e]);
				if (ep >= 0) {
					memset(&stats[ep], 0, sizeof(stats[ep]));
					aged++;
				}
			}
			if (ne && scans_shown < 4) {
				printf("burst %3" PRIu64 ": aged out %u flow(s), %d left\n",
				       now, ne, rte_hash_count(h));
				scans_shown++;
			}
		}
	}

	printf("packets %" PRIu64 ", not IPv4 TCP/UDP %" PRIu64
	       ", bulk lookups %" PRIu64 ", add calls %" PRIu64 "\n",
	       total, skipped, bulk_calls, adds);
	printf("aged out %" PRIu64 " flows in total; still active: rte_hash_count() = %d\n\n",
	       aged, rte_hash_count(h));

	/* rte_hash_iterate: walk all keys; 'next' is our cursor. */
	struct top all[MAX_FLOWS];
	uint32_t next = 0, n = 0;
	const void *k;
	void *d;
	int32_t p;
	while ((p = rte_hash_iterate(h, &k, &d, &next)) >= 0)
		all[n++] = (struct top){ .pos = p, .key = k };
	qsort(all, n, sizeof(all[0]), by_pkts);

	printf("top 10 active flows (of %u)                pos   packets     bytes\n", n);
	for (uint32_t i = 0; i < n && i < 10; i++) {
		char buf[64];
		fmt_key(all[i].key, buf, sizeof(buf));
		printf("  %-42s %4d %8" PRIu64 " %9" PRIu64 "\n", buf, all[i].pos,
		       stats[all[i].pos].pkts, stats[all[i].pos].bytes);
	}

	rte_hash_free(h);
	rte_eth_dev_stop(port);
	rte_eth_dev_close(port);
	rte_eal_cleanup();
	return 0;
}
