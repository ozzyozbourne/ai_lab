/* SPDX-License-Identifier: BSD-3-Clause
 *
 * meter_demo.c - Chapter 21: the three lib/meter algorithms side by side.
 *
 * A meter does not look at a clock by itself: every check gets the current
 * time (in TSC cycles) and the packet length (in bytes) from the caller.
 * That lets us drive the meters with SYNTHETIC time: we pretend that
 * 1500-byte packets arrive exactly every "gap" cycles, which gives perfectly
 * reproducible output on any machine.
 *
 *   part 1  colour timeline of the first 24 packets at 2x CIR, with the
 *           token bucket levels (C, E or P) after each packet
 *   part 2  colour counts per 100 ms window, 1 s at 2x CIR
 *   part 3  steady-state colour shares for offered loads 0.5x .. 3x CIR
 *   part 4  colour-aware mode: a packet that arrives yellow never leaves green
 *   part 5  cost of one check in real cycles (median of 5 runs, min, max)
 *
 * run: ./meter_demo -l 0 --no-pci --no-huge -m 64 --file-prefix=ch21-meter
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_cycles.h>
#include <rte_meter.h>

#define PKT_LEN 1500u                  /* bytes per packet */
#define CIR     1000000ull             /* 1 MB/s committed rate */

/* All three meters share CIR = 1 MB/s and a 15 kB committed bucket.
 * srTCM (RFC 2697): one rate, a second "excess" bucket E fed only by
 *                   tokens that overflow from C.
 * trTCM (RFC 2698): two rates; P (peak) bucket refilled at PIR, C at CIR.
 *                   Red = above PIR, yellow = between CIR and PIR.
 * RFC 4115 trTCM:   two rates; E bucket refilled at EIR (on top of CIR). */
static struct rte_meter_srtcm_params srp = {
	.cir = CIR, .cbs = 15000, .ebs = 30000 };
static struct rte_meter_trtcm_params trp = {
	.cir = CIR, .pir = 1500000, .cbs = 15000, .pbs = 15000 };
static struct rte_meter_trtcm_rfc4115_params r4p = {
	.cir = CIR, .eir = 500000, .cbs = 15000, .ebs = 15000 };

/* Profiles: the read-only, shareable part (rates converted into
 * "bytes per period of N cycles" once, so the fast path never divides by a
 * rate). One profile can serve millions of flows. */
static struct rte_meter_srtcm_profile sr_prof;
static struct rte_meter_trtcm_profile tr_prof;
static struct rte_meter_trtcm_rfc4115_profile r4_prof;

/* Per-flow run-time state: bucket levels and last-update time (32 bytes). */
struct meters {
	struct rte_meter_srtcm sr;
	struct rte_meter_trtcm tr;
	struct rte_meter_trtcm_rfc4115 r4;
};

static const char cname[] = "GYR";

static void
meters_init(struct meters *m)
{
	/* rte_meter_*_config() fills both buckets and stamps them with "now"
	 * (rte_get_tsc_cycles()); our synthetic clock must start there too. */
	if (rte_meter_srtcm_config(&m->sr, &sr_prof) != 0 ||
	    rte_meter_trtcm_config(&m->tr, &tr_prof) != 0 ||
	    rte_meter_trtcm_rfc4115_config(&m->r4, &r4_prof) != 0)
		rte_exit(EXIT_FAILURE, "meter config failed\n");
}

/* Steady-state colour shares for one offered load (x CIR). We start the
 * meters, run 1 s of warm-up so the initial full buckets are spent, then
 * count colours for 4 s of synthetic time. */
