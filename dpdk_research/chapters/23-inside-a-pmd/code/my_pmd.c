/* SPDX-License-Identifier: BSD-3-Clause
 *
 * my_pmd.c - Chapter 23: "net_toy", a complete software poll mode driver
 * compiled into the application, plus a small app that drives it.
 *
 * The driver half registers on the vdev bus exactly like
 * drivers/net/null/rte_eth_null.c. Unlike net_null it keeps a real
 * descriptor ring per queue, so it can implement the descriptor-status
 * callbacks that no other PMD built here offers:
 *     rx_queue_count, rx_descriptor_status, tx_descriptor_status,
 *     tx_done_cleanup
 * A tiny "toy NIC" inside the driver fills RX descriptors (rate= packets
 * every time the queue is polled) and completes TX descriptors lazily,
 * writing DD back only on descriptors that carry the RS bit.
 *
 * Build: needs the internal driver headers, which are not installed:
 *   gcc -O2 -Wall -DALLOW_INTERNAL_API -DALLOW_EXPERIMENTAL_API \
 *       -I$DPDK_SRC/lib/ethdev -I$DPDK_SRC/drivers/bus/vdev \
 *       -I$DPDK_SRC/lib/eal/include $(pkg-config --cflags libdpdk) \
 *       my_pmd.c -o my_pmd $(pkg-config --libs --static libdpdk)
 * Run:
 *   ./my_pmd -l 0 --no-pci --no-huge -m 128 --file-prefix=ch23-toy \
 *       --vdev=net_toy0,pattern=0xab
 * Build with -DTOY_XSTATS for the exercise 1 solution (driver xstats).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_mbuf.h>
#include <rte_malloc.h>
#include <rte_kvargs.h>
#include <rte_io.h>
#include <rte_ethdev.h>
#include <rte_dev.h>
/* driver-side (internal) headers: struct rte_eth_dev, eth_dev_ops,
 * rte_eth_vdev_allocate(), struct rte_vdev_driver ... */
#include <ethdev_driver.h>
#include <ethdev_vdev.h>
#include <bus_vdev_driver.h>

/* ===================================================================
 *                         THE DRIVER (net_toy)
 * =================================================================== */

#define TOY_ARG_PATTERN "pattern"
#define TOY_ARG_RATE    "rate"
#define TOY_PKT_LEN     64
#define TOY_MAX_QUEUES  4

static const char *const toy_valid_args[] = {
	TOY_ARG_PATTERN, TOY_ARG_RATE, NULL
};

struct toy_rx_desc {           /* software stand-in for a HW descriptor */
	uint16_t len;          /* "write-back": length                  */
	uint16_t dd;           /* "write-back": descriptor done          */
};

struct toy_rxq {
	struct rte_mempool *mp;
	struct toy_rx_desc *ring;      /* nb_desc descriptors            */
	struct rte_mbuf **sw_ring;     /* the mbuf behind each descriptor */
	uint16_t nb_desc, free_thresh;
	uint16_t rx_tail;      /* driver: next descriptor to look at     */
	uint16_t nb_hold;      /* driver: refilled but not yet given back */
	uint16_t tail_reg;     /* "TAIL register": NIC may use [head,tail) */
	uint16_t nic_head;     /* toy NIC: next descriptor it will fill   */
	uint16_t rate;         /* toy NIC: packets arriving per poll      */
	uint8_t pattern;
	uint16_t port_id, queue_id;
	uint64_t pkts, bytes, imissed, nombuf, doorbells, seq;
};

struct toy_txq {
	struct rte_mbuf **sw_ring;
	uint8_t *rs, *dd;      /* per descriptor: RS requested, DD written */
	uint16_t nb_desc, rs_thresh, free_thresh;
	uint16_t tail;         /* next descriptor the driver writes        */
	uint16_t tail_reg;     /* last doorbell value                      */
	uint16_t nic_head;     /* next descriptor the toy NIC sends        */
	uint16_t next_clean;   /* oldest descriptor still holding an mbuf  */
	uint16_t nb_free;
	uint64_t pkts, bytes, doorbells;
};

struct toy_internals {
	uint8_t pattern;
	uint16_t rate;
	struct rte_ether_addr mac;
};

/* ---------------- the toy NIC (what hardware would do) ---------------- */

/* RX side: 'rate' packets arrive. Each needs a descriptor the NIC owns;
 * without one the packet is dropped and counted as imissed. */
static void
toy_nic_rx(struct toy_rxq *q)
{
	for (uint16_t k = 0; k < q->rate; k++) {
		if (q->nic_head == q->tail_reg) {   /* no buffer: drop */
			q->imissed++;
			continue;
		}
		uint16_t i = q->nic_head;
		uint8_t *p = rte_pktmbuf_mtod(q->sw_ring[i], uint8_t *);

		memset(p, q->pattern, TOY_PKT_LEN);         /* "DMA" data   */
		memcpy(p + 8, &q->seq, sizeof(q->seq));
		q->seq++;
		q->ring[i].len = TOY_PKT_LEN;               /* write-back   */
		/* a device writes DD last; PCIe keeps its writes in order */
		q->ring[i].dd = 1;
		q->nic_head = (i + 1) % q->nb_desc;
	}
}

