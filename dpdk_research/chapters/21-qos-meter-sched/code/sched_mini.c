/* SPDX-License-Identifier: BSD-3-Clause
 *
 * sched_mini.c - Chapter 21: a tiny rte_sched hierarchy you can reason about.
 *
 *   port 1 MB/s (= 8 Mbit/s) -> 1 subport -> 4 pipes -> 13 TCs -> 16 queues/pipe
 *   pipe 0 uses profile 0: 100 kB/s   ("a cheap subscriber")
 *   pipes 1..3 use profile 1: 400 kB/s each (together 1.2 MB/s > port rate)
 *
 * A generator keeps every queue full of 1000-byte packets: half go to TC0
 * (strict priority, queue 0), half to the best-effort class TC12, spread
 * over its 4 WRR queues. Each phase runs for 1 s of real time:
 *
 *   phase A  dequeue in a tight loop: NO pacing (the classic mistake)
 *   phase B  dequeue paced by an emulated 1 MB/s link: TC0 uncapped
 *   phase C  paced, TC0 capped at 25% of the pipe rate, BE WRR weights 1:2:4:8
 *            (watch pipe 0: 25% of 100 kB/s x 40 ms = 1000 B of TC0 credits
 *            per period, less than one 1024 B frame, so its TC0 never sends)
 *
 * Build with -DPIPE0_X2 (solutions/sched_pipe0x2.c) for exercise 2.
 *
 * run: ./sched_mini -l 0 --no-pci --no-huge -m 256 --file-prefix=ch21-sched
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_mbuf.h>
#include <rte_cycles.h>
#include <rte_errno.h>
#include <rte_sched.h>

#define NPIPES   4
#define NTC      RTE_SCHED_TRAFFIC_CLASSES_PER_PIPE   /* 13 */
#define BE       RTE_SCHED_TRAFFIC_CLASS_BE           /* 12 */
#define PKT      1000u
#define PORT_BPS UINT64_C(1000000)                          /* bytes per second */

#ifdef PIPE0_X2
#define PIPE0_RATE UINT64_C(800000)     /* exercise 2: twice the other pipes */
#else
#define PIPE0_RATE UINT64_C(100000)
#endif
#define PIPEN_RATE UINT64_C(400000)

struct phase {
	const char *name;
	int pace;                 /* emulate the link, or dequeue flat out */
	unsigned int tc0_pct;     /* TC0 rate as % of the pipe rate */
	uint8_t wrr[RTE_SCHED_BE_QUEUES_PER_PIPE];
};

static struct rte_mempool *mp;

static struct rte_sched_port *
build_hierarchy(const struct phase *ph)
{
	/* --- pipe profiles: token bucket + per-TC rates + WRR weights --- */
	struct rte_sched_pipe_params pp[2];
	memset(pp, 0, sizeof(pp));
	for (int p = 0; p < 2; p++) {
		pp[p].tb_rate = p == 0 ? PIPE0_RATE : PIPEN_RATE;   /* bytes/s */
		pp[p].tb_size = 3000;          /* bucket depth in bytes (credits) */
		pp[p].tc_period = 40;          /* TC credits refilled every 40 ms */
		pp[p].tc_ov_weight = 1;
		for (int t = 0; t < NTC; t++)
			pp[p].tc_rate[t] = pp[p].tb_rate;
		pp[p].tc_rate[0] = pp[p].tb_rate * ph->tc0_pct / 100;
		for (int q = 0; q < RTE_SCHED_BE_QUEUES_PER_PIPE; q++)
			pp[p].wrr_weights[q] = ph->wrr[q];
	}

	/* --- subport profile: may use the whole port --- */
	struct rte_sched_subport_profile_params spp = {
		.tb_rate = PORT_BPS, .tb_size = 1000000, .tc_period = 10 };
	for (int t = 0; t < NTC; t++)
		spp.tc_rate[t] = PORT_BPS;

	/* --- port --- */
	struct rte_sched_port_params port_p = {
		.name = "ch21_port", .socket = 0, .rate = PORT_BPS,
		.mtu = 1522, .frame_overhead = RTE_SCHED_FRAME_OVERHEAD_DEFAULT,
		.n_subports_per_port = 1, .subport_profiles = &spp,
		.n_subport_profiles = 1, .n_max_subport_profiles = 1,
		.n_pipes_per_subport = NPIPES,        /* power of 2 */
	};
	struct rte_sched_port *port = rte_sched_port_config(&port_p);
	if (port == NULL)
		rte_exit(EXIT_FAILURE, "rte_sched_port_config failed\n");

	/* --- subport 0: queue sizes and the pipe profile table --- */
	struct rte_sched_subport_params sp = {
		.n_pipes_per_subport_enabled = NPIPES,
		.pipe_profiles = pp, .n_pipe_profiles = 2, .n_max_pipe_profiles = 2,
		.cman_params = NULL,                   /* tail drop only */
	};
	for (int t = 0; t < NTC; t++)
		sp.qsize[t] = 64;                      /* packets, power of 2 */
	if (rte_sched_subport_config(port, 0, &sp, 0) != 0)
		rte_exit(EXIT_FAILURE, "rte_sched_subport_config failed\n");

	/* --- pipes: pipe 0 gets profile 0, the others profile 1 --- */
	for (int p = 0; p < NPIPES; p++)
		if (rte_sched_pipe_config(port, 0, p, p == 0 ? 0 : 1) != 0)
			rte_exit(EXIT_FAILURE, "rte_sched_pipe_config failed\n");
	return port;
}

