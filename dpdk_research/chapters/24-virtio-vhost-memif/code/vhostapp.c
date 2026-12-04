/* SPDX-License-Identifier: BSD-3-Clause
 *
 * vhostapp.c - Chapter 24: a raw librte_vhost "echo" backend.
 *
 * No ethdev, no net_vhost PMD: this program talks to librte_vhost directly,
 * the way a virtual switch (OVS-DPDK, VPP, a custom vSwitch) does.
 *
 *   virtio side (the "guest")                 this program (the "host")
 *   testpmd + virtio_user ----- unix socket ---- rte_vhost_driver_*()
 *        guest TX virtqueue (index 1)  ---->  rte_vhost_dequeue_burst()
 *        guest RX virtqueue (index 0)  <----  rte_vhost_enqueue_burst()
 *
 * Every packet the guest transmits is copied into a host mbuf (dequeue),
 * then copied again into a guest RX buffer (enqueue): two copies per echo.
 *
 * Usage (EAL args, then --, then app args):
 *   ./vhostapp -l 2 --no-huge -m 256 --no-pci --file-prefix=ch24-app -- \
 *              [--client] [--seconds N] /path/to/app.sock
 *
 *   --client     connect to the socket instead of listening on it
 *                (RTE_VHOST_USER_CLIENT; the virtio side must be server=1).
 *                In client mode librte_vhost reconnects automatically.
 *   --seconds N  exit after N seconds (default: run until SIGINT).
 *
 * Built with -DVHOSTAPP_TELEMETRY (binary vhostapp_tel) it also registers a
 * telemetry command /vhostapp/stats with per-queue counters (exercise 1).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_lcore.h>
#include <rte_mbuf.h>
#include <rte_cycles.h>
#include <rte_pause.h>
#include <rte_stdatomic.h>
#include <rte_vhost.h>
#ifdef VHOSTAPP_TELEMETRY
#include <rte_telemetry.h>
#endif

/* virtqueue numbering for a net device: 2*q is guest RX, 2*q+1 is guest TX */
#define GUEST_RXQ 0   /* host enqueues here: packets go TO the guest   */
#define GUEST_TXQ 1   /* host dequeues here: packets come FROM the guest */
#define BURST 32

/* -1 = no device. Written by the vhost event thread, read by the data path. */
static RTE_ATOMIC(int) cur_vid = -1;
/* 1 while the data path is inside a burst using cur_vid */
static RTE_ATOMIC(int) dp_busy;
static volatile sig_atomic_t quit;

/* per-queue counters (only the data-path lcore writes them) */
static struct {
	uint64_t deq_pkts;      /* from guest TX vq (queue 1)          */
	uint64_t enq_pkts;      /* into guest RX vq (queue 0)          */
	uint64_t enq_drops;     /* enqueue said "no room": we freed them */
	uint64_t deq_calls;     /* dequeue calls that returned > 0     */
} st;

/* ---- vhost-user control path callbacks (run in the vhost-events thread) --- */

static int
new_device(int vid)
{
	char ifname[128];
	uint64_t features = 0, proto = 0;

	rte_vhost_get_ifname(vid, ifname, sizeof(ifname));
	rte_vhost_get_negotiated_features(vid, &features);
	rte_vhost_get_negotiated_protocol_features(vid, &proto);
	printf("[ctrl] new_device vid=%d socket=%s\n", vid, ifname);
	printf("[ctrl]   negotiated virtio features  0x%" PRIx64 "\n", features);
	printf("[ctrl]   negotiated protocol features 0x%" PRIx64 "\n", proto);
	printf("[ctrl]   vrings=%u  guest RX vq0 avail entries=%u\n",
	       rte_vhost_get_vring_num(vid),
	       rte_vhost_avail_entries(vid, GUEST_RXQ));
	fflush(stdout);
	/* publish the vid last: the data path may start using it right away */
	rte_atomic_store_explicit(&cur_vid, vid, rte_memory_order_release);
	return 0;
}

static void
destroy_device(int vid)
{
	/* Unpublish the device, then WAIT until the data path has left any
	 * burst that might still touch it. After we return, librte_vhost may
	 * unmap the guest memory: touching it then would crash.
	 * Store-then-load on both sides (Dekker style) needs seq_cst: with
	 * release/acquire the CPU may let our load of dp_busy pass our store
	 * of cur_vid, and both threads would miss each other. */
	rte_atomic_store_explicit(&cur_vid, -1, rte_memory_order_seq_cst);
	while (rte_atomic_load_explicit(&dp_busy, rte_memory_order_seq_cst))
		rte_pause();
	printf("[ctrl] destroy_device vid=%d\n", vid);
	fflush(stdout);
}