/* TX side: send everything up to the last doorbell; write DD back only
 * where the driver asked for it with RS (that is what saves PCIe writes). */
static void
toy_nic_tx(struct toy_txq *q)
{
	while (q->nic_head != q->tail_reg) {
		if (q->rs[q->nic_head])
			q->dd[q->nic_head] = 1;
		q->nic_head = (q->nic_head + 1) % q->nb_desc;
	}
}

/* ---------------- fast path: burst functions ---------------- */

static uint16_t
toy_rx_burst(void *queue, struct rte_mbuf **pkts, uint16_t nb_pkts)
{
	struct toy_rxq *q = queue;
	uint16_t nb_rx = 0, id = q->rx_tail;

	toy_nic_rx(q);      /* the "wire" delivers while we are polled */

	while (nb_rx < nb_pkts && q->ring[id].dd) {
		/* real PMD: rte_io_rmb() here, between reading DD and
		 * reading the rest of the write-back descriptor */
		struct rte_mbuf *nmb = rte_mbuf_raw_alloc(q->mp);
		if (nmb == NULL) {          /* -> stats.rx_nombuf */
			q->nombuf++;
			break;
		}
		struct rte_mbuf *m = q->sw_ring[id];
		m->data_off = RTE_PKTMBUF_HEADROOM;
		m->nb_segs = 1;
		m->next = NULL;
		m->data_len = m->pkt_len = q->ring[id].len;
		m->port = q->port_id;
		m->ol_flags = 0;
		m->packet_type = 0;
		pkts[nb_rx++] = m;
		q->bytes += m->pkt_len;

		q->sw_ring[id] = nmb;       /* refill: new buffer, clear DD */
		q->ring[id].dd = 0;
		id = (id + 1) % q->nb_desc;
	}
	q->rx_tail = id;
	q->pkts += nb_rx;

	q->nb_hold += nb_rx;
	if (q->nb_hold > q->free_thresh) {
		/* Doorbell. On a real NIC:
		 *   rte_io_wmb();   descriptor writes before the tail write
		 *   rte_write32_relaxed(tail, rxq->qrx_tail);
		 * i.e. rte_write32(tail, rxq->qrx_tail). Here the "register"
		 * is plain memory, so rte_io_wmb() is a no-op placeholder. */
		rte_io_wmb();
		q->tail_reg = (id + q->nb_desc - 1) % q->nb_desc;
		q->nb_hold = 0;
		q->doorbells++;
	}
	return nb_rx;
}

/* free completed TX mbufs, one RS group (rs_thresh descriptors) at a time;
 * returns the number of mbufs freed */
static uint32_t
toy_tx_free_bufs(struct toy_txq *q, uint32_t want)
{
	uint32_t freed = 0;

	while (freed < want) {
		uint16_t used = q->nb_desc - 1 - q->nb_free;
		if (used < q->rs_thresh)
			break;
		uint16_t rs_idx = (q->next_clean + q->rs_thresh - 1) % q->nb_desc;
		if (!q->dd[rs_idx])         /* NIC has not reported it yet */
			break;
		for (uint16_t k = 0; k < q->rs_thresh; k++) {
			uint16_t i = (q->next_clean + k) % q->nb_desc;
			rte_pktmbuf_free_seg(q->sw_ring[i]);   /* see ch7 */
			q->sw_ring[i] = NULL;
		}
		q->dd[rs_idx] = 0;
		q->rs[rs_idx] = 0;
		q->next_clean = (q->next_clean + q->rs_thresh) % q->nb_desc;
		q->nb_free += q->rs_thresh;
		freed += q->rs_thresh;
	}
	return freed;
}

static uint16_t
toy_tx_burst(void *queue, struct rte_mbuf **pkts, uint16_t nb_pkts)
{
	struct toy_txq *q = queue;
	uint16_t n;

	toy_nic_tx(q);                       /* hardware made progress */
	if (q->nb_free < q->free_thresh)     /* lazy cleanup            */
		toy_tx_free_bufs(q, UINT32_MAX);

	n = RTE_MIN(nb_pkts, q->nb_free);
	for (uint16_t k = 0; k < n; k++) {
		uint16_t i = q->tail;
		/* single-segment packets only (no MULTI_SEGS capability) */
		q->sw_ring[i] = pkts[k];
		q->bytes += pkts[k]->pkt_len;
		q->dd[i] = 0;
		/* RS on the last descriptor of every rs_thresh group */
		q->rs[i] = ((i + 1) % q->rs_thresh) == 0;
		q->tail = (i + 1) % q->nb_desc;
	}
	q->nb_free -= n;
	q->pkts += n;
	if (n) {
		rte_io_wmb();       /* same doorbell rule as on RX */
		q->tail_reg = q->tail;
		q->doorbells++;
	}
	return n;   /* the caller still owns pkts[n..nb_pkts-1] */
}

/* ---------------- descriptor status callbacks ---------------- */

