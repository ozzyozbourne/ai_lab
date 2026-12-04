/* SPDX-License-Identifier: BSD-3-Clause
 *
 * swx_run.c - the SWX pipeline build flow done by hand (chapter 28).
 *
 * dpdk-pipeline hides four steps behind its CLI. This program performs them
 * itself so you can see every API call:
 *
 *   1. rte_swx_pipeline_codegen()      swx/route.spec  -> swx/gen/route.c
 *   2. system("gcc ...")               route.c -> route.o -> route.so
 *   3. rte_swx_pipeline_build_from_lib() route.so + swx/route.io -> pipeline
 *   4. control plane: rte_swx_ctl_pipeline_create(), table_entry_read/add
 *      for each line of swx/route_table.txt, then commit (atomic)
 *   5. data plane: rte_swx_pipeline_run() in a loop, then _flush()
 *   6. read port and table statistics through the ctl API
 *
 * Step 2 needs a C compiler and DPDK headers at RUN time; that is the price
 * of compiling the P4-like program to native code. The generated file also
 * includes the internal header rte_swx_pipeline_internal.h, which only the
 * DPDK source tree has, so set RTE_INSTALL_DIR to that tree (as for
 * dpdk-pipeline); without it step 2 fails and the program says so.
 *
 * Run from code/ (paths are relative):
 *   RTE_INSTALL_DIR=$DPDK_SRC ./swx_run -l 0 --no-pci --no-huge -m 256 \
 *       --file-prefix=ch28-swxrun
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_mbuf.h>
#include <rte_cycles.h>
#include <rte_swx_pipeline.h>
#include <rte_swx_ctl.h>

#define SPEC   "swx/route.spec"
#define CODE   "swx/gen/route.c"
#define OBJ    "swx/gen/route.o"
#define LIB    "swx/gen/route.so"
#define IOSPEC "swx/route.io"
#define TABLE  "swx/route_table.txt"

static int
step_codegen(void)
{
	FILE *spec = fopen(SPEC, "r");
	FILE *code = fopen(CODE, "w");
	uint32_t err_line = 0;
	const char *err_msg = NULL;

	if (spec == NULL || code == NULL) {
		printf("cannot open %s or %s\n", SPEC, CODE);
		return -1;
	}
	int ret = rte_swx_pipeline_codegen(spec, code, &err_line, &err_msg);
	fclose(spec);
	fclose(code);
	if (ret != 0) {
		printf("codegen error %d at %s line %u: %s\n", ret, SPEC, err_line,
		       err_msg ? err_msg : "?");
		return -1;
	}
	return 0;
}

static int
step_compile(void)
{
	/* The generated C includes rte_swx_pipeline_internal.h, which is NOT
	 * installed: it only exists in the DPDK source tree (lib/pipeline). That
	 * is why dpdk-pipeline wants RTE_INSTALL_DIR = a DPDK source tree. */
	const char *src = getenv("RTE_INSTALL_DIR");
	char inc[512] = "";
	char cmd[1024];

	if (src != NULL)
		snprintf(inc, sizeof(inc), "-I %s/lib/pipeline ", src);
	else
		printf("  (RTE_INSTALL_DIR not set: using installed headers only)\n");
	snprintf(cmd, sizeof(cmd),
		 "gcc -c -O3 -fpic -Wno-deprecated-declarations -o %s %s "
		 "%s$(pkg-config --cflags libdpdk) && gcc -shared %s -o %s", OBJ, CODE,
		 inc, OBJ, LIB);
	printf("  $ %s\n", cmd);
	fflush(stdout);
	return system(cmd) == 0 ? 0 : -1;
}

/* The entry returned by table_entry_read() is plain malloc() memory that
 * the caller owns (table_entry_add() copies it); there is no library
 * free function, so free it like examples/pipeline/cli.c does. */
static void
entry_free(struct rte_swx_table_entry *e)
{
	free(e->key);
	free(e->key_mask);
	free(e->action_data);
	free(e);
}

static int
step_load_table(struct rte_swx_ctl_pipeline *ctl)
{
	FILE *f = fopen(TABLE, "r");
	char line[256];
	int n = 0;

	if (f == NULL)
		return -1;
	while (fgets(line, sizeof(line), f) != NULL) {
		int blank = 0;
		struct rte_swx_table_entry *e =
			rte_swx_ctl_pipeline_table_entry_read(ctl, "route", line, &blank);
		if (e == NULL) {
			if (!blank)
				printf("  bad entry: %s", line);
			continue;
		}
		/* staged only: invisible to packets until commit */
		if (rte_swx_ctl_pipeline_table_entry_add(ctl, "route", e) == 0)
			n++;
		entry_free(e);
	}
	fclose(f);
	return n;
}

