/* SPDX-License-Identifier: BSD-3-Clause
 *
 * desc_ring_sim.c - Chapter 23: a software model of a NIC RX descriptor ring.
 *
 * Part 1 (live, two lcores): lcore 1 plays the NIC, lcore 0 plays the PMD.
 *   They share a ring of descriptors exactly like a real NIC and driver:
 *     - the PMD gives empty buffers to the "NIC" by writing a buffer address
 *       into a descriptor and later advancing the TAIL "register";
 *     - the NIC writes a packet into the buffer, writes the length, and only
 *       then sets the DD (descriptor done) bit;
 *     - the PMD polls the DD bit, takes the mbuf, puts a fresh mbuf into the
 *       descriptor ("refill"), and writes TAIL only when it holds more than
 *       rx_free_thresh descriptors (batching the expensive doorbell).
 *   Every packet carries a sequence number so torn or reordered reads are
 *   detected. Here both sides are CPUs, so the ordering uses C11
 *   release/acquire. The comments mark where a real PMD talking to a real
 *   device uses rte_io_rmb()/rte_io_wmb()/rte_write32() instead.
 *
 * Part 2 (deterministic model): a virtual-time simulation of the same ring
 *   with bursty arrivals, a per-packet processing cost and a per-doorbell
 *   cost. It prints doorbells per 1000 packets and imissed for several
 *   rx_free_thresh values and loads. No timing noise: same input, same output.
 *
 * Usage:
 *   ./desc_ring_sim -l 0-1 --no-pci --no-huge -m 128 --file-prefix=ch23-sim \
 *        [-- [--load=PCT] [--scan] [--skip-live]]
 *     --load=PCT  only model this load (percent of nominal PMD capacity)
 *     --scan      scan rx_free_thresh 0..224 in steps of 8 (exercise 2)
 *     --skip-live skip part 1
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_lcore.h>
#include <rte_launch.h>
#include <rte_cycles.h>
#include <rte_mbuf.h>
#include <rte_mempool.h>
#include <rte_stdatomic.h>
#include <rte_io.h>
#include <rte_debug.h>
#include <rte_errno.h>

/* ------------------------------------------------------------------ */
/* Part 1: a live ring shared by two lcores                            */
/* ------------------------------------------------------------------ */

#define RING_SIZE   256          /* descriptors, power of two          */
#define RING_MASK   (RING_SIZE - 1)
#define BURST       32
#define DESC_DD     0x1          /* "descriptor done" status bit         */

/* One RX descriptor. A real one (e.g. union ci_rx_desc in
 * drivers/net/intel/common/desc.h) is 16 or 32 bytes: a "read" format
 * written by software (buffer IOVA) and a "write-back" format written by
 * the NIC (length, status bits, RSS hash, packet type...). */
struct toy_rx_desc {
	uint64_t buf_addr;                 /* written by the PMD (refill)   */
	uint16_t pkt_len;                  /* written by the NIC            */
	RTE_ATOMIC(uint16_t) status;       /* DD bit, written by the NIC     */
	uint32_t pad;
};

struct live_ring {
	struct toy_rx_desc desc[RING_SIZE];
	struct rte_mbuf *sw_ring[RING_SIZE];   /* mbuf behind each desc   */
	/* The TAIL "register": index of the last descriptor the NIC may use.
	 * On real hardware this is an MMIO register in a PCI BAR. */
	RTE_ATOMIC(uint32_t) tail;
	RTE_ATOMIC(int) stop;
	/* NIC-side counters (the NIC owns them) */
	uint64_t nic_sent, nic_imissed;
};

static struct live_ring R __rte_cache_aligned;

/* The "NIC": runs on lcore 1. Like an Intel NIC it owns the descriptors
 * from its HEAD up to, but not including, TAIL. When HEAD reaches TAIL it
 * has no empty buffer left and the packet is dropped: imissed. */
static int
nic_main(void *arg __rte_unused)
{
	uint32_t head = 0;
	uint64_t seq = 0;

	while (!rte_atomic_load_explicit(&R.stop, rte_memory_order_relaxed)) {
		/* read TAIL: acquire pairs with the PMD's release store, so the
		 * buffer addresses written before TAIL are visible to us. A real
		 * NIC reads the descriptor by DMA after seeing the tail write. */
		uint32_t tail = rte_atomic_load_explicit(&R.tail,
				rte_memory_order_acquire);
		seq++;
		if (head == tail) {
			R.nic_imissed++;          /* no free descriptor: drop  */
			rte_pause();
			continue;
		}
		struct toy_rx_desc *d = &R.desc[head];
		uint64_t *payload = (uint64_t *)(uintptr_t)d->buf_addr;

		payload[0] = seq;                 /* 1. "DMA" the packet data   */
		d->pkt_len = 64;                  /* 2. write-back length       */
		/* 3. set DD last. A PCIe device guarantees its own DMA writes
		 * land in order; between two CPUs we need release ordering. */
		rte_atomic_store_explicit(&d->status, DESC_DD,
				rte_memory_order_release);
		R.nic_sent++;
		head = (head + 1) & RING_MASK;
	}
	return 0;
}