static int
toy_rx_queue_count(void *queue)
{
	struct toy_rxq *q = queue;
	uint16_t i = q->rx_tail, n = 0;

	while (n < q->nb_desc && q->ring[i].dd) {
		n++;
		i = (i + 1) % q->nb_desc;
	}
	return n;
}

static int
toy_rx_descriptor_status(void *queue, uint16_t offset)
{
	struct toy_rxq *q = queue;

	if (offset >= q->nb_desc)
		return -EINVAL;
	/* the last nb_hold+1 descriptors before rx_tail belong to software */
	if (offset >= q->nb_desc - q->nb_hold - 1)
		return RTE_ETH_RX_DESC_UNAVAIL;
	if (q->ring[(q->rx_tail + offset) % q->nb_desc].dd)
		return RTE_ETH_RX_DESC_DONE;
	return RTE_ETH_RX_DESC_AVAIL;
}

static int
toy_tx_descriptor_status(void *queue, uint16_t offset)
{
	struct toy_txq *q = queue;
	uint32_t d;

	if (offset >= q->nb_desc)
		return -EINVAL;
	/* only RS descriptors get DD (the idea of ice_tx_descriptor_status()),
	 * so look at the RS descriptor of the group that holds descriptor d.
	 * net_toy puts RS on the LAST descriptor of each rs_thresh group
	 * (index k*rs_thresh + rs_thresh - 1). Rounding d up to a multiple of
	 * rs_thresh and subtracting 1 would be wrong when d is itself a
	 * multiple: it would pick the previous group's RS descriptor. */
	d = q->tail + offset;
	d = (d / q->rs_thresh) * q->rs_thresh + q->rs_thresh - 1;
	d %= q->nb_desc;
	if (q->dd[d] || q->sw_ring[d] == NULL)
		return RTE_ETH_TX_DESC_DONE;
	return RTE_ETH_TX_DESC_FULL;
}

static int
toy_tx_done_cleanup(void *queue, uint32_t free_cnt)
{
	struct toy_txq *q = queue;

	toy_nic_tx(q);
	return (int)toy_tx_free_bufs(q, free_cnt ? free_cnt : UINT32_MAX);
}

/* ---------------- control path: eth_dev_ops ---------------- */

static int
toy_dev_configure(struct rte_eth_dev *dev __rte_unused)
{
	return 0;           /* ethdev already validated the config */
}

static int
toy_dev_infos_get(struct rte_eth_dev *dev __rte_unused,
		  struct rte_eth_dev_info *info)
{
	info->max_mac_addrs = 1;
	info->max_rx_pktlen = RTE_ETHER_MAX_LEN;
	info->max_rx_queues = TOY_MAX_QUEUES;
	info->max_tx_queues = TOY_MAX_QUEUES;
	info->min_rx_bufsize = TOY_PKT_LEN;
	info->rx_desc_lim = (struct rte_eth_desc_lim){
		.nb_max = 4096, .nb_min = 32, .nb_align = 8 };
	info->tx_desc_lim = info->rx_desc_lim;
	info->default_rxconf.rx_free_thresh = 32;
	info->default_txconf.tx_rs_thresh = 32;
	info->default_txconf.tx_free_thresh = 32;
	info->default_rxportconf.ring_size = 256;
	info->default_txportconf.ring_size = 256;
	return 0;
}

static int
toy_dev_start(struct rte_eth_dev *dev)
{
	for (uint16_t qi = 0; qi < dev->data->nb_rx_queues; qi++) {
		struct toy_rxq *q = dev->data->rx_queues[qi];
		/* arm every descriptor with an empty buffer (like
		 * ci_rxq/ice_alloc_rx_queue_mbufs), then write the tail */
		if (rte_mempool_get_bulk(q->mp, (void **)q->sw_ring,
					 q->nb_desc) != 0) {
			/* undo: give back the buffers armed for queues
			 * 0..qi-1, so a failed start leaks nothing */
			while (qi-- > 0) {
				struct toy_rxq *p = dev->data->rx_queues[qi];
				rte_mempool_put_bulk(p->mp, (void **)p->sw_ring,
						     p->nb_desc);
				dev->data->rx_queue_state[qi] =
					RTE_ETH_QUEUE_STATE_STOPPED;
			}
			return -ENOMEM;
		}
		memset(q->ring, 0, q->nb_desc * sizeof(*q->ring));
		q->rx_tail = q->nic_head = q->nb_hold = 0;
		q->tail_reg = q->nb_desc - 1;
		dev->data->rx_queue_state[qi] = RTE_ETH_QUEUE_STATE_STARTED;
	}
	for (uint16_t qi = 0; qi < dev->data->nb_tx_queues; qi++)
		dev->data->tx_queue_state[qi] = RTE_ETH_QUEUE_STATE_STARTED;
	dev->data->dev_link.link_status = RTE_ETH_LINK_UP;
	return 0;
}

