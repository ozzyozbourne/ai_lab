# Chapter 25: Event-Driven Scheduling (eventdev, adapters, event vectors, dispatcher)

Open `index.html` in a browser (works from `file://`, no network needed).

## What is here

| File | What it is |
|---|---|
| `index.html` | The chapter page. Generated: edit `page.tmpl.html`, then run `python3 build_page.py` (it copies code excerpts from `code/*.c` and real output from `code/expected_output.txt` into the page). |
| `ch25.js` | Chapter widgets: scheduler model (ATOMIC/ORDERED/PARALLEL + measured data), capability-driven code, credits bucket, forgotten-RELEASE stepper, event vectors, timer timeline. |
| `code/event_caps.c` | Every `RTE_EVENT_DEV_CAP_*` bit of event_sw and event_skeleton with its code consequence, adapter caps, runtime probes (profiles, preschedule, maintain). |
| `code/event_sw_atomic.c` | ATOMIC vs ORDERED vs PARALLEL on event_sw: flow x worker matrix, collisions, migrations, reordering; 5 runs each. |
| `code/event_pipeline.c` | Rx adapter -> 2 or 3 stages -> Tx adapter on net_pcap/net_null; explicit service mapping to service lcore 3, vector adapter and Rx-adapter vectors, drain + quiesce + stop-flush, mempool leak check. |
| `code/event_timer_demo.c` | Two timer adapters (one-shot, periodic) with 10 ms ticks, cancel, and the dispatcher library (dispatcher on port 0 / lcore 1; the main lcore injects CPU events through its own unlinked port 1). |
| `code/solutions/missing_release.c` | Exercise 2: implicit release vs explicit RELEASE vs a forgotten RELEASE (stall). |
| `code/mkpcap.py`, `code/verify_order.py` | Make the input pcap; check per-flow order of the output pcap. |
| `code/run.sh` | Builds and runs everything, plus `dpdk-test-eventdev` order_queue and perf_queue. |
| `code/expected_output.txt` | Real output captured on the course VM. |

## Run

```sh
source <your dpdk-env.sh>          # PKG_CONFIG_PATH and PATH for DPDK 26.11
cd code
make                               # -Wall -Wextra, static link
./run.sh 2>&1 | tee my_output.txt  # about 3 minutes
```

All runs use `--no-pci --no-huge -m 128..256`, unique `--file-prefix=ch25-*`,
virtual devices only (`event_sw0`, `event_skeleton0`, `net_null0`, `net_pcap0`)
and `timeout -s INT`. The trap removes runtime directories and generated pcaps.
No network interface is created or touched.

## Notes

- The software (service-based) Rx adapter's own event vectors (`--rx-vector`)
  deliver empty events on 26.11.0 (an indexing bug in `lib/eventdev/rte_event_eth_rx_adapter.c`,
  explained in section 10 of the page). The run shows it on purpose.
- `dpdk-test-eventdev` throughput depends heavily on how busy the shared VM is.
