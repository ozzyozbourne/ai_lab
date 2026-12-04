/* SPDX-License-Identifier: BSD-3-Clause
 *
 * Exercise 4 solution: use rte_rib_get_nxt() to list the more-specific
 * routes under 10.0.0.0/8, first all of them (RTE_RIB_GET_NXT_ALL), then only
 * the top-level ones (RTE_RIB_GET_NXT_COVER). Also shows lookup_parent and the
 * per-node extension area (here: a route "metric").
 * Part 2 repeats the same walk on the RIB that a DIR24_8 FIB keeps inside
 * itself (rte_fib_get_rib): rte_fib_add() inserts into that RIB first, so the
 * control plane can query it exactly like a stand-alone one.
 *
 * Run: ./rib_walk -l 0 --no-pci --no-huge -m 64 --file-prefix=ch18-rib
 */
#include <stdio.h>
#include <inttypes.h>
#include <rte_errno.h>
#include <rte_eal.h>
#include <rte_ip.h>
#include <rte_rib.h>
#include <rte_fib.h>

struct ext { uint32_t metric; };             /* user data stored in each node */

static void pr(const char *pfx, struct rte_rib_node *n)
{
	uint32_t ip; uint8_t d; uint64_t nh;
	rte_rib_get_ip(n, &ip);
	rte_rib_get_depth(n, &d);
	rte_rib_get_nh(n, &nh);
	printf("%s%u.%u.%u.%u/%u nh=%" PRIu64 " metric=%u\n", pfx, ip >> 24, (ip >> 16) & 255,
	       (ip >> 8) & 255, ip & 255, d, nh, ((struct ext *)rte_rib_get_ext(n))->metric);
}

static const struct { uint32_t ip; uint8_t d; } r[] = {
	{ RTE_IPV4(10, 0, 0, 0), 8 },   { RTE_IPV4(10, 1, 0, 0), 16 },
	{ RTE_IPV4(10, 1, 1, 0), 24 },  { RTE_IPV4(10, 1, 1, 128), 25 },
	{ RTE_IPV4(10, 2, 0, 0), 16 },  { RTE_IPV4(10, 200, 3, 0), 24 },
	{ RTE_IPV4(11, 0, 0, 0), 8 },   { RTE_IPV4(0, 0, 0, 0), 0 },
};

/* The three queries of the exercise; works on any IPv4 RIB. */
static void walk(struct rte_rib *rib)
{
	struct rte_rib_node *n = NULL;
	printf("RTE_RIB_GET_NXT_ALL under 10.0.0.0/8:\n");
	while ((n = rte_rib_get_nxt(rib, RTE_IPV4(10, 0, 0, 0), 8, n, RTE_RIB_GET_NXT_ALL)))
		pr("  ", n);
	printf("RTE_RIB_GET_NXT_COVER under 10.0.0.0/8 (first level only):\n");
	while ((n = rte_rib_get_nxt(rib, RTE_IPV4(10, 0, 0, 0), 8, n, RTE_RIB_GET_NXT_COVER)))
		pr("  ", n);
	printf("lookup 10.1.1.200 and its parents:\n");
	for (n = rte_rib_lookup(rib, RTE_IPV4(10, 1, 1, 200)); n; n = rte_rib_lookup_parent(n))
		pr("  ", n);
}

int main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		return 1;
	struct rte_rib_conf c = { .ext_sz = sizeof(struct ext), .max_nodes = 64 };
	struct rte_rib *rib = rte_rib_create("walk", SOCKET_ID_ANY, &c);
	if (rib == NULL)
		rte_exit(EXIT_FAILURE, "rte_rib_create(walk): %s\n", rte_strerror(rte_errno));
	for (unsigned i = 0; i < RTE_DIM(r); i++) {
		struct rte_rib_node *n = rte_rib_insert(rib, r[i].ip, r[i].d);
		if (n == NULL)
			rte_exit(EXIT_FAILURE, "rte_rib_insert: %s\n", rte_strerror(rte_errno));
		rte_rib_set_nh(n, i + 1);
		((struct ext *)rte_rib_get_ext(n))->metric = 10 * (i + 1);
	}
	printf("--- part 1: stand-alone rte_rib ---\n");
	walk(rib);
	rte_rib_free(rib);

	/* Part 2: the same routes through rte_fib_add(). rib_ext_sz gives the
	 * FIB's internal RIB nodes the same extension area. */
	struct rte_fib_conf fc = {
		.type = RTE_FIB_DIR24_8, .default_nh = 0, .max_routes = 64,
		.rib_ext_sz = sizeof(struct ext),
		/* 1-byte next hops: tbl24 is 2^24 x 1 B = 16 MB, fits in -m 64 */
		.dir24_8 = { .nh_sz = RTE_FIB_DIR24_8_1B, .num_tbl8 = 16 },
	};
	struct rte_fib *fib = rte_fib_create("walkfib", SOCKET_ID_ANY, &fc);
	if (fib == NULL)
		rte_exit(EXIT_FAILURE, "rte_fib_create: %s\n", rte_strerror(rte_errno));
	struct rte_rib *frib = rte_fib_get_rib(fib);
	for (unsigned i = 0; i < RTE_DIM(r); i++) {
		if (rte_fib_add(fib, r[i].ip, r[i].d, i + 1) < 0)
			rte_exit(EXIT_FAILURE, "rte_fib_add failed\n");
		/* the FIB inserted the node; find it to fill in our metric */
		struct rte_rib_node *n = rte_rib_lookup_exact(frib, r[i].ip, r[i].d);
		((struct ext *)rte_rib_get_ext(n))->metric = 10 * (i + 1);
	}
	printf("--- part 2: the RIB inside a DIR24_8 FIB (rte_fib_get_rib) ---\n");
	walk(frib);
	uint32_t ip = RTE_IPV4(10, 1, 1, 200);
	uint64_t nh;
	rte_fib_lookup_bulk(fib, &ip, &nh, 1);
	printf("data path: rte_fib_lookup_bulk(10.1.1.200) -> nh=%" PRIu64 " (same as the RIB's best match)\n", nh);
	rte_fib_free(fib);
	rte_eal_cleanup();
	return 0;
}