static int
toy_dev_stop(struct rte_eth_dev *dev)
{
	for (uint16_t qi = 0; qi < dev->data->nb_rx_queues; qi++) {
		struct toy_rxq *q = dev->data->rx_queues[qi];
		for (uint16_t i = 0; i < q->nb_desc; i++)
			if (q->sw_ring[i]) {
				rte_pktmbuf_free(q->sw_ring[i]);
				q->sw_ring[i] = NULL;
			}
		dev->data->rx_queue_state[qi] = RTE_ETH_QUEUE_STATE_STOPPED;
	}
	for (uint16_t qi = 0; qi < dev->data->nb_tx_queues; qi++) {
		struct toy_txq *q = dev->data->tx_queues[qi];
		for (uint16_t i = 0; i < q->nb_desc; i++)
			if (q->sw_ring[i]) {
				rte_pktmbuf_free_seg(q->sw_ring[i]);
				q->sw_ring[i] = NULL;
			}
		q->nb_free = q->nb_desc - 1;
		q->tail = q->tail_reg = q->nic_head = q->next_clean = 0;
		dev->data->tx_queue_state[qi] = RTE_ETH_QUEUE_STATE_STOPPED;
	}
	dev->data->dev_link.link_status = RTE_ETH_LINK_DOWN;
	return 0;
}

static void
toy_rx_queue_release(struct rte_eth_dev *dev, uint16_t qid)
{
	struct toy_rxq *q = dev->data->rx_queues[qid];

	if (q == NULL)
		return;
	rte_free(q->sw_ring);
	rte_free(q->ring);
	rte_free(q);
	dev->data->rx_queues[qid] = NULL;
}

static void
toy_tx_queue_release(struct rte_eth_dev *dev, uint16_t qid)
{
	struct toy_txq *q = dev->data->tx_queues[qid];

	if (q == NULL)
		return;
	rte_free(q->sw_ring);
	rte_free(q->rs);
	rte_free(q->dd);
	rte_free(q);
	dev->data->tx_queues[qid] = NULL;
}

static int
toy_rx_queue_setup(struct rte_eth_dev *dev, uint16_t qid, uint16_t nb_desc,
		   unsigned int socket, const struct rte_eth_rxconf *conf,
		   struct rte_mempool *mp)
{
	struct toy_internals *in = dev->data->dev_private;
	struct toy_rxq *q;

	/* PMD-specific constraint, like ice: ring > 2 * rx_free_thresh */
	if (nb_desc <= 2 * conf->rx_free_thresh)
		return -EINVAL;
	q = rte_zmalloc_socket("toy_rxq", sizeof(*q), RTE_CACHE_LINE_SIZE, socket);
	if (q == NULL)
		return -ENOMEM;
	q->ring = rte_zmalloc_socket("toy_rxr", nb_desc * sizeof(*q->ring),
				     RTE_CACHE_LINE_SIZE, socket);
	q->sw_ring = rte_zmalloc_socket("toy_rxsw", nb_desc * sizeof(void *),
					RTE_CACHE_LINE_SIZE, socket);
	if (q->ring == NULL || q->sw_ring == NULL) {
		rte_free(q->ring);
		rte_free(q->sw_ring);
		rte_free(q);
		return -ENOMEM;
	}
	q->mp = mp;
	q->nb_desc = nb_desc;
	q->free_thresh = conf->rx_free_thresh;
	q->rate = in->rate;
	q->pattern = in->pattern;
	q->port_id = dev->data->port_id;
	q->queue_id = qid;
	dev->data->rx_queues[qid] = q;   /* fp_ops will hand this to rx_burst */
	return 0;
}

static int
toy_tx_queue_setup(struct rte_eth_dev *dev, uint16_t qid, uint16_t nb_desc,
		   unsigned int socket, const struct rte_eth_txconf *conf)
{
	struct toy_txq *q;
	uint16_t rs = conf->tx_rs_thresh ? conf->tx_rs_thresh : 32;
	uint16_t fr = conf->tx_free_thresh ? conf->tx_free_thresh : 32;

	/* the rules from doc/guides/prog_guide/ethdev/ethdev.rst */
	if (rs > fr || fr >= nb_desc - 3 || nb_desc % rs)
		return -EINVAL;
	q = rte_zmalloc_socket("toy_txq", sizeof(*q), RTE_CACHE_LINE_SIZE, socket);
	if (q == NULL)
		return -ENOMEM;
	q->sw_ring = rte_zmalloc_socket(NULL, nb_desc * sizeof(void *), 0, socket);
	q->rs = rte_zmalloc_socket(NULL, nb_desc, 0, socket);
	q->dd = rte_zmalloc_socket(NULL, nb_desc, 0, socket);
	if (!q->sw_ring || !q->rs || !q->dd) {
		rte_free(q->sw_ring);
		rte_free(q->rs);
		rte_free(q->dd);
		rte_free(q);
		return -ENOMEM;
	}
	q->nb_desc = nb_desc;
	q->rs_thresh = rs;
	q->free_thresh = fr;
	q->nb_free = nb_desc - 1;
	dev->data->tx_queues[qid] = q;
	return 0;
}

static int
toy_link_update(struct rte_eth_dev *dev __rte_unused, int wait __rte_unused)
{
	return 0;   /* link state lives in dev->data->dev_link already */
}

