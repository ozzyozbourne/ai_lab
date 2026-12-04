/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 22: latency_hist.c - latency percentiles, not averages.
 *
 * lcore 0 (generator) transmits one packet every 1/rate seconds into port 0,
 * a net_ring loopback port. lcore 1 (receiver) polls the same port and
 * records, per packet, "now - send time" in a log2 histogram with 8
 * sub-buckets per power of two (the idea behind HdrHistogram): constant
 * relative precision (~12%) from 10 ns to seconds in 8 KB of counters.
 *
 * Each packet carries two send times:
 *   - the INTENDED send time (the generator's schedule) in a dynamic mbuf
 *     field registered with rte_mbuf_dyn_tx_timestamp_register();
 *   - the ACTUAL send time in the packet data.
 * If the generator falls behind its own schedule, "actual" hides that delay;
 * "intended" counts it. Both histograms are printed. This generator never
 * waits for the receiver (tx into net_ring does not block), so the gap
 * between the two shows the GENERATOR's own scheduling jitter on this
 * shared VM, not true coordinated omission. Coordinated omission is a
 * generator that waits for the system under test (a closed-loop client
 * that stops sending while the server stalls) and so never takes the
 * samples that the stall would have produced.
 *
 * run.sh runs it twice: on a quiet system, then with a busy loop pinned to
 * the receiver's CPU (a noisy neighbour). Averages barely move; the tail
 * explodes.
 *
 *   ./latency_hist -l 0-1 --no-pci --no-huge -m 128 --file-prefix=ch22-lat \
 *       --vdev=net_ring0 -- [--rate PPS] [--seconds S] [--hist] [--work CYCLES]
 *   --work C  the receiver spins C TSC cycles per packet (a slower "DUT";
 *             used by loss_search.sh)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <getopt.h>
#include <inttypes.h>
#include <math.h>

#include <rte_eal.h>
#include <rte_common.h>
#include <rte_cycles.h>
#include <rte_lcore.h>
#include <rte_launch.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_mbuf_dyn.h>

#define SUB_BITS 3                     /* 8 sub-buckets per octave */
#define SUB (1 << SUB_BITS)
#define NBUCKET (64 * SUB)

struct hist {
	uint64_t cnt[NBUCKET];
	uint64_t n, max, sum;
};

static int ts_off;                     /* dynfield offset: intended TSC */
static uint64_t ts_flag;               /* its Tx flag (we do not set it) */
static volatile bool tx_done;
static uint64_t warm_tsc;              /* ignore packets sent before this */
static struct hist h_int, h_act;      /* written by lcore 1 only */
static uint64_t rx_pkts;
static uint64_t work_cyc;              /* --work: simulated per-packet cost */

static double
cyc2ns_d(uint64_t c)
{
	return (double)c * 1e9 / rte_get_tsc_hz();
}

/* bucket index: octave = position of the top bit, then the next 3 bits */
static inline unsigned int
bucket(uint64_t v)
{
	unsigned int msb;

	if (v < SUB)
		return (unsigned int)v;
	msb = 63 - __builtin_clzll(v);
	return (msb - SUB_BITS + 1) * SUB + (unsigned int)((v >> (msb - SUB_BITS)) & (SUB - 1));
}

/* lowest value that falls in bucket b (inverse of bucket()) */
static inline uint64_t
bucket_lo(unsigned int b)
{
	unsigned int oct = b / SUB, sub = b % SUB;

	if (oct == 0)
		return sub;
	return (uint64_t)(SUB + sub) << (oct - 1);
}

static inline void
hist_add(struct hist *h, uint64_t v)
{
	h->cnt[bucket(v)]++;
	h->n++;
	h->sum += v;
	if (v > h->max)
		h->max = v;
}

/* value at quantile q: walk the cumulative counts */
static double
hist_pct_ns(const struct hist *h, double q)
{
	uint64_t want = (uint64_t)ceil(q * h->n), acc = 0;
	unsigned int b;

	for (b = 0; b < NBUCKET; b++) {
		acc += h->cnt[b];
		if (acc >= want && h->cnt[b])
			return cyc2ns_d(bucket_lo(b + 1));  /* bucket upper edge */
	}
	return 0;
}

static int
rx_main(void *arg)
{
	struct rte_mbuf *m[32];
	uint16_t n, i;

	(void)arg;
	for (;;) {
		bool done = tx_done;     /* read the flag BEFORE polling: a
					  * packet sent before the flag was set
					  * is then guaranteed to be seen */
		n = rte_eth_rx_burst(0, 0, m, 32);
		if (n == 0) {
			if (done)
				break;
			continue;
		}
		/* _precise: a fence stops rdtsc from executing before the ring
		 * loads above, which could make 'now' older than the stamp */
		uint64_t now = rte_rdtsc_precise();
		for (i = 0; i < n; i++) {
			uint64_t intended = *RTE_MBUF_DYNFIELD(m[i], ts_off, uint64_t *);
			uint64_t actual = *rte_pktmbuf_mtod(m[i], uint64_t *);

			if (intended >= warm_tsc) {
				/* never let a tiny cross-CPU TSC skew wrap around */
				hist_add(&h_int, now > intended ? now - intended : 0);
				hist_add(&h_act, now > actual ? now - actual : 0);
			}
			rte_pktmbuf_free(m[i]);
			if (work_cyc) {        /* pretend to route the packet */
				uint64_t t = rte_rdtsc();
				while (rte_rdtsc() - t < work_cyc)
					;
			}
		}
		rx_pkts += n;
	}
	return 0;
}

static void
print_hist(const char *name, const struct hist *h, bool table)
{
	printf("%-24s n=%-8" PRIu64 " mean %8.2f us  p50 %8.2f  p90 %8.2f  p99 %8.2f  "
	       "p99.9 %9.2f  max %9.2f us\n", name, h->n,
	       cyc2ns_d(h->n ? h->sum / h->n : 0) / 1000,
	       hist_pct_ns(h, 0.50) / 1000, hist_pct_ns(h, 0.90) / 1000,
	       hist_pct_ns(h, 0.99) / 1000, hist_pct_ns(h, 0.999) / 1000,
	       cyc2ns_d(h->max) / 1000);
	if (!table)
		return;
	/* one line per octave (power of two) so the table stays short */
	printf("  %-22s %10s  %s\n", "bucket (us)", "count", "log10 bar");
	for (unsigned int oct = 0; oct < 64; oct++) {
		uint64_t c = 0;
		unsigned int s;

		for (s = 0; s < SUB; s++)
			c += h->cnt[oct * SUB + s];
		if (c == 0)
			continue;
		printf("  [%9.3f, %9.3f) %10" PRIu64 "  ", cyc2ns_d(bucket_lo(oct * SUB)) / 1000,
		       cyc2ns_d(bucket_lo((oct + 1) * SUB)) / 1000, c);
		for (s = 0; s < (unsigned int)(log10((double)c) * 6) + 1; s++)
			putchar('#');
		putchar('\n');
	}
}

int
main(int argc, char **argv)
{
	static const struct option lopts[] = {
		{"rate", required_argument, NULL, 'r'},
		{"seconds", required_argument, NULL, 's'},
		{"hist", no_argument, NULL, 'h'},
		{"work", required_argument, NULL, 'w'},
		{NULL, 0, NULL, 0}
	};
	struct rte_eth_conf conf = {0};
	struct rte_mempool *pool;
	uint64_t rate = 200000, seconds = 3, hz, period, next, end, sent = 0, drops = 0;
	uint64_t late = 0, warm_drops = 0, gen_skipped = 0;
	bool table = false;
	int ret, opt;

	ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	while ((opt = getopt_long(argc, argv, "", lopts, NULL)) != -1) {
		if (opt == 'r') rate = strtoull(optarg, NULL, 0);
		else if (opt == 's') seconds = strtoull(optarg, NULL, 0);
		else if (opt == 'h') table = true;
		else if (opt == 'w') work_cyc = strtoull(optarg, NULL, 0);
		else rte_exit(EXIT_FAILURE, "bad option\n");
	}
	if (rte_lcore_count() < 2 || rte_eth_dev_count_avail() < 1)
		rte_exit(EXIT_FAILURE, "need -l 0-1 and --vdev=net_ring0\n");

	/* the dynamic field the PMD would read for Tx scheduling; we only use
	 * its storage (we never set ts_flag, so no PMD acts on it) */
	if (rte_mbuf_dyn_tx_timestamp_register(&ts_off, &ts_flag) < 0)
		rte_exit(EXIT_FAILURE, "dynfield register failed\n");

	pool = rte_pktmbuf_pool_create("pool", 8191, 256, 0,
				       RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (pool == NULL || rte_eth_dev_configure(0, 1, 1, &conf) < 0 ||
	    rte_eth_rx_queue_setup(0, 0, 1024, 0, NULL, pool) < 0 ||
	    rte_eth_tx_queue_setup(0, 0, 1024, 0, NULL) < 0 ||
	    rte_eth_dev_start(0) < 0)
		rte_exit(EXIT_FAILURE, "port setup failed\n");

	hz = rte_get_tsc_hz();
	period = hz / rate;
	printf("latency_hist: %" PRIu64 " pkt/s for %" PRIu64 " s, generator lcore %u -> "
	       "net_ring -> receiver lcore 1; dynfield offset %d\n",
	       rate, seconds, rte_lcore_id(), ts_off);
	fflush(stdout);

	next = rte_rdtsc() + hz / 10;
	warm_tsc = next + hz / 5;                 /* drop the first 200 ms */
	end = next + seconds * hz;
	rte_eal_remote_launch(rx_main, NULL, 1);

	while (next < end) {
		struct rte_mbuf *m;
		uint64_t now = rte_rdtsc();

		if (now < next)
			continue;                         /* wait for the schedule */
		if (now - next > period)
			late++;                           /* behind schedule */
		if (now - next > 64 * period) {
			/* The GENERATOR was stalled (descheduled) for more than
			 * 64 packet times. A hardware tester never stalls; if we
			 * sent the backlog now, the burst would overflow the ring
			 * and we would blame the receiver. Trade-off: skipping
			 * these slots is itself an omission (those samples are
			 * never taken), so the count MUST be reported. */
			uint64_t miss = (now - next) / period;

			gen_skipped += miss;
			next += miss * period;
		}
		m = rte_pktmbuf_alloc(pool);
		if (m == NULL) {
			drops++;
		} else {
			uint64_t *p = (uint64_t *)rte_pktmbuf_append(m, 64);

			*RTE_MBUF_DYNFIELD(m, ts_off, uint64_t *) = next;  /* intended */
			p[0] = rte_rdtsc();                                  /* actual */
			if (rte_eth_tx_burst(0, 0, &m, 1) == 1)
				sent++;
			else {
				/* ring full: the receiver fell behind. Count it
				 * only after the warm-up, like the histograms */
				if (next >= warm_tsc)
					drops++;
				else
					warm_drops++;
				rte_pktmbuf_free(m);
			}
		}
		next += period;
	}
	tx_done = true;
	rte_eal_wait_lcore(1);

	printf("sent %" PRIu64 ", received %" PRIu64 ", dropped at tx %" PRIu64
	       " (+%" PRIu64 " during warm-up), generator late %" PRIu64
	       " times, slots skipped after generator stalls %" PRIu64 "\n",
	       sent, rx_pkts, drops, warm_drops, late, gen_skipped);
	/* one machine-readable line for loss_search.sh */
	printf("RESULT rate=%" PRIu64 " sent=%" PRIu64 " rx=%" PRIu64 " drops=%" PRIu64
	       " p99_us=%.2f\n", rate, sent, rx_pkts, drops, hist_pct_ns(&h_int, 0.99) / 1000);
	print_hist("from INTENDED send time", &h_int, table);
	print_hist("from ACTUAL send time", &h_act, false);

	rte_eth_dev_stop(0);
	rte_eth_dev_close(0);
	rte_eal_cleanup();
	return 0;
}
