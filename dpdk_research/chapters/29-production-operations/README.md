# Chapter 29: Running DPDK in Production

Open `index.html` in a browser (works from `file://`, no network needed).

`index.html` is generated: edit `page.tmpl.html` (prose) or `ch29.js` (widgets), then run
`python3 -I build_page.py`, which pastes in source files, snippets and sections of
`code/expected_output.txt`.

## What is here

| Path | What it is |
|---|---|
| `index.html`, `ch29.js` | The chapter: host prep, devices, non-root, systemd, containers, clouds, threat model, fuzzing, CI, golden signals, restart budget, releases/ABI, contributing, deployments, atlas. Widgets: kernel command-line builder, permission-path explorer, fuzzing-loop animation, leak stepper, restart-budget chart, LTS timeline, sample-app atlas |
| `code/hello_dpdk.c` | Times `rte_eal_init()` and port set-up, prints version, runtime dir, IOVA mode |
| `code/l3_lite.c` | Forwarder over `net_pcap`: validate, TTL--, checksum (`-DBUG=1` forgets the checksum) |
| `code/mon_app.c` | Forwarder with a seeded mbuf leak and `rte_lcore_register_usage_cb()` |
| `code/fuzz_parse.c`, `fuzz_parse.h` | Bounds-checked parser (`rte_pktmbuf_read`), `LLVMFuzzerTestOneInput` with multi-segment fake mbufs, `-DBUG=1` naive variant |
| `code/replay_main.c` | Corpus replay + mutation driver with path coverage and crash saving (gcc ASan/UBSan) |
| `code/golden_pcap_test.sh`, `pcap_summary.py`, `golden/` | Golden-pcap CI test (`UPDATE_GOLDEN=1`, `BUG=1`) |
| `code/nonroot.sh`, `perms.sh` | Running as uid 29029 (5 cases); telemetry socket access for a monitoring group |
| `code/dpdk-app.service`, `prestart.sh`, `telemetry_share.sh`, `service_lint.sh` | systemd unit, crash-safe pre-start cleanup, post-start telemetry-socket sharing, offline lint + SIGKILL test |
| `code/container_unshare.sh`, `text/Dockerfile`, `text/pod.yaml` | Container-style isolation with `unshare`; reference container files (not run) |
| `code/rates.py`, `rates_demo.sh`, `alerts.yaml` | Telemetry counters to rates + runbook rules; exporter scrape; Prometheus rules |
| `code/restart_budget.sh` | Init and port set-up time vs memory mode and `-m`, plus strace of the TSC sleep |
| `code/abi_inspect.sh`, `abi_markers.c` | sonames, `pmds-27.0`, symbol versions, `__rte_experimental`/`__rte_internal` |
| `code/sysprep.sh`, `vm_probe.sh` | Read-only host and VM reports with a recommended kernel command line |
| `code/atlas.py`, `atlas.json` | Every example, app and usertool: built? run by which chapter? runnable here? |
| `code/text/ci.yml` | Example CI pipeline (text) |
| `code/solutions/` | Exercises 1-4 |
| `code/expected_output.txt` | Real output of `run.sh` on the course VM |

## How to run

```bash
source /tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh
cd code
make            # static builds (pkg-config --static), fuzz drivers with -fsanitize=address,undefined
sudo ./run.sh   # runs everything (about 30 s) and cleans up
```

Needs root (setpriv, unshare, private mounts). Every DPDK run uses `--no-pci`, a `--file-prefix=ch29-*`
(or `--in-memory`), at most `-m 64` of hugepages and `timeout`. Nothing binds or touches eth0. Requires
`python3`, `strace`, `setpriv`/`unshare` (util-linux) and, for the lint step, `systemd-analyze`.

## Findings worth knowing (all captured in `expected_output.txt`)

- For root, the EAL ignores `XDG_RUNTIME_DIR`; `RUNTIME_DIRECTORY` (systemd `RuntimeDirectory=`) wins.
- `--in-memory` still creates the telemetry socket in the runtime directory.
- About 100 ms of every start here is one `nanosleep` for TSC calibration (`get_tsc_freq()` in
  `lib/eal/linux/eal_timer.c`), because the VM's CPUID gives no TSC frequency.
- `--legacy-mem` maps every free hugepage on the host at start-up (~420 ms here); not run by `run.sh`.
- The naive parser crashes on a valid 2-segment UDP seed before any mutation.
- The 26.11 `usertools/telemetry-endpoints/counters.py` emits `rx_packets` twice.
- `make libfuzzer` fails here: clang's fuzzer/sanitizer runtimes are not installed (gcc + `replay_main.c` instead).