struct pmd_counters {
	uint64_t rx, doorbells, bad_seq, nombuf;
};

/* The PMD's receive function, shaped like ice_recv_pkts() and
 * i40e_recv_pkts(): scan DD bits, swap mbufs, refill, batch the tail. */
static uint16_t
pmd_rx_burst(struct rte_mempool *mp, uint32_t *rx_tail, uint16_t *nb_hold,
	     uint16_t rx_free_thresh, struct rte_mbuf **pkts, uint16_t n,
	     struct pmd_counters *c)
{
	uint16_t nb_rx = 0;
	uint32_t id = *rx_tail;

	while (nb_rx < n) {
		struct toy_rx_desc *d = &R.desc[id];

		/* (a) Is the descriptor done? Acquire: the length and payload
		 * the NIC wrote before DD must be visible once we see DD.
		 * Real PMD: read status from DMA memory, then rte_io_rmb()
		 * (virtio: virtio_rmb()) before reading the other fields. */
		if (!(rte_atomic_load_explicit(&d->status,
				rte_memory_order_acquire) & DESC_DD))
			break;

		/* (b) Get a replacement buffer before giving the old one away.
		 * If the pool is empty the packet stays in the ring
		 * (real PMDs count rx_mbuf_alloc_failed -> stats.rx_nombuf). */
		struct rte_mbuf *nmb = rte_mbuf_raw_alloc(mp);
		if (nmb == NULL) {
			c->nombuf++;
			break;
		}
		struct rte_mbuf *m = R.sw_ring[id];
		m->data_len = m->pkt_len = d->pkt_len;
		pkts[nb_rx++] = m;

		/* (c) Refill: new buffer address, clear status. The NIC may not
		 * use it until TAIL moves past this index. */
		R.sw_ring[id] = nmb;
		d->buf_addr = (uint64_t)(uintptr_t)rte_pktmbuf_mtod(nmb, void *);
		d->status = 0;
		id = (id + 1) & RING_MASK;
	}
	*rx_tail = id;

	/* (d) Doorbell batching: like "if (nb_hold > rxq->rx_free_thresh)"
	 * in drivers/net/intel/ice/ice_rxtx.c. New TAIL = next index to
	 * process minus one, so the NIC gets everything we refilled except
	 * the last descriptor (the one-slot gap). */
	*nb_hold += nb_rx;
	if (*nb_hold > rx_free_thresh) {
		uint32_t new_tail = (id - 1) & RING_MASK;
		/* Real PMD, MMIO doorbell:
		 *     rte_io_wmb();                         descriptors first
		 *     rte_write32_relaxed(new_tail, qrx_tail);  then the tail
		 * which is exactly rte_write32(new_tail, qrx_tail).
		 * On x86 rte_io_wmb() is only a compiler barrier, because x86
		 * stores are not reordered with other stores; on Arm it is
		 * "dmb oshst". Between two CPUs (this model) the contract is a
		 * release store paired with the reader's acquire load: device
		 * barriers are not the API for CPU-to-CPU ordering. */
		rte_io_wmb(); /* no-op here on x86; shown for its position */
		rte_atomic_store_explicit(&R.tail, new_tail,
				rte_memory_order_release);
		*nb_hold = 0;
		c->doorbells++;
	}
	return nb_rx;
}