int
main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	/* the I/O spec names this pool ("mempool MEMPOOL0"); it is looked up by name */
	if (rte_pktmbuf_pool_create("MEMPOOL0", 4096, 256, 0, 2176, SOCKET_ID_ANY) == NULL)
		rte_exit(EXIT_FAILURE, "mempool: %s\n", rte_strerror(rte_errno));

	printf("1. codegen  %s -> %s\n", SPEC, CODE);
	if (step_codegen() != 0)
		rte_exit(EXIT_FAILURE, "codegen failed\n");

	printf("2. compile  %s -> %s\n", CODE, LIB);
	uint64_t t0 = rte_get_timer_cycles();
	if (step_compile() != 0)
		rte_exit(EXIT_FAILURE, "compile failed\n");
	printf("   compile took %.2f s\n",
	       (double)(rte_get_timer_cycles() - t0) / rte_get_timer_hz());

	printf("3. build_from_lib %s + %s\n", LIB, IOSPEC);
	FILE *io = fopen(IOSPEC, "r");
	struct rte_swx_pipeline *p = NULL;
	int ret = io ? rte_swx_pipeline_build_from_lib(&p, "ROUTE", LIB, io, SOCKET_ID_ANY) : -1;
	if (io)
		fclose(io);
	if (ret != 0)
		rte_exit(EXIT_FAILURE, "build_from_lib: %d\n", ret);

	struct rte_swx_ctl_pipeline_info info;
	rte_swx_ctl_pipeline_info_get(p, &info);
	printf("   pipeline %s: %u in ports, %u out ports (incl. drop port), %u actions, %u tables\n",
	       info.name, info.n_ports_in, info.n_ports_out, info.n_actions, info.n_tables);

	printf("4. control plane: stage entries from %s, then commit\n", TABLE);
	struct rte_swx_ctl_pipeline *ctl = rte_swx_ctl_pipeline_create(p);
	if (ctl == NULL)
		rte_exit(EXIT_FAILURE, "rte_swx_ctl_pipeline_create failed\n");
	int n = step_load_table(ctl);
	ret = rte_swx_ctl_pipeline_commit(ctl, 1);
	printf("   staged %d entries, commit -> %d\n", n, ret);
	if (ret != 0)
		rte_exit(EXIT_FAILURE, "commit failed: %s\n", strerror(-ret));
	rte_swx_ctl_pipeline_table_fprintf(stdout, ctl, "route");

	printf("5. data plane: rte_swx_pipeline_run() x 2000 iterations of 16 instructions\n");
	for (int i = 0; i < 2000; i++)
		rte_swx_pipeline_run(p, 16);
	rte_swx_pipeline_flush(p);

	printf("6. statistics\n");
	for (uint32_t i = 0; i < info.n_ports_in; i++) {
		struct rte_swx_port_in_stats s;
		rte_swx_ctl_pipeline_port_in_stats_read(p, i, &s);
		printf("   in  port %u: %lu pkts, %lu bytes, %lu empty polls\n", i,
		       (unsigned long)s.n_pkts, (unsigned long)s.n_bytes, (unsigned long)s.n_empty);
	}
	for (uint32_t i = 0; i < info.n_ports_out; i++) {
		struct rte_swx_port_out_stats s;
		rte_swx_ctl_pipeline_port_out_stats_read(p, i, &s);
		/* a pcap sink writes the packet, then frees it: it counts every
		 * packet in n_pkts_drop, not n_pkts */
		printf("   out port %u%s: n_pkts %lu, n_pkts_drop %lu\n", i,
		       i == info.n_ports_out - 1 ? " (drop port)" : "",
		       (unsigned long)s.n_pkts, (unsigned long)s.n_pkts_drop);
	}
	uint64_t per_action[16] = { 0 };
	struct rte_swx_table_stats ts = { .n_pkts_action = per_action };
	rte_swx_ctl_pipeline_table_stats_read(p, "route", &ts);
	printf("   table route: hit %lu, miss %lu", (unsigned long)ts.n_pkts_hit,
	       (unsigned long)ts.n_pkts_miss);
	for (uint32_t a = 0; a < info.n_actions && a < 16; a++) {
		struct rte_swx_ctl_action_info ai;
		rte_swx_ctl_action_info_get(p, a, &ai);
		printf(", %s %lu", ai.name, (unsigned long)per_action[a]);
	}
	printf("\n");

	/* Teardown. In 26.11 the ctl object and the pipeline share the table
	 * object of a wildcard (wm) table that has no incremental add: ctl's
	 * "next" state points at the live object (lib/pipeline/rte_swx_ctl.c,
	 * table_state_create). Freeing both frees that object twice and EAL
	 * prints "Error: Invalid memory". dpdk-pipeline never frees either; we
	 * free the pipeline (ports, tables, the .so) and leave ctl to exit(). */
	rte_swx_pipeline_free(p);
	rte_eal_cleanup();
	return 0;
}
