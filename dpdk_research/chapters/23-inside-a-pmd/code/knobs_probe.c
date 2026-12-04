/* SPDX-License-Identifier: BSD-3-Clause
 *
 * knobs_probe.c - Chapter 23: ask every port for the "physical-port knobs"
 * (link speed/autoneg, lanes, pause frames, PFC, FEC, congestion
 * management, module EEPROM, registers, descriptor dump, avail threshold,
 * descriptor status) and print one row per knob with the real return code.
 *
 * On a real NIC most of these return 0. On the virtual PMDs available here
 * almost all return -ENOTSUP (95): the matching eth_dev_ops callback is
 * NULL. Reading such a table is the first step of qualifying a NIC.
 *
 * Run:
 *   ./knobs_probe -l 0 --no-pci --no-huge -m 128 --file-prefix=ch23-knob \
 *       --vdev=net_null0 --vdev=net_tap0,iface=ch23tap1
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_errno.h>

#define MAXP 4
#define NROWS 22

static const char *row_name[NROWS];
static char cell[NROWS][MAXP][40];
static int setup_failed[MAXP];   /* column whose port never started */
static int nrows;

static const char *
rc_str(int rc)
{
	static char b[32];

	switch (rc) {
	case 0:        return "ok";
	case -ENOTSUP: return "-ENOTSUP";
	case -ENOSYS:  return "-ENOSYS";
	case -EINVAL:  return "-EINVAL";
	case -EIO:     return "-EIO";
	case -ENODEV:  return "-ENODEV";
	case -EBUSY:   return "-EBUSY";
	default:
		snprintf(b, sizeof(b), "%d", rc);
		return b;
	}
}

/* record one result; 'extra' is printed after a successful call */
static void
put(int row, int col, const char *name, int rc, const char *extra)
{
	row_name[row] = name;
	if (rc >= 0 && extra != NULL)
		snprintf(cell[row][col], sizeof(cell[row][col]), "%s", extra);
	else
		snprintf(cell[row][col], sizeof(cell[row][col]), "%s",
			 rc >= 0 ? (rc ? "ok (>0)" : "ok") : rc_str(rc));
	if (row + 1 > nrows)
		nrows = row + 1;
}