static void
run_live(struct rte_mempool *mp, unsigned int nic_lcore, uint16_t thresh)
{
	struct pmd_counters c = {0};
	uint32_t rx_tail = 0;
	uint16_t nb_hold = 0;
	uint64_t expect = 0, t_end;
	struct rte_mbuf *pkts[BURST];

	memset(&R, 0, sizeof(R));
	/* Fill the whole ring with buffers (what dev_start does), then give
	 * the NIC descriptors 0..RING_SIZE-2 by writing TAIL = RING_SIZE-1.
	 * One descriptor always stays with software, so HEAD==TAIL can only
	 * mean "no buffers left" (ice_rxtx.c writes nb_rx_desc - 1 too). */
	for (unsigned int i = 0; i < RING_SIZE; i++) {
		struct rte_mbuf *m = rte_mbuf_raw_alloc(mp);
		if (m == NULL)
			rte_exit(EXIT_FAILURE, "prefill failed\n");
		R.sw_ring[i] = m;
		R.desc[i].buf_addr = (uint64_t)(uintptr_t)rte_pktmbuf_mtod(m, void *);
	}
	rte_atomic_store_explicit(&R.tail, RING_SIZE - 1, rte_memory_order_release);

	rte_eal_remote_launch(nic_main, NULL, nic_lcore);

	t_end = rte_get_tsc_cycles() + rte_get_tsc_hz() / 5;   /* 200 ms */
	while (rte_get_tsc_cycles() < t_end) {
		uint16_t n = pmd_rx_burst(mp, &rx_tail, &nb_hold, thresh,
					  pkts, BURST, &c);
		for (uint16_t i = 0; i < n; i++) {
			/* the NIC numbers every attempt (sent or dropped), so a
			 * correct ring shows strictly increasing numbers */
			uint64_t s = *rte_pktmbuf_mtod(pkts[i], uint64_t *);
			if (s <= expect)
				c.bad_seq++;
			expect = s;
		}
		c.rx += n;
		if (n)
			rte_pktmbuf_free_bulk(pkts, n);
	}
	rte_atomic_store_explicit(&R.stop, 1, rte_memory_order_relaxed);
	rte_eal_mp_wait_lcore();

	/* give the ring's mbufs back */
	for (unsigned int i = 0; i < RING_SIZE; i++)
		rte_pktmbuf_free(R.sw_ring[i]);

	printf("  rx_free_thresh=%-3u received=%-9" PRIu64 " doorbells=%-8" PRIu64
	       " pkts/doorbell=%-6.1f nic_imissed(attempts)=%-10" PRIu64
	       " torn/out-of-order=%" PRIu64 "\n",
	       thresh, c.rx, c.doorbells,
	       c.doorbells ? (double)c.rx / c.doorbells : 0.0,
	       R.nic_imissed, c.bad_seq);
}

/* ------------------------------------------------------------------ */
/* Part 2: deterministic model in virtual time                         */
/* ------------------------------------------------------------------ */

/* Model parameters (assumptions, not measurements):              */
#define M_RING     256
#define M_BURST    32
#define C_POLL     20.0   /* ns per rx_burst call (fixed overhead)      */
#define C_PKT      50.0   /* ns of work per packet -> 20 Mpps capacity  */
#define C_DOORBELL 150.0  /* ns per tail write (uncached MMIO + fence)  */
#define WIRE_GAP   6.7    /* ns between packets inside a train (~100G)  */
#define M_PKTS     2000000ULL

struct model_out {
	uint64_t rx, imissed, doorbells;
	double busy_ns, t_ns;
};

static uint64_t lcg_state;
static inline uint32_t lcg(void)
{
	lcg_state = lcg_state * 6364136223846793005ULL + 1442695040888963407ULL;
	return (uint32_t)(lcg_state >> 33);
}

/* Arrivals come in trains of 1..63 packets (mean 32) back to back at
 * WIRE_GAP, separated by idle gaps sized so the mean rate is
 * load * (1e9 / C_PKT) packets per second. */
static void
model_run(double load, unsigned int thresh, struct model_out *o)
{
	double rate = load * (1e9 / C_PKT) / 1e9;       /* pkts per ns     */
	double next_arrival = 0, t = 0;
	unsigned int train_left = 0;
	uint64_t generated = 0;
	/* ring state: descriptors in three groups (sum = M_RING - 1)     */
	unsigned int avail = M_RING - 1; /* owned by NIC, empty buffers  */
	unsigned int done = 0;           /* DD set, waiting for the PMD  */
	unsigned int hold = 0;           /* refilled, tail not written    */

	memset(o, 0, sizeof(*o));
	lcg_state = 42;

	/* deliver every arrival up to time 'until' into the ring */
#define ADVANCE(until) do {                                              \
	while (generated < M_PKTS && next_arrival <= (until)) {          \
		if (avail) { avail--; done++; } else o->imissed++;       \
		generated++;                                             \
		if (train_left == 0) {                                   \
			train_left = 1 + lcg() % 63;                     \
			next_arrival += train_left / rate -              \
					(train_left - 1) * WIRE_GAP;     \
		} else {                                                 \
			next_arrival += WIRE_GAP;                        \
		}                                                        \
		train_left--;                                            \
	}                                                                \
} while (0)

	while (generated < M_PKTS || done) {
		ADVANCE(t);
		unsigned int n = done < M_BURST ? done : M_BURST;
		if (n == 0) {           /* empty poll: jump to next arrival */
			t = next_arrival > t + C_POLL ? next_arrival : t + C_POLL;
			continue;
		}
		double work = C_POLL + n * C_PKT;
		ADVANCE(t + work);      /* the wire keeps going while we work */
		t += work;
		o->busy_ns += work;
		done -= n;
		hold += n;
		o->rx += n;
		if (hold > thresh) {    /* the doorbell gives 'hold' back   */
			t += C_DOORBELL;
			o->busy_ns += C_DOORBELL;
			ADVANCE(t);
			avail += hold;
			hold = 0;
			o->doorbells++;
		}
	}
	o->t_ns = t;