static void
sweep_point(double load, uint64_t hz)
{
	struct meters m;
	unsigned int s[3] = {0}, t[3] = {0}, r[3] = {0}, n = 0;
	uint64_t gap = (uint64_t)((double)hz * PKT_LEN / (load * CIR));
	uint64_t now, warm_end, end;

	meters_init(&m);
	now = rte_get_tsc_cycles();
	m.sr.time = m.tr.time_tc = m.tr.time_tp = now;   /* align clocks */
	m.r4.time_tc = m.r4.time_te = now;
	warm_end = now + hz;
	end = warm_end + 4 * hz;
	while (now < end) {
		now += gap;
		enum rte_color a = rte_meter_srtcm_color_blind_check(&m.sr, &sr_prof, now, PKT_LEN);
		enum rte_color b = rte_meter_trtcm_color_blind_check(&m.tr, &tr_prof, now, PKT_LEN);
		enum rte_color c = rte_meter_trtcm_rfc4115_color_blind_check(&m.r4, &r4_prof,
									      now, PKT_LEN);
		if (now < warm_end)
			continue;
		s[a]++; t[b]++; r[c]++; n++;
	}
	printf("  %4.2fx  %3.0f %3.0f %3.0f    %3.0f %3.0f %3.0f    %3.0f %3.0f %3.0f\n", load,
	       100.0 * s[0] / n, 100.0 * s[1] / n, 100.0 * s[2] / n,
	       100.0 * t[0] / n, 100.0 * t[1] / n, 100.0 * t[2] / n,
	       100.0 * r[0] / n, 100.0 * r[1] / n, 100.0 * r[2] / n);
}

