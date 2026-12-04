# Chapter 16: Multi-Process DPDK and Packet Capture

Primary and secondary processes, the `/run/dpdk/<prefix>/` runtime directory, `rte_mp` IPC,
`dpdk-dumpcap` through `lib/pdump`, the pcapng format and `dpdk-proc-info`.

Open `index.html` in a browser (it works from `file://`). The widgets are in `chapter16.js`:

- an address-space stepper
- an IPC scenario stepper (sync, timeout, broadcast, async)
- a pdump capture animation
- a capture-cost explorer that uses the measured data

## Code (`code/`)

| File | What it shows |
|---|---|
| `mp_ipc.c` | A memzone shared between processes, with its address compared in each. Function and `malloc()` pointers are not shared. Also shows sync requests, a request to an unregistered action (timeout) and a primary broadcast. The `lockbug` option makes the primary drop its own config lock. |
| `mp_pipeline.c` | The primary produces into a ring and a pool that a secondary looks up, with seq-gap checks and primary-alive polling. The `leak` option shows mbufs leaked when a consumer dies. |
| `pcapng_write.c` | Uses `rte_pcapng` directly: SHB, IDB, EPBs carrying options, and an ISB. Also times `rte_pcapng_copy`. |
| `pcapng_dump.py`, `mkpcap.py` | `pcapng_dump.py` is a block and option parser. `mkpcap.py` writes test traffic with source ports 1000-1007. |
| `capture_cost.sh` | Measures testpmd forwarding rate with and without dumpcap, for each filter and snaplen (5 runs each). `capture_cost.csv` is the snapshot the HTML page uses; `run.sh` writes new results to `capture_cost.latest.csv` (git-ignored) so the snapshot is never overwritten. |
| `mp_errors.sh` | Error cases: no primary, a `--no-huge` primary, an `--in-memory` primary, overlapping `-l`, the lock bug, and two primaries. |
| `solutions/restart_check.sh` | Exercise 1. |
| `solutions/mp_ipc_async.c` | Exercise 2. |

## Run

```sh
source /tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh
cd code && make                 # -Wall, no warnings
sudo ./run.sh                   # all sections 1-11, including capture_cost.sh (several minutes)
./run.sh 2>&1 | tee expected_output.txt   # refresh the captured output
```

The scripts need root, 2 MB hugepages (each primary uses `-m 64`) and 4 CPUs. Every process runs
under `timeout` with `--no-pci` and a unique `--file-prefix=ch16-*`. No NIC, veth or tap is used:
traffic comes from `net_null` or `net_pcap`.

Traps remove `/run/dpdk/ch16-*` and `/dev/hugepages/ch16-*map_*`, because the 32 map files stay
behind even after a clean exit.

The numbers come from a shared 4-vCPU VM, so treat them as relative costs, not NIC line rate.
Rates and timings (capture cost, `rte_pcapng_copy` ns/packet) vary noticeably from run to run
there; `expected_output.txt` is the run the page was built from.
