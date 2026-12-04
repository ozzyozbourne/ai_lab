/* SPDX-License-Identifier: BSD-3-Clause
 * cap.h - small helpers shared by the chapter 30 capstone programs.
 *
 *   cap_signals()        SIGINT/SIGTERM set cap_quit (ch3)
 *   cap_port_init()      configure, set up queues, start, promiscuous (ch8)
 *   cap_ipstr()          IPv4 address (network order) -> dotted string
 *   cap_cksum_adjust()   RFC 1624 incremental checksum update (ch10)
 *   cap_build_arp()      write a complete Ethernet + ARP frame into an mbuf
 *   cap_set_tx_cksum()   ask for IPv4/UDP checksum offload, or do it in software (ch19)
 *
 * Everything here is header-only so each program stays a single .c file.
 */
#ifndef CAP_H
#define CAP_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <signal.h>
#include <inttypes.h>
#include <arpa/inet.h>

#include <rte_common.h>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_ether.h>
#include <rte_arp.h>
#include <rte_ip.h>
#include <rte_icmp.h>
#include <rte_udp.h>
#include <rte_ip_frag.h>

static volatile sig_atomic_t cap_quit;

static void
cap_on_signal(int s)
{
	(void)s;
	cap_quit = 1;
}

static inline void
cap_signals(void)
{
	signal(SIGINT, cap_on_signal);
	signal(SIGTERM, cap_on_signal);
}

/* Configure one port with nq Rx and nq Tx queues, start it and turn on
 * promiscuous mode. tx_offloads is masked with what the PMD supports;
 * the effective set is returned through *tx_ok (may be NULL). */
static inline int
cap_port_init(uint16_t port, struct rte_mempool *mp, uint16_t nq,
	      uint64_t tx_offloads, uint64_t *tx_ok)
{
	struct rte_eth_conf conf;
	struct rte_eth_dev_info info;
	uint16_t nrx = 1024, ntx = 1024, q;
	int ret;

	memset(&conf, 0, sizeof(conf));
	ret = rte_eth_dev_info_get(port, &info);
	if (ret != 0)
		return ret;
	conf.txmode.offloads = tx_offloads & info.tx_offload_capa;
	if (tx_ok)
		*tx_ok = conf.txmode.offloads;
	ret = rte_eth_dev_configure(port, nq, nq, &conf);
	if (ret != 0)
		return ret;
	ret = rte_eth_dev_adjust_nb_rx_tx_desc(port, &nrx, &ntx);
	if (ret != 0)
		return ret;
	for (q = 0; q < nq; q++) {
		ret = rte_eth_rx_queue_setup(port, q, nrx,
				rte_eth_dev_socket_id(port), NULL, mp);
		if (ret < 0)
			return ret;
		ret = rte_eth_tx_queue_setup(port, q, ntx,
				rte_eth_dev_socket_id(port), NULL);
		if (ret < 0)
			return ret;
	}
	ret = rte_eth_dev_start(port);
	if (ret < 0)
		return ret;
	/* not every PMD supports it (net_null says ENOTSUP): not fatal */
	rte_eth_promiscuous_enable(port);
	return 0;
}

/* dotted-quad of a big-endian IPv4 address; buf must hold 16 bytes */
static inline const char *
cap_ipstr(rte_be32_t a, char *buf)
{
	struct in_addr in = { .s_addr = a };

	return inet_ntop(AF_INET, &in, buf, INET_ADDRSTRLEN);
}

/* RFC 1624, eqn. 3:  HC' = ~(~HC + ~m + m')
 * hc, old16 and new16 are taken exactly as stored in the packet (network
 * order). One's-complement addition does not care about byte order as
 * long as every operand uses the same one, so no swapping is needed. */
static inline uint16_t
cap_cksum_adjust(uint16_t hc, uint16_t old16, uint16_t new16)
{
	uint32_t s = (uint16_t)~hc;

	s += (uint16_t)~old16;
	s += new16;
	s = (s & 0xffff) + (s >> 16);    /* fold the carries back in */
	s = (s & 0xffff) + (s >> 16);
	return (uint16_t)~s;
}

/* Fill m with Ethernet + ARP (42 bytes, padded to 60 by the PMD or not at
 * all: Linux accepts short frames on veth/tap). */
static inline void
cap_build_arp(struct rte_mbuf *m, uint16_t op,
	      const struct rte_ether_addr *eth_dst,
	      const struct rte_ether_addr *sha, rte_be32_t sip,
	      const struct rte_ether_addr *tha, rte_be32_t tip)
{
	struct rte_ether_hdr *eth;
	struct rte_arp_hdr *arp;

	rte_pktmbuf_reset(m);
	eth = (struct rte_ether_hdr *)rte_pktmbuf_append(m,
			sizeof(*eth) + sizeof(*arp));
	arp = (struct rte_arp_hdr *)(eth + 1);
	rte_ether_addr_copy(eth_dst, &eth->dst_addr);
	rte_ether_addr_copy(sha, &eth->src_addr);
	eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_ARP);
	arp->arp_hardware = rte_cpu_to_be_16(RTE_ARP_HRD_ETHER);
	arp->arp_protocol = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);
	arp->arp_hlen = RTE_ETHER_ADDR_LEN;
	arp->arp_plen = 4;
	arp->arp_opcode = rte_cpu_to_be_16(op);
	rte_ether_addr_copy(sha, &arp->arp_data.arp_sha);
	arp->arp_data.arp_sip = sip;
	rte_ether_addr_copy(tha, &arp->arp_data.arp_tha);
	arp->arp_data.arp_tip = tip;
}

/* Prepare the IPv4 (+ UDP when udp != NULL) checksums of an outgoing
 * frame. With hw=true we only set the mbuf offload flags and the header
 * lengths (and the pseudo-header sum some NICs expect in the UDP field);
 * rte_eth_tx_prepare() and the PMD do the rest. With hw=false we compute
 * both checksums here. Returns 1 if offload was requested, 0 otherwise. */
static inline int
cap_set_tx_cksum(struct rte_mbuf *m, struct rte_ipv4_hdr *ip,
		 struct rte_udp_hdr *udp, bool hw)
{
	ip->hdr_checksum = 0;
	if (hw) {
		/* keep only the flags that describe the buffer itself */
		m->ol_flags &= RTE_MBUF_F_INDIRECT | RTE_MBUF_F_EXTERNAL;
		m->l2_len = sizeof(struct rte_ether_hdr);
		m->l3_len = rte_ipv4_hdr_len(ip);
		m->ol_flags |= RTE_MBUF_F_TX_IPV4 | RTE_MBUF_F_TX_IP_CKSUM;
		if (udp) {
			m->ol_flags |= RTE_MBUF_F_TX_UDP_CKSUM;
			udp->dgram_cksum = rte_ipv4_phdr_cksum(ip, m->ol_flags);
		}
		return 1;
	}
	ip->hdr_checksum = rte_ipv4_cksum(ip);
	if (udp) {
		udp->dgram_cksum = 0;
		udp->dgram_cksum = rte_ipv4_udptcp_cksum_mbuf(m, ip,
				sizeof(struct rte_ether_hdr) + rte_ipv4_hdr_len(ip));
	}
	return 0;
}

#endif /* CAP_H */
