/* SPDX-License-Identifier: BSD-3-Clause
 *
 * dir24_visual.c - watch DIR-24-8 work, one table entry at a time.
 *
 * rte_lpm stores IPv4 routes in two arrays:
 *   tbl24: 2^24 entries, indexed by the top 24 bits of the address
 *   tbl8 : groups of 256 entries, indexed by the low 8 bits, used only
 *          below a tbl24 entry whose prefix is longer than /24
 *
 * This program installs four nested routes, diffs tbl24/tbl8 after every
 * change to show which entries were written (prefix expansion), traces
 * lookups entry by entry, then deletes routes to show the covering
 * prefix being re-expanded and a tbl8 group being freed.
 *
 * It reads lpm->tbl24 and lpm->tbl8 directly. struct rte_lpm is marked
 * @internal in rte_lpm.h: fine for a teaching x-ray, never do it in an app.
 *
 * Run: ./dir24_visual -l 0 --no-pci --no-huge -m 256 --file-prefix=ch18-dir
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <rte_eal.h>
#include <rte_ip.h>
#include <rte_errno.h>
#include <rte_lpm.h>

#define N_TBL8S 4                       /* tiny on purpose */
#define TBL24_N RTE_LPM_TBL24_NUM_ENTRIES
#define TBL8_N  (N_TBL8S * RTE_LPM_TBL8_GROUP_NUM_ENTRIES)

static struct rte_lpm_tbl_entry *old24, *old8;   /* snapshots for diffing */

