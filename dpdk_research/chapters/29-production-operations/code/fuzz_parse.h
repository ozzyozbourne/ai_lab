/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 29: fuzz_parse.h - parser result shared by the fuzz target, the
 * replay driver and the unit tests. */
#ifndef CH29_FUZZ_PARSE_H
#define CH29_FUZZ_PARSE_H
#include <stdint.h>
#include <stddef.h>

struct rte_mbuf;

enum perr {
	PERR_OK = 0,
	PERR_TRUNC,      /* a header ran past the end of the packet */
	PERR_VERSION,    /* IP version field disagrees with the EtherType */
	PERR_IHL,        /* IPv4 header length < 20 */
	PERR_TOTLEN,     /* IP length field larger than the frame */
	PERR_L4LEN,      /* UDP length / TCP data offset inconsistent */
	PERR_EXTCHAIN,   /* too many IPv6 extension headers */
	PERR_MAX
};

/* Which branches the parse took: a cheap stand-in for code coverage. */
#define PATH_VLAN      (1u << 0)
#define PATH_IPV4      (1u << 1)
#define PATH_IP4OPT    (1u << 2)
#define PATH_FRAG      (1u << 3)
#define PATH_IPV6      (1u << 4)
#define PATH_IP6EXT    (1u << 5)
#define PATH_UDP       (1u << 6)
#define PATH_TCP       (1u << 7)
#define PATH_TCPOPT    (1u << 8)
#define PATH_OTHER_L4  (1u << 9)
#define PATH_OTHER_L2  (1u << 10)
#define PATH_CHAINED   (1u << 11)

struct pkt_info {
	uint32_t path;
	int err;
	uint8_t vlans;
	uint8_t l4_proto;
	uint16_t l2_len, l3_len, l4_len;
	uint16_t sport, dport;
	uint32_t payload_len;
};

int parse_pkt(const struct rte_mbuf *m, struct pkt_info *pi);
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
extern uint32_t fuzz_last_path;
extern int fuzz_last_err;

#endif