static int
toy_stats_get(struct rte_eth_dev *dev, struct rte_eth_stats *st,
	      struct eth_queue_stats *qst)
{
	/* 26.11: per-queue numbers go into 'qst' (shown as xstats) */
	for (uint16_t i = 0; i < dev->data->nb_rx_queues; i++) {
		struct toy_rxq *q = dev->data->rx_queues[i];
		st->ipackets += q->pkts;
		st->ibytes += q->bytes;
		st->imissed += q->imissed;
		st->rx_nombuf += q->nombuf;
		if (qst) {
			qst[i].q_ipackets = q->pkts;
			qst[i].q_ibytes = q->bytes;
		}
	}
	for (uint16_t i = 0; i < dev->data->nb_tx_queues; i++) {
		struct toy_txq *q = dev->data->tx_queues[i];
		st->opackets += q->pkts;
		st->obytes += q->bytes;
		if (qst) {
			qst[i].q_opackets = q->pkts;
			qst[i].q_obytes = q->bytes;
		}
	}
	return 0;
}

static int
toy_stats_reset(struct rte_eth_dev *dev)
{
	for (uint16_t i = 0; i < dev->data->nb_rx_queues; i++) {
		struct toy_rxq *q = dev->data->rx_queues[i];
		q->pkts = q->bytes = q->imissed = q->nombuf = q->doorbells = 0;
	}
	for (uint16_t i = 0; i < dev->data->nb_tx_queues; i++) {
		struct toy_txq *q = dev->data->tx_queues[i];
		q->pkts = q->bytes = q->doorbells = 0;
	}
	return 0;
}

static void
toy_rxq_info_get(struct rte_eth_dev *dev, uint16_t qid,
		 struct rte_eth_rxq_info *qinfo)
{
	struct toy_rxq *q = dev->data->rx_queues[qid];

	qinfo->mp = q->mp;
	qinfo->nb_desc = q->nb_desc;
	qinfo->conf.rx_free_thresh = q->free_thresh;
	qinfo->rx_buf_size = rte_pktmbuf_data_room_size(q->mp) -
			     RTE_PKTMBUF_HEADROOM;
}

static int
toy_burst_mode_get(struct rte_eth_dev *dev __rte_unused,
		   uint16_t qid __rte_unused, struct rte_eth_burst_mode *mode)
{
	snprintf(mode->info, sizeof(mode->info), "Scalar (toy, 1 desc/iter)");
	return 0;
}

#ifdef TOY_XSTATS
/* Exercise 1 solution: driver-specific extended statistics. ethdev puts
 * these after the generic ones (rx_good_packets ...) and the per-queue
 * ones it builds from stats_get's qstats (RTE_ETH_DEV_AUTOFILL_QUEUE_XSTATS). */
static const char *const toy_xstat_names[] = {
	"rx_doorbells", "tx_doorbells", "rx_desc_done_now",
};

static int
toy_xstats_get_names(struct rte_eth_dev *dev __rte_unused,
		     struct rte_eth_xstat_name *names, unsigned int size)
{
	unsigned int n = RTE_DIM(toy_xstat_names);

	if (names == NULL || size < n)
		return n;
	for (unsigned int i = 0; i < n; i++)
		snprintf(names[i].name, sizeof(names[i].name), "%s",
			 toy_xstat_names[i]);
	return n;
}

static int
toy_xstats_get(struct rte_eth_dev *dev, struct rte_eth_xstat *xs,
	       unsigned int n)
{
	unsigned int cnt = RTE_DIM(toy_xstat_names);
	uint64_t v[3] = {0, 0, 0};

	if (xs == NULL || n < cnt)
		return cnt;
	for (uint16_t i = 0; i < dev->data->nb_rx_queues; i++) {
		v[0] += ((struct toy_rxq *)dev->data->rx_queues[i])->doorbells;
		v[2] += toy_rx_queue_count(dev->data->rx_queues[i]);
	}
	for (uint16_t i = 0; i < dev->data->nb_tx_queues; i++)
		v[1] += ((struct toy_txq *)dev->data->tx_queues[i])->doorbells;
	for (unsigned int i = 0; i < cnt; i++) {
		xs[i].id = i;      /* ethdev renumbers these */
		xs[i].value = v[i];
	}
	return cnt;
}
#endif

static int
toy_dev_close(struct rte_eth_dev *dev)
{
	if (rte_eal_process_type() != RTE_PROC_PRIMARY)
		return 0;
	for (uint16_t i = 0; i < dev->data->nb_rx_queues; i++)
		toy_rx_queue_release(dev, i);
	for (uint16_t i = 0; i < dev->data->nb_tx_queues; i++)
		toy_tx_queue_release(dev, i);
	/* mac_addrs points into dev_private: don't let ethdev free it */
	dev->data->mac_addrs = NULL;
	return 0;
}