static void
run_phase(const struct phase *ph)
{
	struct rte_sched_port *port = build_hierarchy(ph);
	uint64_t bytes[NPIPES] = {0}, tcb[NTC] = {0}, beq[RTE_SCHED_BE_QUEUES_PER_PIPE] = {0};
	uint64_t p0tc[NTC] = {0};       /* pipe 0 bytes per traffic class */
	struct rte_mbuf *in[32], *out[32];
	uint32_t seq = 0;
	uint64_t hz = rte_get_tsc_hz(), start = rte_get_tsc_cycles(), end = start + hz;

	/* Emulated NIC. rte_sched measures time in BYTES the port has sent:
	 * dequeue only as fast as a 1 MB/s link would drain, with room for
	 * about 3 packets in the "TX ring". */
	double link = 0, bytes_per_cycle = (double)PORT_BPS / hz;
	uint64_t last = start;

	while (rte_get_tsc_cycles() < end) {
		/* classify + enqueue a burst; full queues tail-drop (and free) */
		if (rte_pktmbuf_alloc_bulk(mp, in, 32) == 0) {
			for (int i = 0; i < 32; i++, seq++) {
				rte_pktmbuf_append(in[i], PKT);
				uint32_t pipe = seq % NPIPES;
				uint32_t tc = (seq / NPIPES) % 2 ? 0 : BE;
				uint32_t q = tc == BE ? (seq / 8) % 4 : 0;
				rte_sched_port_pkt_write(port, in[i], 0, pipe, tc, q,
							 RTE_COLOR_GREEN);
			}
			rte_sched_port_enqueue(port, in, 32);
		}

		int want = 32;
		if (ph->pace) {
			uint64_t now = rte_get_tsc_cycles();
			link += (now - last) * bytes_per_cycle;
			last = now;
			if (link > 3 * (PKT + RTE_SCHED_FRAME_OVERHEAD_DEFAULT))
				link = 3 * (PKT + RTE_SCHED_FRAME_OVERHEAD_DEFAULT);
			if (link < PKT + RTE_SCHED_FRAME_OVERHEAD_DEFAULT)
				continue;                       /* link busy */
			want = 1;
		}
		int n = rte_sched_port_dequeue(port, out, want);
		for (int i = 0; i < n; i++) {
			uint32_t s, p, tc, q;
			rte_sched_port_pkt_read_tree_path(port, out[i], &s, &p, &tc, &q);
			bytes[p] += out[i]->pkt_len;
			tcb[tc] += out[i]->pkt_len;
			if (p == 0)
				p0tc[tc] += out[i]->pkt_len;
			if (tc == BE && p == 1)
				beq[q] += out[i]->pkt_len;
			if (ph->pace)
				link -= out[i]->pkt_len + RTE_SCHED_FRAME_OVERHEAD_DEFAULT;
			rte_pktmbuf_free(out[i]);
		}
	}

	double secs = (double)(rte_get_tsc_cycles() - start) / hz;
	uint64_t sum = 0;
	printf("\n--- %s ---\n", ph->name);
	for (int p = 0; p < NPIPES; p++) {
		sum += bytes[p];
		printf("  pipe %d (limit %3" PRIu64 " kB/s): %8.0f B/s\n", p,
		       (p == 0 ? PIPE0_RATE : PIPEN_RATE) / 1000, bytes[p] / secs);
	}
	printf("  port total: %.0f B/s (port rate %" PRIu64 " B/s; payload only, the scheduler\n"
	       "              also counts %u B framing overhead per packet)\n",
	       sum / secs, PORT_BPS, RTE_SCHED_FRAME_OVERHEAD_DEFAULT);
	printf("  by class:   TC0 %.0f B/s   TC12(BE) %.0f B/s\n", tcb[0] / secs, tcb[BE] / secs);
	/* Per-TC credits are NOT accumulated: every tc_period they are reset
	 * to tc_rate * tc_period. If that is smaller than one frame
	 * (pkt_len + frame_overhead) the class can never send. */
	uint64_t p0_tc0_rate = PIPE0_RATE * ph->tc0_pct / 100;   /* bytes/s */
	printf("  pipe 0 by class: TC0 %.0f B/s   BE %.0f B/s\n", p0tc[0] / secs, p0tc[BE] / secs);
	printf("  pipe 0 TC0 credits per 40 ms period: %" PRIu64 " B (one frame = %u B)\n",
	       p0_tc0_rate * 40 / 1000, PKT + RTE_SCHED_FRAME_OVERHEAD_DEFAULT);
	printf("  pipe 1 BE queues (WRR %u:%u:%u:%u): %" PRIu64 " %" PRIu64 " %" PRIu64
	       " %" PRIu64 " bytes\n", ph->wrr[0], ph->wrr[1], ph->wrr[2], ph->wrr[3],
	       beq[0], beq[1], beq[2], beq[3]);

	/* scheduler statistics: per subport and per queue */
	struct rte_sched_subport_stats st;
	uint32_t tc_ov;
	struct rte_sched_queue_stats qs;
	uint16_t qlen;
	rte_sched_subport_read_stats(port, 0, &st, &tc_ov);
	printf("  subport stats: TC0 enq %" PRIu64 " drop %" PRIu64 " | BE enq %" PRIu64
	       " drop %" PRIu64 "\n", st.n_pkts_tc[0], st.n_pkts_tc_dropped[0],
	       st.n_pkts_tc[BE], st.n_pkts_tc_dropped[BE]);
	/* queue id inside the port: pipe * 16 + queue-in-pipe (TC0 = 0, BE = 12..15) */
	rte_sched_queue_read_stats(port, 1 * 16 + 0, &qs, &qlen);
	printf("  queue pipe1/TC0: enq %" PRIu64 " dropped %" PRIu64 ", length now %u\n",
	       qs.n_pkts, qs.n_pkts_dropped, qlen);
	rte_sched_queue_read_stats(port, 0 * 16 + 0, &qs, &qlen);
	printf("  queue pipe0/TC0: enq %" PRIu64 " dropped %" PRIu64 ", length now %u\n",
	       qs.n_pkts, qs.n_pkts_dropped, qlen);

	/* drain what is left and free the scheduler */
	int n;
	while ((n = rte_sched_port_dequeue(port, out, 32)) > 0)
		rte_pktmbuf_free_bulk(out, n);
	rte_sched_port_free(port);
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	mp = rte_pktmbuf_pool_create("sched_pool", 16384, 256, 0,
				     RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "mbuf pool: %s\n", rte_strerror(rte_errno));

	printf("hierarchy: port %" PRIu64 " B/s, 1 subport, %d pipes, %d TCs, %d queues/pipe, "
	       "qsize 64\n", PORT_BPS, NPIPES, NTC, RTE_SCHED_QUEUES_PER_PIPE);

	static const struct phase phases[] = {
		{ "A: no pacing (dequeue as fast as the CPU can)", 0, 100, {1, 1, 1, 1} },
		{ "B: paced at 1 MB/s, TC0 may use 100% of the pipe", 1, 100, {1, 1, 1, 1} },
		{ "C: paced, TC0 capped at 25% of the pipe, BE WRR 1:2:4:8", 1, 25, {1, 2, 4, 8} },
	};
	for (unsigned int i = 0; i < RTE_DIM(phases); i++)
		run_phase(&phases[i]);

	rte_eal_cleanup();
	return 0;
}