static void
probe_port(uint16_t p, int col, struct rte_mempool *mp)
{
	char x[64];
	int r = 0, rc;

	/* --- before configure: what do we ask for at configure time? --- */
	struct rte_eth_dev_info di;
	rc = rte_eth_dev_info_get(p, &di);
	snprintf(x, sizeof(x), "speed_capa=0x%x", di.speed_capa);
	put(r++, col, "dev_info.speed_capa", rc, x);

	/* fixed 25G, autoneg off: link_speeds is a request in rte_eth_conf */
	struct rte_eth_conf conf = {0};
	conf.link_speeds = RTE_ETH_LINK_SPEED_FIXED | RTE_ETH_LINK_SPEED_25G;
	rc = rte_eth_dev_configure(p, 1, 1, &conf);
	put(r++, col, "configure(link_speeds=FIXED|25G)", rc, NULL);
	if (rc != 0) {
		/* fall back to autoneg so the remaining knobs can be probed */
		conf.link_speeds = RTE_ETH_LINK_SPEED_AUTONEG;
		rc = rte_eth_dev_configure(p, 1, 1, &conf);
		if (rc != 0) {
			printf("port %u: configure(AUTONEG) failed: %s\n",
			       p, rte_strerror(-rc));
			goto fail;
		}
	}
	if ((rc = rte_eth_rx_queue_setup(p, 0, 512, rte_socket_id(), NULL, mp)) ||
	    (rc = rte_eth_tx_queue_setup(p, 0, 512, rte_socket_id(), NULL)) ||
	    (rc = rte_eth_dev_start(p))) {
		printf("port %u: queue setup/start failed: %s\n",
		       p, rte_strerror(-rc));
		goto fail;
	}

	struct rte_eth_conf got;
	rc = rte_eth_dev_conf_get(p, &got);
	snprintf(x, sizeof(x), "link_speeds=0x%x", got.link_speeds);
	put(r++, col, "dev_conf_get", rc, x);

	struct rte_eth_link link;
	rc = rte_eth_link_get_nowait(p, &link);
	snprintf(x, sizeof(x), "%u Mb/s %s", link.link_speed,
		 link.link_autoneg ? "autoneg" : "fixed");
	put(r++, col, "link_get_nowait", rc, x);

	uint32_t lanes;
	put(r++, col, "speed_lanes_get", rte_eth_speed_lanes_get(p, &lanes), NULL);

	/* --- pause frames, PFC ------------------------------------------ */
	struct rte_eth_fc_conf fc;
	memset(&fc, 0, sizeof(fc));
	put(r++, col, "flow_ctrl_get (802.3x)", rte_eth_dev_flow_ctrl_get(p, &fc), NULL);
	fc.mode = RTE_ETH_FC_FULL;
	put(r++, col, "flow_ctrl_set(FULL)", rte_eth_dev_flow_ctrl_set(p, &fc), NULL);
	struct rte_eth_pfc_queue_info pq;
	put(r++, col, "pfc_queue_info_get",
	    rte_eth_dev_priority_flow_ctrl_queue_info_get(p, &pq), NULL);

	/* --- FEC ---------------------------------------------------------- */
	struct rte_eth_fec_capa fcap[8];
	rc = rte_eth_fec_get_capability(p, fcap, RTE_DIM(fcap));
	snprintf(x, sizeof(x), "%d speeds", rc);
	put(r++, col, "fec_get_capability", rc, rc > 0 ? x : NULL);
	uint32_t fec;
	put(r++, col, "fec_get", rte_eth_fec_get(p, &fec), NULL);

	/* --- congestion management, avail threshold ----------------------- */
	struct rte_eth_cman_info ci;
	put(r++, col, "cman_info_get", rte_eth_cman_info_get(p, &ci), NULL);
	put(r++, col, "rx_avail_thresh_set(q0,50%)",
	    rte_eth_rx_avail_thresh_set(p, 0, 50), NULL);

	/* --- the pluggable module (SFP/QSFP) ----------------------------- */
	struct rte_eth_dev_module_info mi;
	put(r++, col, "get_module_info", rte_eth_dev_get_module_info(p, &mi), NULL);

	/* --- registers, firmware ----------------------------------------- */
	struct rte_dev_reg_info ri;
	memset(&ri, 0, sizeof(ri));          /* data=NULL: ask for the size */
	rc = rte_eth_dev_get_reg_info_ext(p, &ri);
	snprintf(x, sizeof(x), "%u regs", ri.length);
	put(r++, col, "get_reg_info_ext(size)", rc, x);
	char fw[64];
	put(r++, col, "fw_version_get", rte_eth_dev_fw_version_get(p, fw, sizeof(fw)), NULL);

	/* --- queue introspection ----------------------------------------- */
	put(r++, col, "rx_descriptor_dump(q0,0,4)",
	    rte_eth_rx_descriptor_dump(p, 0, 0, 4, stdout), NULL);
	/* careful: without the callback, ethdev's dummy returns 0, not
	 * -ENOTSUP (lib/ethdev/ethdev_driver.c rte_eth_queue_count_dummy) */
	rc = rte_eth_rx_queue_count(p, 0);
	snprintf(x, sizeof(x), "returns %d", rc);
	put(r++, col, "rx_queue_count(q0)", rc, x);
	rc = rte_eth_rx_descriptor_status(p, 0, 0);
	put(r++, col, "rx_descriptor_status(q0,0)", rc < 0 ? rc : 0, NULL);
	put(r++, col, "tx_done_cleanup(q0)", rte_eth_tx_done_cleanup(p, 0, 0), NULL);

	struct rte_eth_rxq_info qi;
	rc = rte_eth_rx_queue_info_get(p, 0, &qi);
	snprintf(x, sizeof(x), "nb_desc=%u", qi.nb_desc);
	put(r++, col, "rx_queue_info_get", rc, x);
	struct rte_eth_burst_mode bm;
	rc = rte_eth_rx_burst_mode_get(p, 0, &bm);
	snprintf(x, sizeof(x), "%.22s", bm.info);
	put(r++, col, "rx_burst_mode_get", rc, x);

	rte_eth_dev_stop(p);
	rte_eth_dev_close(p);
	return;

fail:
	/* the rest of this column is printed as "setup failed" */
	setup_failed[col] = 1;
	rte_eth_dev_close(p);
}

int
main(int argc, char **argv)
{
	uint16_t p, np = 0, ports[MAXP];
	char names[MAXP][RTE_ETH_NAME_MAX_LEN];

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	struct rte_mempool *mp = rte_pktmbuf_pool_create("knob_pool", 4095, 64,
			0, RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "pool: %s\n", rte_strerror(rte_errno));

	RTE_ETH_FOREACH_DEV(p) {
		if (np == MAXP)
			break;
		rte_eth_dev_get_name_by_port(p, names[np], sizeof(names[np]));
		ports[np++] = p;
	}
	for (int c = 0; c < np; c++)
		probe_port(ports[c], c, mp);

	printf("\n%-34s", "knob (rte_eth_* call)");
	for (int c = 0; c < np; c++)
		printf("| %-22s", names[c]);
	printf("\n");
	for (int i = 0; i < 34 + np * 24; i++)
		putchar('-');
	printf("\n");
	for (int r = 0; r < nrows; r++) {
		printf("%-34s", row_name[r]);
		for (int c = 0; c < np; c++)
			printf("| %-22s", cell[r][c][0] == '\0' && setup_failed[c] ?
			       "setup failed" : cell[r][c]);
		printf("\n");
	}
	printf("\n-ENOTSUP = %d: the PMD leaves that eth_dev_ops callback NULL.\n"
	       "configure() does not check link_speeds against speed_capa; a\n"
	       "real PMD applies (or rejects) it in dev_start.\n", -ENOTSUP);
	rte_mempool_free(mp);
	rte_eal_cleanup();
	return 0;
}