static int
vring_state_changed(int vid, uint16_t queue_id, int enable)
{
	printf("[ctrl] vring_state_changed vid=%d vq=%u (%s) %s\n", vid,
	       queue_id, (queue_id & 1) ? "guest TX" : "guest RX",
	       enable ? "enabled" : "disabled");
	fflush(stdout);
	return 0;
}

static const struct rte_vhost_device_ops ops = {
	.new_device = new_device,
	.destroy_device = destroy_device,
	.vring_state_changed = vring_state_changed,
};

#ifdef VHOSTAPP_TELEMETRY
/* Exercise 1: expose the counters as /vhostapp/stats. The data path writes
 * them without locks; a telemetry read may see slightly stale values, which
 * is fine for 64-bit counters on x86-64 (no tearing). */
static int
tel_stats(const char *cmd, const char *params, struct rte_tel_data *d)
{
	RTE_SET_USED(cmd);
	RTE_SET_USED(params);
	rte_tel_data_start_dict(d);
	rte_tel_data_add_dict_int(d, "vid",
		rte_atomic_load_explicit(&cur_vid, rte_memory_order_relaxed));
	rte_tel_data_add_dict_uint(d, "q1_guest_tx_dequeued", st.deq_pkts);
	rte_tel_data_add_dict_uint(d, "q0_guest_rx_enqueued", st.enq_pkts);
	rte_tel_data_add_dict_uint(d, "q0_guest_rx_full_drops", st.enq_drops);
	return 0;
}
#endif

static void
on_signal(int s)
{
	RTE_SET_USED(s);
	quit = 1;
}

/* print the registration flag table and which flags this app passes */
static void
print_flags(uint64_t flags)
{
	static const struct { uint64_t v; const char *n; } t[] = {
		{ RTE_VHOST_USER_CLIENT, "RTE_VHOST_USER_CLIENT" },
		{ RTE_VHOST_USER_NO_RECONNECT, "RTE_VHOST_USER_NO_RECONNECT" },
		{ RTE_VHOST_USER_IOMMU_SUPPORT, "RTE_VHOST_USER_IOMMU_SUPPORT" },
		{ RTE_VHOST_USER_POSTCOPY_SUPPORT, "RTE_VHOST_USER_POSTCOPY_SUPPORT" },
		{ RTE_VHOST_USER_EXTBUF_SUPPORT, "RTE_VHOST_USER_EXTBUF_SUPPORT" },
		{ RTE_VHOST_USER_LINEARBUF_SUPPORT, "RTE_VHOST_USER_LINEARBUF_SUPPORT" },
		{ RTE_VHOST_USER_MAP_POPULATE, "RTE_VHOST_USER_MAP_POPULATE" },
		{ RTE_VHOST_USER_NET_COMPLIANT_OL_FLAGS, "RTE_VHOST_USER_NET_COMPLIANT_OL_FLAGS" },
		{ RTE_VHOST_USER_NET_STATS_ENABLE, "RTE_VHOST_USER_NET_STATS_ENABLE" },
		{ RTE_VHOST_USER_ASYNC_CONNECT, "RTE_VHOST_USER_ASYNC_CONNECT" },
	};
	printf("rte_vhost_driver_register() flags = 0x%" PRIx64 "\n", flags);
	for (unsigned int i = 0; i < RTE_DIM(t); i++)
		printf("  [%c] bit %2u  %s\n", (flags & t[i].v) ? 'x' : ' ',
		       __builtin_ctzll(t[i].v), t[i].n);
}