static const struct eth_dev_ops toy_ops = {
	.dev_configure     = toy_dev_configure,
	.dev_start         = toy_dev_start,
	.dev_stop          = toy_dev_stop,
	.dev_close         = toy_dev_close,
	.dev_infos_get     = toy_dev_infos_get,
	.link_update       = toy_link_update,
	.rx_queue_setup    = toy_rx_queue_setup,
	.tx_queue_setup    = toy_tx_queue_setup,
	.rx_queue_release  = toy_rx_queue_release,
	.tx_queue_release  = toy_tx_queue_release,
	.tx_done_cleanup   = toy_tx_done_cleanup,
	.stats_get         = toy_stats_get,
	.stats_reset       = toy_stats_reset,
	.rxq_info_get      = toy_rxq_info_get,
	.rx_burst_mode_get = toy_burst_mode_get,
	.tx_burst_mode_get = toy_burst_mode_get,
#ifdef TOY_XSTATS
	.xstats_get        = toy_xstats_get,
	.xstats_get_names  = toy_xstats_get_names,
#endif
};

/* ---------------- probe / remove: the bus calls these ---------------- */

static int
toy_parse_u16(const char *key __rte_unused, const char *value, void *out)
{
	char *end;
	unsigned long v = strtoul(value, &end, 0);

	if (*value == '\0' || *end != '\0' || v > UINT16_MAX)
		return -EINVAL;
	*(uint16_t *)out = (uint16_t)v;
	return 0;
}

static int
toy_probe(struct rte_vdev_device *vdev)
{
	const char *name = rte_vdev_device_name(vdev);   /* "net_toy0" */
	const char *args = rte_vdev_device_args(vdev);   /* "pattern=0xab" */
	uint16_t pattern = 0x5a, rate = 8;
	struct rte_eth_dev *eth_dev;
	struct toy_internals *in;

	printf("[net_toy] probe(%s, \"%s\")\n", name, args);

	/* 1. devargs, validated against the list of known keys */
	if (args && *args) {
		struct rte_kvargs *kv = rte_kvargs_parse(args, toy_valid_args);
		if (kv == NULL)
			return -EINVAL;           /* unknown key or bad syntax */
		if (rte_kvargs_process(kv, TOY_ARG_PATTERN, toy_parse_u16, &pattern) < 0 ||
		    rte_kvargs_process(kv, TOY_ARG_RATE, toy_parse_u16, &rate) < 0 ||
		    pattern > 0xff || rate == 0) {   /* rate=0: NIC never delivers */
			rte_kvargs_free(kv);
			return -EINVAL;
		}
		rte_kvargs_free(kv);
	}

	/* 2. a port: rte_eth_devices[] slot + shared rte_eth_dev_data +
	 *    zeroed private area of the size we ask for */
	eth_dev = rte_eth_vdev_allocate(vdev, sizeof(*in));
	if (eth_dev == NULL)
		return -ENOMEM;

	/* 3. fill the shared data and private area */
	in = eth_dev->data->dev_private;
	in->pattern = (uint8_t)pattern;
	in->rate = rate;
	rte_eth_random_addr(in->mac.addr_bytes);
	eth_dev->data->mac_addrs = &in->mac;
	eth_dev->data->dev_link = (struct rte_eth_link){
		.link_speed = RTE_ETH_SPEED_NUM_10G,
		.link_duplex = RTE_ETH_LINK_FULL_DUPLEX,
		.link_autoneg = RTE_ETH_LINK_FIXED,
		.link_status = RTE_ETH_LINK_DOWN,
	};
	eth_dev->data->promiscuous = 1;
	eth_dev->data->dev_flags |= RTE_ETH_DEV_AUTOFILL_QUEUE_XSTATS;

	/* 4. control-path ops and fast-path functions. A hardware PMD picks
	 *    its burst functions later (dev_configure/dev_start), once it
	 *    knows the offloads: that is the vector/scalar path selection.
	 *    ethdev copies them into rte_eth_fp_ops[port] in dev_start. */
	eth_dev->dev_ops = &toy_ops;
	eth_dev->rx_pkt_burst = toy_rx_burst;
	eth_dev->tx_pkt_burst = toy_tx_burst;
	eth_dev->rx_queue_count = toy_rx_queue_count;
	eth_dev->rx_descriptor_status = toy_rx_descriptor_status;
	eth_dev->tx_descriptor_status = toy_tx_descriptor_status;

	/* 5. publish the port: state ATTACHED, RTE_ETH_EVENT_NEW fires */
	rte_eth_dev_probing_finish(eth_dev);
	printf("[net_toy] port %u ready: pattern=0x%02x rate=%u pkts/poll\n",
	       eth_dev->data->port_id, pattern, rate);
	return 0;
}

static int
toy_remove(struct rte_vdev_device *vdev)
{
	struct rte_eth_dev *eth_dev =
		rte_eth_dev_allocated(rte_vdev_device_name(vdev));

	if (eth_dev == NULL)
		return 0;                 /* already closed by the app */
	toy_dev_close(eth_dev);
	return rte_eth_dev_release_port(eth_dev);
}

static struct rte_vdev_driver toy_drv = {
	.probe = toy_probe,
	.remove = toy_remove,
};

