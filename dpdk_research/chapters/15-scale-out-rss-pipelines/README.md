# Chapter 15: Scaling Out Across Cores

Multi-queue, RSS and Toeplitz, run-to-completion vs pipeline, distributor and reorder.

Open `index.html` in a browser (works from `file://`). Widgets live in
`chapter15.js` (Toeplitz stepper, RSS/RETA editor, pipeline bottleneck,
reorder stepper and sandbox, comparison chart) and `distributor_widget.js`
(distributor flow-affinity animation).

## Code (`code/`)

| File | What it shows |
|---|---|
| `rss_lab.c` | `rte_softrss` vs the RSS verification vectors, symmetric 0x6d5a key vs SORT model, 10k-flow RETA histogram, `rte_thash_adjust_tuple`, RSS on `net_null0` (capabilities, `rss_algo_capa`, rejected configs, RETA update/query, poll-driven counters) |
| `rss_fanout.sh` + `flows.py` | real per-flow steering: veth `ch15va/ch15vb`, testpmd on `net_af_packet` `qpairs=2,fanout_mode=hash`, 40 flows and 1 flow |
| `rtc_multiqueue.c` | run-to-completion, one RX/TX queue per lcore; real flows on af_packet fanout, or `--null` load mode |
| `pipeline_rings.c` | RX -> 2 workers -> TX over rings, per-stage busy cycles and ring fill, `--slow-worker`, `--policy drop/wait`, `--compress` (32-bit `lib/ptr_compress` handles on 4-byte element rings) |
| `distributor_reorder.c` | `rte_reorder` script (early/late/ERANGE), distributor -> 2 workers -> reorder with affinity check, `--bench` mode |
| `compare.sh` | 5 runs per model, median/min/max Mpps |
| `ch15_common.h` | shared synthetic work `ch15_work()` and test-frame parser |
| `solutions/reta_rebalance.c` | exercise 1 |
| `solutions/adjust4.c` | exercise 2 |

## Run

```sh
source /tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh
cd code && make             # static build, -Wall -Wextra, no warnings
sudo ./run.sh               # ~90 s: everything, incl. the shipped samples and compare.sh
./run.sh 2>&1 | tee expected_output.txt   # refresh the captured output
```

Needs root (veth, AF_PACKET) and 4 CPUs. Every run uses `--no-pci --no-huge`,
a unique `--file-prefix=ch15-*` and `timeout -s INT`; the veth pair is deleted
by a trap. The shipped samples run from `$DPDK_SRC/build/examples`
(`dpdk-distributor -m 640`, once with `-l 0-3 -- -c` (RX and distributor on one
lcore; it does not exit on SIGINT, so `timeout -k` kills it) and once in its
default 5-lcore mode with `--lcores='(0-4)@(0-3)'`; `dpdk-packet_ordering`
with `-m 384`; `-m 256` fails, which is captured too).

Numbers come from a shared 4-vCPU VM with software PMDs (`net_null`); they show
the shape of each model, not NIC line rate. `net_null` per-queue counters follow
polling, not the RETA; only `net_af_packet` fanout steers real flows here.
