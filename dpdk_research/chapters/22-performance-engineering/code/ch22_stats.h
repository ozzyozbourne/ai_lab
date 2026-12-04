/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 22: tiny helpers shared by the measurement labs.
 *
 *   - stats5(): median, min and max of N samples (the course publishes
 *     "median of >= 5 runs, with min and max", never a single run).
 *   - cyc2ns(): convert TSC cycles to nanoseconds with rte_get_tsc_hz().
 *   - keep(): an empty asm statement that tells the compiler a value is
 *     used, so a benchmark loop is not deleted as dead code.
 */
#ifndef CH22_STATS_H
#define CH22_STATS_H

#include <stdint.h>
#include <stdlib.h>
#include <rte_cycles.h>

#define NRUNS 5

struct stat5 {
	double med, min, max;
};

static int
dbl_cmp(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;

	return (x > y) - (x < y);
}

/* Median, min and max of n samples (n is small: sort a copy). */
static inline struct stat5
stats5(const double *v, int n)
{
	double s[64];
	struct stat5 r;
	int i;

	for (i = 0; i < n && i < 64; i++)
		s[i] = v[i];
	qsort(s, n, sizeof(double), dbl_cmp);
	r.min = s[0];
	r.max = s[n - 1];
	r.med = (n & 1) ? s[n / 2] : (s[n / 2 - 1] + s[n / 2]) / 2.0;
	return r;
}

static inline double
cyc2ns(double cycles)
{
	return cycles * 1e9 / (double)rte_get_tsc_hz();
}

/* Make the compiler believe 'v' is read: defeats dead-code elimination
 * without adding any instruction. */
#define keep(v) __asm__ volatile("" : : "r"(v) : "memory")

#endif /* CH22_STATS_H */