/* A constructor (runs before main) adds toy_drv to the vdev bus' driver
 * list under the name "net_toy"; --vdev=net_toy0 then matches it. */
RTE_PMD_REGISTER_VDEV(net_toy, toy_drv);
RTE_PMD_REGISTER_PARAM_STRING(net_toy, "pattern=<0-255> rate=<1-65535>");

/* ===================================================================
 *                      THE APPLICATION (uses only rte_ethdev.h)
 * =================================================================== */

#define NB_DESC 64

static int
new_port_cb(uint16_t port, enum rte_eth_event_type ev __rte_unused,
	    void *cb_arg __rte_unused, void *ret_param __rte_unused)
{
	printf("[app] RTE_ETH_EVENT_NEW for port %u\n", port);
	return 0;
}

/* one character per RX descriptor, from offset 0 (next to receive) */
static void
ring_map(uint16_t port, char *buf)
{
	for (uint16_t o = 0; o < NB_DESC; o++) {
		int s = rte_eth_rx_descriptor_status(port, 0, o);
		buf[o] = s == RTE_ETH_RX_DESC_DONE ? 'D' :
			 s == RTE_ETH_RX_DESC_AVAIL ? '.' :
			 s == RTE_ETH_RX_DESC_UNAVAIL ? 'u' : '?';
	}
	buf[NB_DESC] = '\0';
}

static void
print_stats(uint16_t port)
{
	struct rte_eth_stats st;

	if (rte_eth_stats_get(port, &st) == 0)
		printf("stats: ipackets=%" PRIu64 " imissed=%" PRIu64
		       " rx_nombuf=%" PRIu64 " opackets=%" PRIu64 "\n",
		       st.ipackets, st.imissed, st.rx_nombuf, st.opackets);
}