int
main(int argc, char **argv)
{
	int ret = rte_eal_init(argc, argv);
	if (ret < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= ret;
	argv += ret;

	/* ---- app arguments ---- */
	const char *path = NULL;
	int client = 0;
	unsigned int seconds = 0;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--client"))
			client = 1;
		else if (!strcmp(argv[i], "--seconds") && i + 1 < argc)
			seconds = atoi(argv[++i]);
		else
			path = argv[i];
	}
	if (path == NULL)
		rte_exit(EXIT_FAILURE, "usage: vhostapp [EAL] -- [--client] [--seconds N] <socket>\n");

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);

	/* dequeue allocates host mbufs from this pool */
	struct rte_mempool *mp = rte_pktmbuf_pool_create("vhostapp_pool", 8191,
			256, 0, RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (mp == NULL)
		rte_exit(EXIT_FAILURE, "mbuf pool: %s\n", rte_strerror(rte_errno));

	/* NET_COMPLIANT_OL_FLAGS: dequeued mbufs carry the standard ethdev
	 * offload flags (RTE_MBUF_F_RX_L4_CKSUM_*, ...) instead of the legacy
	 * vhost-only meaning. New code should always set it. */
	uint64_t flags = RTE_VHOST_USER_NET_COMPLIANT_OL_FLAGS;
	if (client)
		flags |= RTE_VHOST_USER_CLIENT;
	print_flags(flags);

	if (!client)
		unlink(path);   /* server mode: a stale socket file makes bind() fail */
	if (rte_vhost_driver_register(path, flags) != 0)
		rte_exit(EXIT_FAILURE, "rte_vhost_driver_register(%s) failed\n", path);
	if (rte_vhost_driver_callback_register(path, &ops) != 0)
		rte_exit(EXIT_FAILURE, "callback_register failed\n");

	uint64_t feat = 0;
	rte_vhost_driver_get_features(path, &feat);
	printf("features offered by this backend: 0x%" PRIx64 "\n", feat);

#ifdef VHOSTAPP_TELEMETRY
	rte_telemetry_register_cmd("/vhostapp/stats", tel_stats,
		"Per-queue echo counters of vhostapp. No parameters");
	printf("telemetry command /vhostapp/stats registered\n");
#endif

	/* start listening (server) or connecting (client); handshake runs in
	 * the "vhost-events" control thread, not on this lcore */
	if (rte_vhost_driver_start(path) != 0)
		rte_exit(EXIT_FAILURE, "rte_vhost_driver_start failed\n");
	printf("%s on %s, data path on lcore %u\n",
	       client ? "connecting (client mode)" : "listening (server mode)",
	       path, rte_lcore_id());
	fflush(stdout);

	struct rte_mbuf *pkts[BURST];
	uint64_t hz = rte_get_timer_hz(), start = rte_get_timer_cycles();
	uint64_t next = start + hz, prev_deq = 0, prev_enq = 0;

	while (!quit) {
		uint64_t now = rte_get_timer_cycles();
		if (seconds && now - start > seconds * hz)
			break;

		/* Announce "busy" BEFORE reading the vid; destroy_device()
		 * clears the vid then waits for busy == 0. */
		rte_atomic_store_explicit(&dp_busy, 1, rte_memory_order_seq_cst);
		int vid = rte_atomic_load_explicit(&cur_vid, rte_memory_order_seq_cst);
		int report = now >= next;
		uint16_t rx_avail = 0;  /* sampled INSIDE the busy window */
		if (vid >= 0) {
			if (report)
				rx_avail = rte_vhost_avail_entries(vid, GUEST_RXQ);
			/* guest -> host: allocates mbufs from mp, copies data */
			uint16_t n = rte_vhost_dequeue_burst(vid, GUEST_TXQ, mp,
							     pkts, BURST);
			if (n) {
				st.deq_calls++;
				st.deq_pkts += n;
				/* host -> guest: copies into guest buffers.
				 * Returns how many fit; the rest stay ours. */
				uint16_t e = rte_vhost_enqueue_burst(vid,
						GUEST_RXQ, pkts, n);
				st.enq_pkts += e;
				st.enq_drops += n - e;
				/* enqueue COPIED the data: we still own all n
				 * mbufs, sent or not, and must free them */
				rte_pktmbuf_free_bulk(pkts, n);
			}
		}
		rte_atomic_store_explicit(&dp_busy, 0, rte_memory_order_release);

		if (vid < 0)
			usleep(1000);   /* no guest yet: do not burn the core */

		/* dp_busy is 0 now: the device may already be gone, so only
		 * print values sampled above, never touch vid here */
		if (report) {
			printf("[data] dequeued %8" PRIu64 " (+%7" PRIu64 ")  "
			       "echoed %8" PRIu64 " (+%7" PRIu64 ")  dropped %8"
			       PRIu64 "  guest-RX avail=%u\n",
			       st.deq_pkts, st.deq_pkts - prev_deq,
			       st.enq_pkts, st.enq_pkts - prev_enq,
			       st.enq_drops,
			       rx_avail);
			fflush(stdout);
			prev_deq = st.deq_pkts;
			prev_enq = st.enq_pkts;
			next += hz;
		}
	}

	printf("exiting: dequeued=%" PRIu64 " echoed=%" PRIu64 " dropped=%" PRIu64 "\n",
	       st.deq_pkts, st.enq_pkts, st.enq_drops);
	rte_vhost_driver_unregister(path);
	if (!client)
		unlink(path);
	rte_eal_cleanup();
	return 0;
}
