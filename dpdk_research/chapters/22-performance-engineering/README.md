# Chapter 22: Performance Engineering: Cycles, Caches, Batching, SIMD, NUMA and Power

Open `index.html` in a browser (works from `file://`, no network needed).
`ch22.js` holds the widgets and charts: a cycle-budget bar (drag measured cost
tokens into one packet's budget at 10 to 200 Gb/s), a prefetch-pipeline model
(distance and miss-latency sliders, timeline plus U-curve), a latency
histogram explorer on the real `latency_hist` data (quiet vs noisy neighbour,
200 kpps vs 1 Mpps, mean vs percentiles), an Rx-interrupt step-through with
predict-then-step and a removable re-poll, and charts of the measured burst
sweep, working-set ladder and prefetch-distance curves. The numbers in the
page and in `window.CH22_DATA` come from `code/expected_output.txt`.

## Code (`code/`)

| File | What it shows |
|---|---|
| `layout_lab.c` | hot/cold struct layout (`flow_mixed` vs `flow_hot`, both 128 B) behind `rte_hash` and alone, 16 Ki and 1 Mi flows; random pointer-chase sweep 32 KB to 256 MB (the latency ladder); `make ptype` prints the offsets with gdb |
| `prefetch_lab.c` | prefetch distance sweep 0 to 65536 on a 64 MB table (the U-curve), 4 KB pages vs 2 MB hugepages, `rte_prefetch0/1/2/non_temporal` |
| `branch_simd_lab.c` | A: mispredict cost, `likely`/`unlikely`, `__rte_hot/__rte_cold`; B: IPv4 checksum scalar/SSE4.1/AVX2/AVX-512 chosen by `rte_vect_get_max_simd_bitwidth()` + CPU flags (`--part B`); C: `rte_memcpy` vs `memcpy`, constant and variable sizes |
| `burst_sweep.sh` | testpmd io on two net_null ports with `--record-core-cycles`, bursts 1 to 128, 5 runs each, `--record-burst-stats`, ch8 data side by side |
| `rx_intr.c`, `tap_sender.py` | Rx interrupts from scratch on net_tap (`intr_conf.rxq`, `rx_intr_ctl_q`, enable, re-poll, `rte_epoll_wait`, disable); `--busy`, `--no-repoll`, `--gap-us` to widen the race; the sender writes timestamped frames into the tap |
| `power_probe.c` | every power API with its real return code here: cpufreq, uncore, PM QoS, power intrinsics, PMD power management (MONITOR/PAUSE/SCALE), `rte_pmu`; also reports which `drivers/power/` drivers are compiled in (none in this installation, so frequency/uncore fail even before the missing sysfs matters) |
| `power_and_noise.sh` | `dpdk-l3fwd` busy vs `dpdk-l3fwd-power --interrupt-only`, `--pmd-mgmt=pause/monitor/scale`, and testpmd with a busy loop on its CPU and in `--forward-mode=noisy` |
| `latency_hist.c` | paced generator lcore -> net_ring -> receiver lcore; log2 histogram (8 sub-buckets), percentiles from the intended and the actual send time (generator jitter; the page explains how real coordinated omission differs), `--work` cycles per packet |
| `loss_search.sh` | NDR (zero loss) and PDR (0.5% loss) binary searches with `latency_hist`, 5 trials per probe |
| `isolation_check.sh` | read-only: kernel isolation settings, interrupts per CPU, other threads' CPU time on the polling CPUs during the window, steal time |
| `pmp_profile.sh` | gdb sampling profiler ("poor man's profiler") on testpmd's forwarding thread: flat profile and folded stacks |
| `ch22_stats.h` | median/min/max of 5 runs, `cyc2ns()`, `keep()` sink |
| `solutions/mini_l2fwd_prefetch.c` | exercise 1: chapter 10's mini_l2fwd with header prefetch, `--prefetch 0/1` |

## Run

`run.sh` needs three things from your environment, and stops with a message
if one is missing:

- `PKG_CONFIG_PATH` so that `pkg-config libdpdk` finds DPDK 26.11 (static libs);
- `PATH` containing `dpdk-testpmd` (burst_sweep, power_and_noise, pmp_profile);
- `DPDK_SRC` pointing at the DPDK tree whose `build/examples/` holds
  `dpdk-l3fwd` and `dpdk-l3fwd-power` (power_and_noise.sh).

Set them yourself, or put them in a script and pass `ENV_SH=/path/to/env.sh`.

```sh
cd code
make                 # needs pkg-config libdpdk (DPDK 26.11)
sudo ENV_SH=/path/to/dpdk-env.sh ./run.sh 2>&1 | tee expected_output.txt    # about 9 minutes
```

Every DPDK run uses `--no-pci`, `--no-huge` (except one 128 MB hugepage
prefetch run), a unique `--file-prefix=ch22-*` and a timeout. `run.sh` creates
and removes the tap interfaces `ch22tap0/ch22tap1` and a busy loop on CPU 1.
The numbers come from a shared 4-vCPU KVM guest with software PMDs: they show
mechanisms and ratios, not physical-NIC performance.