static void ip_str(uint32_t ip, char *b)
{
	sprintf(b, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}

static void snapshot(const struct rte_lpm *lpm)
{
	memcpy(old24, lpm->tbl24, sizeof(lpm->tbl24));
	memcpy(old8, lpm->tbl8, TBL8_N * sizeof(*old8));
}

static void entry_str(const struct rte_lpm_tbl_entry *e, int is24, char *b)
{
	if (is24 && e->valid && e->valid_group)
		sprintf(b, "{valid=1 group=1 -> tbl8 group %u}", e->next_hop);
	else if (e->valid)
		sprintf(b, "{valid=1 depth=%u nh=%u}", e->depth, e->next_hop);
	else
		sprintf(b, "{valid=0}");
}

/* Entry value for comparison. In tbl8, the valid_group bit of entry 0 of a
 * group only says "this group is allocated"; leave it out of the diff and
 * report it separately. */
static uint32_t cmpval(const struct rte_lpm_tbl_entry *e, int is24)
{
	struct rte_lpm_tbl_entry c = *e;
	if (!is24)
		c.valid_group = 0;
	return c.val;
}

/* Print contiguous runs of changed entries in one table. */
static void diff_table(const char *name, const struct rte_lpm_tbl_entry *now,
		       const struct rte_lpm_tbl_entry *was, uint32_t n, int is24)
{
	uint32_t i = 0, total = 0;
	if (!is24)
		for (uint32_t g = 0; g < n / 256; g++)
			if (now[g * 256].valid_group != was[g * 256].valid_group) {
				printf("    tbl8  group %u: %s\n", g, now[g * 256].valid_group ?
				       "ALLOCATED (in-use flag set)" :
				       "FREED (in-use flag cleared; other entries keep old data)");
				total++;
			}
	while (i < n) {
		if (cmpval(&now[i], is24) == cmpval(&was[i], is24)) { i++; continue; }
		uint32_t s = i;
		while (i < n && cmpval(&now[i], is24) != cmpval(&was[i], is24) &&
		       cmpval(&now[i], is24) == cmpval(&now[s], is24))
			i++;
		char e[64];
		entry_str(&now[s], is24, e);
		if (is24)
			printf("    %s[0x%06x..0x%06x] %7u entries := %s\n",
			       name, s, i - 1, i - s, e);
		else
			printf("    %s[group %u, %3u..%3u] %4u entries := %s\n", name,
			       s / 256, s % 256, (i - 1) % 256, i - s, e);
		total += i - s;
	}
	if (total == 0)
		printf("    %s: no change\n", name);
}

static void show_change(const struct rte_lpm *lpm)
{
	diff_table("tbl24", lpm->tbl24, old24, TBL24_N, 1);
	diff_table("tbl8 ", lpm->tbl8, old8, TBL8_N, 0);
}

static int groups_in_use(const struct rte_lpm *lpm)
{
	int g, n = 0;
	for (g = 0; g < N_TBL8S; g++)
		n += lpm->tbl8[g * 256].valid_group;
	return n;
}

/* Walk a lookup the way rte_lpm_lookup() does, printing each read. */
static void trace_lookup(const struct rte_lpm *lpm, uint32_t ip)
{
	char a[20], e[64];
	uint32_t idx24 = ip >> 8, nh;
	const struct rte_lpm_tbl_entry *t24 = &lpm->tbl24[idx24];

	ip_str(ip, a);
	entry_str(t24, 1, e);
	printf("  lookup %-14s read 1: tbl24[0x%06x] %s\n", a, idx24, e);
	if (t24->valid && t24->valid_group) {
		uint32_t idx8 = t24->next_hop * 256 + (ip & 0xff);
		entry_str(&lpm->tbl8[idx8], 0, e);
		printf("  %-21s read 2: tbl8[group %u][%u] %s\n", "", t24->next_hop,
		       ip & 0xff, e);
	}
	int r = rte_lpm_lookup(lpm, ip, &nh);   /* the real API must agree */
	if (r == 0)
		printf("  %-21s => next hop %u\n", "", nh);
	else
		printf("  %-21s => miss (rte_lpm_lookup returned %d)\n", "", r);
}

static void do_add(struct rte_lpm *lpm, uint32_t ip, uint8_t d, uint32_t nh)
{
	char a[20];
	ip_str(ip, a);
	snapshot(lpm);
	int r = rte_lpm_add(lpm, ip, d, nh);
	printf("\nrte_lpm_add(%s/%u, nh=%u) = %d   (tbl8 groups in use: %d/%d)\n",
	       a, d, nh, r, groups_in_use(lpm), N_TBL8S);
	show_change(lpm);
}

static void do_del(struct rte_lpm *lpm, uint32_t ip, uint8_t d)
{
	char a[20];
	ip_str(ip, a);
	snapshot(lpm);
	int r = rte_lpm_delete(lpm, ip, d);
	printf("\nrte_lpm_delete(%s/%u) = %d   (tbl8 groups in use: %d/%d)\n",
	       a, d, r, groups_in_use(lpm), N_TBL8S);
	show_change(lpm);
}

int main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	struct rte_lpm_config cfg = { .max_rules = 16, .number_tbl8s = N_TBL8S };
	struct rte_lpm *lpm = rte_lpm_create("ch18_dir", SOCKET_ID_ANY, &cfg);
	if (lpm == NULL)
		rte_exit(EXIT_FAILURE, "rte_lpm_create failed: %s\n", rte_strerror(rte_errno));
	old24 = malloc(sizeof(lpm->tbl24));
	old8 = malloc(TBL8_N * sizeof(*old8));
	if (old24 == NULL || old8 == NULL)
		rte_exit(EXIT_FAILURE, "malloc of the snapshot tables failed\n");
	printf("tbl24 = %u entries x %zu B = %zu MiB, tbl8 = %d groups x 256 entries\n",
	       TBL24_N, sizeof(struct rte_lpm_tbl_entry),
	       sizeof(lpm->tbl24) >> 20, N_TBL8S);

	printf("\n=== 1. Add four nested routes ===");
	do_add(lpm, RTE_IPV4(10, 0, 0, 0), 8, 1);     /* 2^16 tbl24 entries */
	do_add(lpm, RTE_IPV4(10, 1, 0, 0), 16, 2);    /* 2^8 entries overwrite the /8 */
	do_add(lpm, RTE_IPV4(10, 1, 1, 0), 24, 3);    /* exactly 1 tbl24 entry */
	do_add(lpm, RTE_IPV4(10, 1, 1, 128), 25, 4);  /* > /24: needs a tbl8 group */

	printf("\n=== 2. Lookups: one read, or two when tbl24 points to a tbl8 group ===\n");
	trace_lookup(lpm, RTE_IPV4(10, 200, 3, 4));
	trace_lookup(lpm, RTE_IPV4(10, 1, 7, 7));
	trace_lookup(lpm, RTE_IPV4(10, 1, 1, 5));
	trace_lookup(lpm, RTE_IPV4(10, 1, 1, 200));
	trace_lookup(lpm, RTE_IPV4(192, 168, 0, 1));

	printf("\n=== 3. A shorter prefix added later does not overwrite longer ones ===");
	do_add(lpm, RTE_IPV4(10, 1, 0, 0), 20, 5);    /* 10.1.0-15.x; skips 10.1.1.0/24 */

	printf("\n=== 4. Deletes re-expand the covering prefix ===");
	do_del(lpm, RTE_IPV4(10, 1, 1, 128), 25);     /* group freed, tbl24 back to /24 */
	do_del(lpm, RTE_IPV4(10, 1, 1, 0), 24);       /* entry re-filled from /20 */
	trace_lookup(lpm, RTE_IPV4(10, 1, 1, 200));

	printf("\n=== 5. Run out of tbl8 groups ===\n");
	for (int i = 0; i < N_TBL8S + 1; i++) {
		uint32_t ip = RTE_IPV4(172, 16, i, 16);
		char a[20];
		ip_str(ip, a);
		int r = rte_lpm_add(lpm, ip, 28, 100 + i);
		printf("rte_lpm_add(%s/28) = %d%s  (groups in use %d/%d)\n", a, r,
		       r == -ENOSPC ? " (-ENOSPC: no free tbl8 group)" : "",
		       groups_in_use(lpm), N_TBL8S);
	}

	free(old24);
	free(old8);
	rte_lpm_free(lpm);
	rte_eal_cleanup();
	return 0;
}
