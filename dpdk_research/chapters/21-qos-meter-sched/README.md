# Chapter 21: QoS: Metering, Policing, Hierarchical Scheduling and Their Hardware Offloads

Open `index.html` in a browser (works from `file://`, no network needed).
`ch21.js` holds the widgets: a live token-bucket animation (srTCM/trTCM,
sliders for CIR/CBS/EBS or PBS/PIR/load/packet size), an srTCM stepper with
predict-then-step built on the real `meter_demo` numbers, the colour-share
chart, a simplified `rte_sched` model (strict priority, WRR, credits), and an
interactive RED curve with the EWMA trace. The chapter ends band 3 with a
review quiz (ch14 to ch21) and the band 3 project.

## Code (`code/`)

| File | What it shows |
|---|---|
| `meter_demo.c` | srTCM, trTCM (RFC 2698) and RFC 4115 on a synthetic TSC clock: packet-by-packet bucket levels, per-100 ms colour counts, steady-state shares at 0.5x to 3x CIR, colour-aware mode, cycles per check (median of 5) |
| `policer.c` | per-flow trTCM + policy table (green pass, yellow re-mark DSCP to at least AF12, red drop) on a pcap replayed by net_pcap, metered with the Rx timestamp dynfield (`RTE_ETH_RX_OFFLOAD_TIMESTAMP`) |
| `gen_traffic.py`, `pcap_dscp.py` | write the 4-flow trace (ns pcap); count DSCP per source and check IPv4 checksums of the output |
| `sched_mini.c` | `rte_sched` port/subport/4 pipes/13 TCs: unpaced (rates ignored), paced at 1 MB/s, TC0 capped with BE WRR 1:2:4:8; subport and queue statistics |
| `red_curve.c` | measured RED drop curve vs theory, EWMA trace for wq_log2 9 and 2, PIE on a simulated overloaded queue (with the 26.11 behaviour explained in the chapter) |
| `qos_caps.c` | `rte_mtr` and `rte_tm` capability/profile/object calls on net_null and net_tap (all `-ENOSYS`), and the `rte_strerror()` buffer pitfall |
| `qm_inject.py` | paced raw-socket sender/receiver for the prebuilt `dpdk-qos_meter` on `ch21tap0/1` |
| `ch21_port.h` | port setup helper (1 Rx + 1 Tx queue, requested Rx offloads) |
| `solutions/policer_aware.c` | exercise 1: colour-aware policer (input colour from DSCP) |
| `solutions/sched_pipe0x2.c` | exercise 2: pipe 0 at double rate (a pipe rate is a cap, not a weight) |
| `solutions/wred_colors.c` | exercise 3: WRED curves per colour (qos_sched `profile_red.cfg` thresholds) |
| `band3_project/` | the band 3 project: README (spec), `gen_band3.py` (traffic + expected counts), `check_band3.py` (PASS/FAIL), `run.sh` (acceptance and `perf` mode), `solution/l3fwd_qos.c` (ACL + LPM with RCU route churn + rte_hash flows + srTCM) |

## Run

```sh
source <course env script>        # sets PKG_CONFIG_PATH, DPDK_SRC, PATH
cd code && ./run.sh               # builds and runs everything (about 1 minute); binaries are removed on exit
KEEP_BIN=1 ./run.sh               # same, but keep the built programs
./run.sh 2>&1 | tee expected_output.txt   # refresh the captured output
cd band3_project && make mine && BIN=./my_l3fwd_qos ./run.sh   # test your own forwarder
```

Every run uses `--no-pci --no-huge -m <=256`, a unique `--file-prefix=ch21-*`
and `timeout`. net_tap creates `ch21tap0..3`; the trap in `run.sh` deletes
leftover interfaces and `/var/run/dpdk/ch21-*`. The prebuilt samples are run
from `$DPDK_SRC/build/examples` (`dpdk-qos_meter`, `dpdk-qos_sched`).

## Limits on this VM

- No PMD here implements `rte_mtr` or `rte_tm`; the chapter shows the real
  `-ENOSYS` results and the software fallback.
- `dpdk-qos_meter` refuses net_ring ports (it hard-codes Rx checksum
  offloads), so it runs on two net_tap ports.
- `dpdk-qos_sched` needs `--msz 16384` in 256 MB; on net_null traffic every
  packet maps to pipe 0, so it sends about 3450 packets/s.
- Throughput numbers (meter cycles, band 3 perf) are from a shared VM: medians
  of 5 runs with min and max, not NIC benchmarks.
