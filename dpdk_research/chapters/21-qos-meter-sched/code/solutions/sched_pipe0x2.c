/* SPDX-License-Identifier: BSD-3-Clause
 *
 * Exercise 2 solution: pipe 0 gets twice the rate of the other pipes
 * (800 kB/s vs 400 kB/s). Only the pipe profile changes; see PIPE0_X2 in
 * ../sched_mini.c.
 */
#define PIPE0_X2 1
#include "../sched_mini.c"