#undef ADVANCE
}

static void
model_table(int only_load, int scan)
{
	static const int loads[] = {50, 80, 95};
	static const unsigned int th_default[] = {0, 4, 8, 16, 32, 64, 128, 192, 224};
	unsigned int th_scan[29];
	const unsigned int *ths = th_default;
	unsigned int nth = RTE_DIM(th_default);

	if (scan) {
		for (unsigned int i = 0; i < RTE_DIM(th_scan); i++)
			th_scan[i] = i * 8;
		ths = th_scan;
		nth = RTE_DIM(th_scan);
	}
	printf("\nPart 2: deterministic model (ring=%d, burst=%d, %.0f ns/pkt, "
	       "%.0f ns/doorbell, trains of 1..63 pkts, %llu pkts per cell)\n",
	       M_RING, M_BURST, C_PKT, C_DOORBELL, M_PKTS);
	/* widths match the row format below: one header per column */
	printf("  %-4s  %-15s %-12s %-7s %8s  %8s\n", "load", "rx_free_thresh",
	       "doorbells/1k", "imissed", "imissed%", "pmd_busy");
	for (unsigned int l = 0; l < RTE_DIM(loads); l++) {
		if (only_load && loads[l] != only_load && !scan)
			continue;
		if (scan && l > 0)
			break;
		double load = (only_load ? only_load : loads[l]) / 100.0;
		for (unsigned int i = 0; i < nth; i++) {
			struct model_out o;
			model_run(load, ths[i], &o);
			printf("  %3.0f%%  %-15u %-12.1f %-7" PRIu64 " %7.2f%%  %7.1f%%\n",
			       load * 100, ths[i], 1000.0 * o.doorbells / o.rx,
			       o.imissed, 100.0 * o.imissed / (o.rx + o.imissed),
			       100.0 * o.busy_ns / o.t_ns);
		}
	}
}

int
main(int argc, char **argv)
{
	int ret = rte_eal_init(argc, argv);
	int only_load = 0, scan = 0, skip_live = 0;

	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;
	for (int i = 1; i < argc; i++) {
		if (!strncmp(argv[i], "--load=", 7))
			only_load = atoi(argv[i] + 7);
		else if (!strcmp(argv[i], "--scan"))
			scan = 1;
		else if (!strcmp(argv[i], "--skip-live"))
			skip_live = 1;
	}

	if (!skip_live) {
		unsigned int nic = rte_get_next_lcore(-1, 1, 0);
		if (nic >= RTE_MAX_LCORE)
			rte_exit(EXIT_FAILURE, "need 2 lcores (-l 0-1)\n");
		/* 256 in the ring + 32 in flight + cache slack */
		struct rte_mempool *mp = rte_pktmbuf_pool_create("sim_pool",
				1023, 0, 0, RTE_MBUF_DEFAULT_BUF_SIZE,
				rte_socket_id());
		if (mp == NULL)
			rte_exit(EXIT_FAILURE, "pool: %s\n", rte_strerror(rte_errno));
		printf("Part 1: live ring, NIC on lcore %u, PMD on lcore %u, "
		       "ring=%d, burst=%d, 200 ms per run\n",
		       nic, rte_lcore_id(), RING_SIZE, BURST);
		static const uint16_t th[] = {0, 32, 128};
		for (unsigned int i = 0; i < RTE_DIM(th); i++)
			run_live(mp, nic, th[i]);
		printf("  (the NIC lcore retries as fast as it can, so 'imissed'\n"
		       "   counts every attempt that found no free descriptor)\n");
		rte_mempool_free(mp);
	}

	model_table(only_load, scan);
	rte_eal_cleanup();
	return 0;
}
