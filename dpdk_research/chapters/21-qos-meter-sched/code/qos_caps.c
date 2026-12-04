/* SPDX-License-Identifier: BSD-3-Clause
 *
 * qos_caps.c - Chapter 21: asking a port for hardware QoS (rte_mtr, rte_tm).
 *
 * rte_mtr (traffic metering and policing) and rte_tm (traffic management:
 * hierarchical scheduling and shaping) are generic ethdev APIs: the work is
 * done by the NIC, if the driver implements them. A portable program asks
 * first and falls back to the software libraries (lib/meter, lib/sched).
 *
 * The virtual PMDs here (net_null, net_tap, ...) implement neither, so every
 * call fails. ethdev returns -ENOSYS ("Function not implemented") when the
 * driver has no mtr/tm ops at all; a driver that has the ops but not the
 * feature returns -ENOTSUP or -EINVAL. Treat ENOSYS and ENOTSUP alike.
 *
 * run: ./qos_caps -l 0 --no-pci --no-huge -m 128 --file-prefix=ch21-qos \
 *        --vdev=net_null0 --vdev=net_tap0,iface=ch21tap3
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mtr.h>
#include <rte_tm.h>

/* Print one result line: return value, errno name and the error struct. */
static void
show(const char *what, int ret, int type, const char *msg)
{
	if (ret == 0) {
		printf("  %-34s OK\n", what);
		return;
	}
	printf("  %-34s ret=%d (%s) type=%d msg=\"%s\"\n", what, ret,
	       ret == -ENOSYS ? "ENOSYS" : ret == -ENOTSUP ? "ENOTSUP" :
	       ret == -EINVAL ? "EINVAL" : "other",
	       type, msg ? msg : "(none)");
}

static int
is_unsupported(int ret)
{
	return ret == -ENOSYS || ret == -ENOTSUP;
}

static void
probe_port(uint16_t port)
{
	char name[RTE_ETH_NAME_MAX_LEN];
	struct rte_mtr_error merr;
	struct rte_tm_error terr;
	int ret, hw_mtr, hw_tm, mtr_ret, tm_ret;

	rte_eth_dev_get_name_by_port(port, name, sizeof(name));  /* 26.11: takes a size */
	printf("port %u (%s)\n", port, name);

	/* ---------------- rte_mtr: metering and policing ---------------- */
	struct rte_mtr_capabilities mcap;
	memset(&mcap, 0, sizeof(mcap));
	memset(&merr, 0, sizeof(merr));
	ret = rte_mtr_capabilities_get(port, &mcap, &merr);
	show("rte_mtr_capabilities_get", ret, merr.type, merr.message);
	mtr_ret = ret;
	hw_mtr = ret == 0 && mcap.n_max > 0;
	if (ret == 0)
		printf("    meters: n_max=%u srtcm=%d trtcm=%d\n", mcap.n_max,
		       mcap.meter_srtcm_rfc2697_n_max > 0, mcap.meter_trtcm_rfc2698_n_max > 0);

	/* the same profile we used in software: srTCM, CIR 1 MB/s */
	struct rte_mtr_meter_profile prof = {
		.alg = RTE_MTR_SRTCM_RFC2697,
		.srtcm_rfc2697 = { .cir = 1000000, .cbs = 15000, .ebs = 30000 },
		.packet_mode = 0,          /* rates in bytes/s, not packets/s */
	};
	memset(&merr, 0, sizeof(merr));
	ret = rte_mtr_meter_profile_add(port, 1, &prof, &merr);
	show("rte_mtr_meter_profile_add(id 1)", ret, merr.type, merr.message);

	struct rte_mtr_params mp;
	memset(&mp, 0, sizeof(mp));
	mp.meter_profile_id = 1;
	mp.meter_policy_id = 1;    /* would come from rte_mtr_meter_policy_add() */
	mp.meter_enable = 1;
	memset(&merr, 0, sizeof(merr));
	ret = rte_mtr_create(port, 7, &mp, 0, &merr);
	show("rte_mtr_create(mtr 7)", ret, merr.type, merr.message);

	/* ---------------- rte_tm: hierarchical scheduling ---------------- */
	struct rte_tm_capabilities tcap;
	memset(&tcap, 0, sizeof(tcap));
	memset(&terr, 0, sizeof(terr));
	ret = rte_tm_capabilities_get(port, &tcap, &terr);
	show("rte_tm_capabilities_get", ret, terr.type, terr.message);
	tm_ret = ret;
	hw_tm = ret == 0 && tcap.n_nodes_max > 0;
	if (ret == 0)
		printf("    tm: n_levels_max=%u n_nodes_max=%u\n", tcap.n_levels_max,
		       tcap.n_nodes_max);

	/* a single-rate shaper: peak bucket 1 MB/s, 10 kB deep; committed
	 * rate 0 = unused (struct rte_tm_token_bucket {rate, size}) */
	struct rte_tm_shaper_params sh = {
		.committed = { .rate = 0, .size = 0 },
		.peak = { .rate = 1000000, .size = 10000 },
		.pkt_length_adjust = RTE_TM_ETH_FRAMING_OVERHEAD_FCS,
	};
	memset(&terr, 0, sizeof(terr));
	ret = rte_tm_shaper_profile_add(port, 1, &sh, &terr);
	show("rte_tm_shaper_profile_add(id 1)", ret, terr.type, terr.message);

	/* the root node of a hierarchy: no parent, shaped by profile 1 */
	struct rte_tm_node_params np;
	memset(&np, 0, sizeof(np));
	np.shaper_profile_id = 1;
	np.nonleaf.n_sp_priorities = 1;
	memset(&terr, 0, sizeof(terr));
	ret = rte_tm_node_add(port, 1000000, RTE_TM_NODE_ID_NULL, 0, 1,
			      RTE_TM_NODE_LEVEL_ID_ANY, &np, &terr);
	show("rte_tm_node_add(root 1000000)", ret, terr.type, terr.message);

	memset(&terr, 0, sizeof(terr));
	ret = rte_tm_hierarchy_commit(port, 1, &terr);
	show("rte_tm_hierarchy_commit", ret, terr.type, terr.message);

	printf("  => metering: %s%s\n", hw_mtr ? "hardware (rte_mtr + rte_flow METER action)"
	       : "software fallback (lib/meter)",
	       is_unsupported(mtr_ret) ? ", driver says: not supported" : "");
	printf("  => scheduling: %s%s\n", hw_tm ? "hardware (rte_tm)"
	       : "software fallback (lib/sched)",
	       is_unsupported(tm_ret) ? ", driver says: not supported" : "");
}

int
main(int argc, char **argv)
{
	uint16_t port;

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	/* rte_strerror() writes into ONE per-lcore buffer: two calls in the
	 * same printf() print the same text twice (the first line shows it). */
	printf("pitfall: ENOSYS \"%s\" | ENOTSUP \"%s\"\n", rte_strerror(ENOSYS),
	       rte_strerror(ENOTSUP));
	printf("ENOSYS=%d \"%s\"", ENOSYS, rte_strerror(ENOSYS));
	printf(" | ENOTSUP=%d \"%s\"\n\n", ENOTSUP, rte_strerror(ENOTSUP));
	RTE_ETH_FOREACH_DEV(port) {
		probe_port(port);
		printf("\n");
	}
	RTE_ETH_FOREACH_DEV(port)
		rte_eth_dev_close(port);
	rte_eal_cleanup();
	return 0;
}
