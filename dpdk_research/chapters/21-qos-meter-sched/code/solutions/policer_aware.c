/* SPDX-License-Identifier: BSD-3-Clause
 *
 * Exercise 1 solution: the policer made colour-aware. The incoming DSCP
 * (AF11 green, AF12 yellow, AF13 red) is the input colour, and
 * rte_meter_trtcm_color_aware_check() never returns a colour better than
 * the input. All the code is in ../policer.c behind COLOR_AWARE.
 */
#define COLOR_AWARE 1
#include "../policer.c"