int
main(int argc, char **argv)
{
	struct rte_mbuf *pkts[256];
	unsigned int held = 0;
	uint16_t port;
	char map[NB_DESC + 1];

	/* Trying to catch the NEW event of the --vdev probe by registering
	 * before rte_eal_init() does not work: the callback node is allocated
	 * with rte_zmalloc(), and there is no DPDK heap yet. */
	printf("[app] callback_register before rte_eal_init() = %d\n",
	       rte_eth_dev_callback_register(RTE_ETH_ALL, RTE_ETH_EVENT_NEW,
					     new_port_cb, NULL));
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	if (rte_eth_dev_get_port_by_name("net_toy0", &port) != 0)
		rte_exit(EXIT_FAILURE, "no net_toy0: pass --vdev=net_toy0\n");

	/* After init it works; hot-plug a second toy port to see the
	 * whole probe path run again: bus -> toy_probe -> NEW event. */
	rte_eth_dev_callback_register(RTE_ETH_ALL, RTE_ETH_EVENT_NEW,
				      new_port_cb, NULL);
	if (rte_dev_probe("net_toy1,pattern=0xcd,rate=2") == 0) {
		uint16_t p1;
		if (rte_eth_dev_get_port_by_name("net_toy1", &p1) == 0) {
			rte_eth_dev_close(p1);      /* never started */
			printf("[app] hot-unplug net_toy1: %d\n",
			       rte_eal_hotplug_remove("vdev", "net_toy1"));
		}
	}

	struct rte_eth_dev_info info;
	if (rte_eth_dev_info_get(port, &info) != 0)
		rte_exit(EXIT_FAILURE, "dev_info\n");
	printf("[app] port %u driver=%s rx_desc_lim=[%u..%u align %u] "
	       "default rx_free_thresh=%u\n", port, info.driver_name,
	       info.rx_desc_lim.nb_min, info.rx_desc_lim.nb_max,
	       info.rx_desc_lim.nb_align, info.default_rxconf.rx_free_thresh);

	struct rte_mempool *mp = rte_pktmbuf_pool_create("toy_pool", 1023, 32,
			0, RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	struct rte_eth_conf conf = {0};
	struct rte_eth_rxconf rxc = info.default_rxconf;
	struct rte_eth_txconf txc = info.default_txconf;
	rxc.rx_free_thresh = 16;
	txc.tx_rs_thresh = 8;
	txc.tx_free_thresh = 16;
	if (mp == NULL || rte_eth_dev_configure(port, 1, 1, &conf) != 0)
		rte_exit(EXIT_FAILURE, "configure\n");

	/* a PMD constraint at work: 64 descriptors with rx_free_thresh 32
	 * is rejected by our rx_queue_setup (needs ring > 2 * thresh) */
	struct rte_eth_rxconf bad = rxc;
	bad.rx_free_thresh = 32;
	printf("[app] rx_queue_setup(64 desc, rx_free_thresh=32) = %d\n",
	       rte_eth_rx_queue_setup(port, 0, NB_DESC, 0, &bad, mp));
	if (rte_eth_rx_queue_setup(port, 0, NB_DESC, 0, &rxc, mp) != 0 ||
	    rte_eth_tx_queue_setup(port, 0, NB_DESC, 0, &txc) != 0 ||
	    rte_eth_dev_start(port) != 0)
		rte_exit(EXIT_FAILURE, "queue setup / start\n");

	struct rte_eth_burst_mode bm;
	struct rte_eth_rxq_info qi;
	if (rte_eth_rx_burst_mode_get(port, 0, &bm) == 0)
		printf("[app] rx burst mode: %s\n", bm.info);
	if (rte_eth_rx_queue_info_get(port, 0, &qi) == 0)
		printf("[app] rxq0: nb_desc=%u rx_free_thresh=%u buf=%u B\n",
		       qi.nb_desc, qi.conf.rx_free_thresh, qi.rx_buf_size);

	/* --- phase A: poll 4 at a time while 8 arrive per poll ------- */
	printf("\nphase A: rx_burst(4) per poll; the toy NIC delivers rate= packets per poll\n");
	printf("poll got count  ring (offset 0 = next to receive; D=done .=avail u=sw-held)\n");
	for (int i = 1; i <= 18; i++) {
		uint16_t n = rte_eth_rx_burst(port, 0, pkts + held, 4);
		held += n;
		ring_map(port, map);
		if (i <= 3 || i >= 14 || i == 8)
			printf("%4d %3u %5d  %s\n", i, n,
			       rte_eth_rx_queue_count(port, 0), map);
		else if (i == 4)
			printf("   ...\n");
	}
	printf("first packet: len=%u byte0=0x%02x\n", pkts[0]->pkt_len,
	       *rte_pktmbuf_mtod(pkts[0], uint8_t *));
	print_stats(port);

	/* --- phase B: catch up with big bursts ------------------------ */
	printf("\nphase B: rx_burst(32) until the queue is empty\n");
	rte_pktmbuf_free_bulk(pkts, held);      /* drop what phase A got */
	for (int i = 1; i <= 3; i++) {
		uint16_t n = rte_eth_rx_burst(port, 0, pkts, 32);
		ring_map(port, map);
		printf("%4d %3u %5d  %s\n", i, n,
		       rte_eth_rx_queue_count(port, 0), map);
		rte_pktmbuf_free_bulk(pkts, n);
	}

	/* --- phase C: transmit, watch RS/DD and lazy cleanup ---------- */
	held = 0;
	for (int polls = 0; held < 60 && polls < 1000; polls++)  /* bounded */
		held += rte_eth_rx_burst(port, 0, pkts + held, 60 - held);
	printf("\nphase C: tx_burst %u packets, 5 per call (tx ring 64, "
	       "tx_rs_thresh=8, tx_free_thresh=16)\n", held);
	printf("mbufs in use before TX: %u (64 armed in the RX ring + %u held)\n",
	       rte_mempool_in_use_count(mp), held);
	unsigned int sent = 0;
	for (int call = 1; sent < held; call++) {
		uint16_t n = rte_eth_tx_burst(port, 0, pkts + sent,
					      RTE_MIN(5u, held - sent));
		sent += n;
		if (call % 3 == 0 || sent == held)
			printf("  after call %2d: sent=%2u  mbufs in use=%u\n",
			       call, sent, rte_mempool_in_use_count(mp));
	}
	/* tail is 60 here: offsets 0,8,.. land mid-group (60,68,..), offsets
	 * 4,12,.. land on group starts (64,72,..), the case where a naive
	 * round-up picks the wrong group. Both rows must agree. */
	for (int start = 0; start <= 4; start += 4) {
		printf("tx descriptor status at offsets %d,%d,..,%d: ",
		       start, start + 8, start + 56);
		for (int o = start; o < 64; o += 8) {
			int s = rte_eth_tx_descriptor_status(port, 0, o);
			printf("%s ", s == RTE_ETH_TX_DESC_DONE ? "DONE" :
				      s == RTE_ETH_TX_DESC_FULL ? "FULL" : "?");
		}
		printf("\n");
	}
	printf("rte_eth_tx_done_cleanup(port, 0, 0) freed %d mbufs\n",
	       rte_eth_tx_done_cleanup(port, 0, 0));
	printf("mbufs in use after cleanup: %u (64 armed in the RX ring, the rest wait for an RS bit)\n",
	       rte_mempool_in_use_count(mp));
	print_stats(port);

#ifdef TOY_XSTATS
	int nx = rte_eth_xstats_get_names(port, NULL, 0);
	struct rte_eth_xstat_name *xn = calloc(nx, sizeof(*xn));
	struct rte_eth_xstat *xv = calloc(nx, sizeof(*xv));
	if (xn && xv && rte_eth_xstats_get_names(port, xn, nx) == nx &&
	    rte_eth_xstats_get(port, xv, nx) == nx) {
		printf("\nxstats (%d):\n", nx);
		for (int i = 0; i < nx; i++)
			printf("  %-22s %" PRIu64 "\n", xn[xv[i].id].name, xv[i].value);
	}
	free(xn);
	free(xv);
#endif

	rte_eth_dev_stop(port);
	rte_eth_dev_close(port);
	printf("\nmbufs in use after stop+close: %u\n", rte_mempool_in_use_count(mp));
	rte_mempool_free(mp);
	rte_eal_cleanup();
	return 0;
}
