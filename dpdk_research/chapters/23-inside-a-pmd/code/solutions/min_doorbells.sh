#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Exercise 2 solution: at 80% load, find the rx_free_thresh that gives the
# fewest doorbells per 1000 packets while imissed stays at its minimum.
# Uses the deterministic model of desc_ring_sim (same output every run).
set -u
cd "$(dirname "$0")/.."
out=$(timeout -s INT -k 5 20 ./desc_ring_sim -l 0 --no-pci --no-huge -m 64 \
	--file-prefix=ch23-sol2 --log-level=lib.eal:error -- --load=80 --scan --skip-live)
echo "$out" | sed -n '/Part 2/,$p'
echo
# columns: load thresh doorbells/1k imissed imissed% busy%
echo "$out" | awk '$1 ~ /%$/ && $2 ~ /^[0-9]+$/ {
	if (min == "" || $4 < min) min = $4
	row[NR] = $0; th[NR] = $2; db[NR] = $3; im[NR] = $4 }
	END { best = ""; for (i in row) if (im[i] == min && (best == "" || db[i] < db[best])) best = i
	      printf "best rx_free_thresh at 80%% load: %d (%.1f doorbells per 1000 packets, imissed %d)\n",
		     th[best], db[best], im[best] }'
