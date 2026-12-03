/* SPDX-License-Identifier: BSD-3-Clause
 *
 * Exercise 3 solution: WRED = one RED curve per packet colour.
 * The thresholds are the ones examples/qos_sched/profile_red.cfg uses for
 * every traffic class: min_th 48/40/32 (green/yellow/red), max_th 64,
 * maxp 1/10, wq_log2 9. Red packets start being dropped first, green last.
 * We measure each curve by feeding rte_red_enqueue() a constant queue size.
 *
 * run: ./wred_colors -l 0 --no-pci --no-huge -m 64 --file-prefix=ch21-wred
 */
#include <stdio.h>
#include <stdlib.h>
#include <rte_eal.h>
#include <rte_random.h>
#include <rte_meter.h>          /* enum rte_color */
#include <rte_red.h>

int
main(int argc, char **argv)
{
	static const uint16_t min_th[RTE_COLORS] = { 48, 40, 32 };
	struct rte_red_config cfg[RTE_COLORS];

	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	rte_srand(2111);
	for (int c = 0; c < RTE_COLORS; c++)
		if (rte_red_config_init(&cfg[c], 9, min_th[c], 64, 10) != 0)
			rte_exit(EXIT_FAILURE, "bad RED config\n");

	printf("WRED (min_th G/Y/R = 48/40/32, max_th 64, maxp 1/10): measured drop rate\n");
	printf("  queue   green   yellow     red\n");
	for (unsigned int q = 28; q <= 68; q += 4) {
		printf("  %5u", q);
		for (int c = 0; c < RTE_COLORS; c++) {
			struct rte_red red;
			unsigned int drops = 0, n = 100000;
			rte_red_rt_data_init(&red);
			for (int i = 0; i < 20 << 9; i++)          /* EWMA warm-up */
				rte_red_enqueue(&cfg[c], &red, q, 0);
			for (unsigned int i = 0; i < n; i++)
				drops += rte_red_enqueue(&cfg[c], &red, q, 0) != 0;
			printf("  %6.4f", (double)drops / n);
		}
		printf("\n");
	}
	rte_eal_cleanup();
	return 0;
}
