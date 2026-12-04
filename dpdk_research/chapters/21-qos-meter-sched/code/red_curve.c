/* SPDX-License-Identifier: BSD-3-Clause
 *
 * red_curve.c - Chapter 21: active queue management with rte_red and rte_pie.
 *
 *   part 1  RED drop probability vs average queue length: measured by
 *           feeding rte_red_enqueue() a constant queue length, compared with
 *           the textbook line maxp * (avg - min_th) / (max_th - min_th)
 *   part 2  the EWMA filter: a bursty queue and the "average" RED sees, for
 *           a slow filter (wq_log2 = 9, the qos_sched default) and a fast one (2)
 *   part 3  PIE on a simulated overloaded queue (1.5x the service rate)
 *
 * RED's random draw uses rte_rand() since 26.11 (the private rte_fast_rand()
 * was removed). We seed it with rte_srand() so the output is reproducible.
 * Time here is synthetic, so nothing depends on the speed of this VM.
 *
 * run: ./red_curve -l 0 --no-pci --no-huge -m 64 --file-prefix=ch21-red
 */
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_cycles.h>
#include <rte_random.h>
#include <rte_red.h>
#include <rte_pie.h>

#define WQ_LOG2  9
#define MIN_TH   32
#define MAX_TH   128
#define MAXP_INV 10            /* maxp = 1/10 */

/* The average RED keeps is fixed point: avg_real = avg >> (10 + wq_log2). */
static double
red_avg(const struct rte_red *r, unsigned int wq_log2)
{
	return (double)r->avg / (double)(1u << (RTE_RED_SCALING + wq_log2));
}

static void
part1_curve(void)
{
	struct rte_red_config cfg;
	int ret = rte_red_config_init(&cfg, WQ_LOG2, MIN_TH, MAX_TH, MAXP_INV);
	if (ret != 0)
		rte_exit(EXIT_FAILURE, "rte_red_config_init: %d\n", ret);

	printf("[1] RED wq_log2=%d min_th=%d max_th=%d maxp=1/%d: drop probability\n",
	       WQ_LOG2, MIN_TH, MAX_TH, MAXP_INV);
	printf("  queue  avg seen   theory   measured  (prob. drops ret=2, forced ret=1)\n");
	for (unsigned int q = 0; q <= 160; q += 8) {
		struct rte_red red;
		uint64_t drops = 0, p2 = 0, p1 = 0;
		const unsigned int N = 200000;
		rte_red_rt_data_init(&red);
		/* warm-up: let the EWMA converge to q (time ~ 10 / wq packets) */
		for (int i = 0; i < 20 << WQ_LOG2; i++)
			rte_red_enqueue(&cfg, &red, q, 0);
		for (unsigned int i = 0; i < N; i++) {
			int r = rte_red_enqueue(&cfg, &red, q, 0);
			drops += r != 0;
			p2 += r == 2;
			p1 += r == 1;
		}
		double th = q < MIN_TH ? 0 : q >= MAX_TH ? 1 :
			(double)(q - MIN_TH) / (MAX_TH - MIN_TH) / MAXP_INV;
		printf("  %5u  %7.2f   %6.4f   %7.4f   (%6" PRIu64 ", %6" PRIu64 ")\n", q,
		       red_avg(&red, WQ_LOG2), th, (double)drops / N, p2, p1);
	}
}

static void
part2_ewma(void)
{
	const unsigned int wq[2] = { 9, 2 };
	struct rte_red_config cfg[2];
	struct rte_red red[2];
	for (int k = 0; k < 2; k++) {
		rte_red_config_init(&cfg[k], wq[k], MIN_TH, MAX_TH, MAXP_INV);
		rte_red_rt_data_init(&red[k]);
	}
	printf("\n[2] EWMA: the queue jumps to 100 packets for 300 arrivals, then to 10\n");
	printf("  arrival  queue  avg(wq_log2=9)  avg(wq_log2=2)\n");
	for (int i = 1; i <= 1200; i++) {
		unsigned int q = (i <= 300) ? 100 : 10;       /* a burst, then calm */
		if (i > 900)
			q = 100;                                  /* a second burst */
		for (int k = 0; k < 2; k++)
			rte_red_enqueue(&cfg[k], &red[k], q, 0);
		if (i % 50 == 0 || i == 10)
			printf("  %6d  %5u  %12.1f  %13.1f\n", i, q,
			       red_avg(&red[0], wq[0]), red_avg(&red[1], wq[1]));
	}
}

/* PIE on a FIFO served at 1 MB/s, fed 1000-byte packets at 1.5 MB/s. */
static void
part3_pie(void)
{
	struct rte_pie_config cfg;
	struct rte_pie pie;
	uint64_t hz = rte_get_tsc_hz();
	const uint32_t len = 1000;
	/* latency target 15 ms, update every 15 ms, 150 ms burst allowance,
	 * tail-drop at 1000 packets (the values from examples/qos_sched/profile_pie.cfg,
	 * except tailq_th, raised so PIE, not the tail, has to act) */
	int ret = rte_pie_config_init(&cfg, 15, 15, 150, 1000);
	if (ret != 0)
		rte_exit(EXIT_FAILURE, "rte_pie_config_init: %d\n", ret);
	rte_pie_rt_data_init(&pie);

	uint64_t t = 0, next_arr = 0, next_dep = 0, gap_a = hz * len / 1500000,
		 gap_d = hz * len / 1000000;
	unsigned int qlen = 0, drops = 0, tail = 0, arrivals = 0;
	printf("\n[3] PIE: qdelay_ref 15 ms, update 15 ms, max_burst 150 ms, tailq_th 1000;\n"
	       "    arrivals 1.5 MB/s, service 1 MB/s (1000-byte packets), 3 s\n");
	printf("  t(ms)  queue  real delay(ms)  PIE delay est.(ms)  drop_prob  drops in last 250 ms\n");
	for (int win = 1; win <= 12; win++) {
		uint64_t wend = (uint64_t)win * hz / 4;
		drops = tail = 0;
		while (t < wend) {
			if (next_arr <= next_dep || qlen == 0) {
				t = next_arr;
				next_arr += gap_a;
				arrivals++;
				ret = rte_pie_enqueue(&cfg, &pie, qlen, len, t);
				if (ret == 0) {
					if (qlen == 0)
						next_dep = t + gap_d;
					qlen++;
				} else {
					drops++;
					tail += ret == 1;
				}
			} else {
				t = next_dep;
				qlen--;
				/* like rte_sched: the caller updates PIE's queue size */
				pie.qlen--;
				pie.qlen_bytes -= len;
				rte_pie_dequeue(&pie, len, t);
				next_dep = qlen ? t + gap_d : UINT64_MAX;
			}
		}
		printf("  %5d  %5u  %14.1f  %18.3f  %9.4f  %u (tail %u)\n", win * 250, qlen,
		       qlen * 1000.0 * len / 1000000, 1000.0 * pie.qdelay_old / hz,
		       pie.drop_prob, drops, tail);
	}
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	rte_srand(2111);            /* reproducible rte_rand() sequence */
	part1_curve();
	part2_ewma();
	part3_pie();
	rte_eal_cleanup();
	return 0;
}