static int
cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	uint64_t hz = rte_get_tsc_hz();
	if (rte_meter_srtcm_profile_config(&sr_prof, &srp) != 0 ||
	    rte_meter_trtcm_profile_config(&tr_prof, &trp) != 0 ||
	    rte_meter_trtcm_rfc4115_profile_config(&r4_prof, &r4p) != 0)
		rte_exit(EXIT_FAILURE, "profile config failed\n");

	printf("TSC %" PRIu64 " Hz. Profile: srTCM cir_period=%" PRIu64
	       " cycles, cir_bytes_per_period=%" PRIu64 "\n",
	       hz, sr_prof.cir_period, sr_prof.cir_bytes_per_period);
	printf("Meters: srTCM CIR 1 MB/s CBS 15000 EBS 30000 | trTCM CIR 1 MB/s "
	       "PIR 1.5 MB/s CBS 15000 PBS 15000 | RFC4115 CIR 1 MB/s EIR 0.5 MB/s "
	       "CBS 15000 EBS 15000\n");

	/* ---------- part 1: packet-by-packet timeline at 2x CIR ---------- */
	struct meters m;
	uint64_t gap = hz * PKT_LEN / (2 * CIR);       /* 2 MB/s offered */
	meters_init(&m);
	uint64_t now = rte_get_tsc_cycles();
	m.sr.time = m.tr.time_tc = m.tr.time_tp = now;
	m.r4.time_tc = m.r4.time_te = now;

	printf("\n[1] first 24 packets, 1500 B every %.2f ms (2x CIR); buckets in bytes after the packet\n",
	       1000.0 * gap / hz);
	printf("  pkt  t(ms)  srTCM   C     E   | trTCM   C     P   | RFC4115  C     E\n");
	for (int i = 0; i < 24; i++) {
		now += gap;
		enum rte_color a = rte_meter_srtcm_color_blind_check(&m.sr, &sr_prof, now, PKT_LEN);
		enum rte_color b = rte_meter_trtcm_color_blind_check(&m.tr, &tr_prof, now, PKT_LEN);
		enum rte_color c = rte_meter_trtcm_rfc4115_color_blind_check(&m.r4, &r4_prof,
									      now, PKT_LEN);
		/* the bucket fields are in the public header (struct rte_meter_srtcm
		 * etc.); we only READ them here, to show what the meter thinks. */
		printf("  %3d  %5.2f    %c  %5" PRIu64 " %5" PRIu64 " |   %c  %5" PRIu64 " %5" PRIu64
		       " |    %c  %5" PRIu64 " %5" PRIu64 "\n",
		       i + 1, 1000.0 * (i + 1) * gap / hz,
		       cname[a], m.sr.tc, m.sr.te, cname[b], m.tr.tc, m.tr.tp,
		       cname[c], m.r4.tc, m.r4.te);
	}

	/* ---------- part 2: per-100 ms windows, 1 s at 2x CIR ---------- */
	meters_init(&m);
	now = rte_get_tsc_cycles();
	m.sr.time = m.tr.time_tc = m.tr.time_tp = now;
	m.r4.time_tc = m.r4.time_te = now;
	printf("\n[2] colour counts per 100 ms window at 2x CIR (133 packets per window)\n");
	printf("  t(ms)  srTCM[G Y R]   trTCM[G Y R]   RFC4115[G Y R]\n");
	for (int win = 0; win < 10; win++) {
		unsigned int s[3] = {0}, t[3] = {0}, r[3] = {0};
		for (unsigned int i = 0; i < 2 * CIR / PKT_LEN / 10; i++) {
			now += gap;
			s[rte_meter_srtcm_color_blind_check(&m.sr, &sr_prof, now, PKT_LEN)]++;
			t[rte_meter_trtcm_color_blind_check(&m.tr, &tr_prof, now, PKT_LEN)]++;
			r[rte_meter_trtcm_rfc4115_color_blind_check(&m.r4, &r4_prof, now, PKT_LEN)]++;
		}
		printf("  %5d   %3u %3u %3u    %3u %3u %3u    %3u %3u %3u\n", (win + 1) * 100,
		       s[0], s[1], s[2], t[0], t[1], t[2], r[0], r[1], r[2]);
	}

	/* ---------- part 3: steady-state shares vs offered load ---------- */
	printf("\n[3] steady-state colour share in %% (after 1 s warm-up, 4 s measured)\n");
	printf("  load    srTCM[G  Y  R]   trTCM[G  Y  R]  RFC4115[G  Y  R]\n");
	const double loads[] = { 0.5, 0.9, 1.0, 1.25, 1.5, 2.0, 3.0 };
	for (unsigned int i = 0; i < RTE_DIM(loads); i++)
		sweep_point(loads[i], hz);

	/* ---------- part 4: colour-aware ---------- */
	/* At HALF the CIR every packet is green in colour-blind mode. In
	 * colour-aware mode the meter never improves a colour: a packet that
	 * was already marked yellow upstream can stay yellow or become red. */
	{
		struct rte_meter_srtcm a;
		unsigned int out[3][3] = {{0}};
		uint64_t g2 = hz * PKT_LEN / (CIR / 2);
		rte_meter_srtcm_config(&a, &sr_prof);
		now = a.time;
		for (int i = 0; i < 300; i++) {
			enum rte_color in = (enum rte_color)(i % 3);   /* G, Y, R, G, ... */
			now += g2;
			out[in][rte_meter_srtcm_color_aware_check(&a, &sr_prof, now, PKT_LEN, in)]++;
		}
		printf("\n[4] srTCM colour-aware at 0.5x CIR, 100 packets of each input colour\n");
		printf("  input -> output  G   Y   R\n");
		for (int in = 0; in < 3; in++)
			printf("      %c          %3u %3u %3u\n", cname[in],
			       out[in][0], out[in][1], out[in][2]);
	}

	/* ---------- part 5: what does one check cost? ---------- */
	{
		enum { N = 1000000, RUNS = 5 };
		uint64_t cyc[3][RUNS];
		volatile unsigned int sink = 0;
		for (int run = 0; run < RUNS; run++) {
			meters_init(&m);
			uint64_t t0, t = rte_get_tsc_cycles();
			t0 = rte_rdtsc_precise();
			for (int i = 0; i < N; i++)
				sink += rte_meter_srtcm_color_blind_check(&m.sr, &sr_prof,
									  t += 97, 64);
			cyc[0][run] = (rte_rdtsc_precise() - t0);
			t0 = rte_rdtsc_precise();
			for (int i = 0; i < N; i++)
				sink += rte_meter_trtcm_color_blind_check(&m.tr, &tr_prof,
									  t += 97, 64);
			cyc[1][run] = (rte_rdtsc_precise() - t0);
			t0 = rte_rdtsc_precise();
			for (int i = 0; i < N; i++)
				sink += rte_meter_trtcm_rfc4115_color_blind_check(&m.r4, &r4_prof,
										  t += 97, 64);
			cyc[2][run] = (rte_rdtsc_precise() - t0);
		}
		printf("\n[5] cycles per colour-blind check, 1M checks, median of %d runs (min, max)\n",
		       RUNS);
		const char *nm[] = { "srTCM", "trTCM", "RFC4115" };
		for (int k = 0; k < 3; k++) {
			qsort(cyc[k], RUNS, sizeof(uint64_t), cmp_u64);
			printf("  %-8s %5.1f (%.1f, %.1f)\n", nm[k], (double)cyc[k][RUNS / 2] / N,
			       (double)cyc[k][0] / N, (double)cyc[k][RUNS - 1] / N);
		}
		(void)sink;
	}

	rte_eal_cleanup();
	return 0;
}
