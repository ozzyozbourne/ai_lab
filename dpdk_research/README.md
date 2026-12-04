# DPDK from Zero to Expert: Building Fast Packet Processing in User Space (DPDK 26.11)

A hands-on course in 30 chapters that takes you from "what is a packet, and why bypass the kernel?"
to multi-core pipelines, writing your own poll mode driver, running DPDK in production and building a
small IP router that cooperates with the Linux kernel.

Start here: open [`index.html`](index.html) in a browser. It is the visual table of contents, with a
reading-path diagram and a card for every chapter. All pages work offline from `file://`: no CDN, no
server, no build step.

## Who it is for

C programmers who know basic networking (Ethernet, IP, UDP/TCP, sockets) and Linux, but have never
used DPDK. You do not need a DPDK-capable NIC: every example runs on virtual devices.

**Prerequisites**

- C: pointers, structs, bit operations, `make`, reading compiler and linker errors.
- Networking: Ethernet frames, MAC addresses, IPv4/IPv6, UDP/TCP, checksums.
- Linux: the shell, processes and `/proc`, `ip link`, root access on a test machine or VM.
- A machine to run the code: x86-64 (or Arm64) Linux, 2+ cores (4 recommended), 4 GB RAM or more,
  root. The course was produced on a 4-core Xeon VM with 15 GB RAM and Linux 6.18.

## What each chapter contains

Every chapter lives in `chapters/NN-slug/`:

| Path | What |
|---|---|
| `index.html` | the chapter: objectives, explanations, inline SVG diagrams, interactive widgets (several with "predict, then step"), annotated code, real captured output, exercises tagged easy/medium/stretch, a 5-question check and a "Tools for this chapter" box |
| `README.md` | what is in the folder and how to run it |
| `code/*.c`, `code/Makefile` | the chapter's programs, built statically against DPDK with `pkg-config` |
| `code/run.sh` | builds and runs every example with bounded timeouts, unique `--file-prefix` values and a cleanup trap |
| `code/expected_output.txt` | real output of `run.sh` captured on the course VM (numbers will differ on your machine) |
| `code/solutions/` | exercise solutions |

The four level bands: chapters 1-4 beginner, 5-13 intermediate, 14-21 advanced, 22-30 expert. Each
chapter only builds on earlier ones. Chapters 4, 13 and 21 end with a band review; 13 and 21 also
carry a band project (a multi-core L2 forwarder, then an L3 forwarder with LPM, ACL and metering) that
the chapter 30 capstone reuses.

## Table of contents

| # | Chapter | Level | Builds on | In one line |
|---|---|---|---|---|
| 1 | [What Is a Packet, and Why Bypass the Kernel?](chapters/01-why-kernel-bypass/index.html) ([README](chapters/01-why-kernel-bypass/README.md)) | Beginner | - | Frame anatomy, the per-packet time budget at 10-400 GbE, where the kernel spends it, and DPDK's five tricks. |
| 2 | [Building DPDK and Your First Application (Build, Link, main() and Options)](chapters/02-build-and-first-app/index.html) ([README](chapters/02-build-and-first-app/README.md)) | Beginner | 1 | meson/ninja, linking with pkg-config (and the --whole-archive trap), main() anatomy, options after --, a first testpmd run. |
| 3 | [The EAL: Lcores, Launching Work, Threads, Logging and Time](chapters/03-eal-fundamentals/index.html) ([README](chapters/03-eal-fundamentals/README.md)) | Beginner | 2 | What rte_eal_init() does, lcores vs CPUs, remote launch, EAL and control threads, logging, TSC time and clean shutdown. |
| 4 | [Memory: Hugepages, Memzones, rte_malloc and IOVA](chapters/04-memory-hugepages/index.html) ([README](chapters/04-memory-hugepages/README.md)) | Beginner | 3 | TLB reach and hugepages, EAL memory options, rte_malloc, memzones, IOVA and NUMA, plus the startup-error catalogue. |
| 5 | [rte_ring: Lock-Free Queues Between Cores](chapters/05-rings/index.html) ([README](chapters/05-rings/README.md)) | Intermediate | 4 | The lock-free FIFO between cores: head/tail with 32-bit indexes, SP/SC, MP/MC, RTS, HTS, peek, zero-copy and SORING. |
| 6 | [rte_mempool and rte_stack: Fixed-Size Allocation at Line Rate](chapters/06-mempools/index.html) ([README](chapters/06-mempools/README.md)) | Intermediate | 5 | Object pools and their per-lcore caches, sizing and stranded objects, handlers (incl. your own) and rte_stack's ABA fix. |
| 7 | [rte_mbuf: The Packet Buffer](chapters/07-mbufs/index.html) ([README](chapters/07-mbufs/README.md)) | Intermediate | 6 | The two-cache-line packet buffer: headroom, chains, refcnt and clones, external buffers, ol_flags and dynamic fields. |
| 8 | [Your First Port: ethdev Lifecycle and the Burst API](chapters/08-ethdev-first-port/index.html) ([README](chapters/08-ethdev-first-port/README.md)) | Intermediate | 7 | Discover a port, walk configure/queue setup/start/stop/close, and move packets with rx_burst and tx_burst correctly. |
| 9 | [Testing Without Hardware: Buses, devargs, Virtual PMDs and testpmd](chapters/09-virtual-devices-testpmd/index.html) ([README](chapters/09-virtual-devices-testpmd/README.md)) | Intermediate | 8 | Buses, devargs and kvargs, the software PMDs (null, ring, pcap, tap, af_packet, af_xdp) and testpmd as lab bench. |
| 10 | [Parsing and Building Packets: lib/net, Checksums and l2fwd](chapters/10-packet-headers-l2fwd/index.html) ([README](chapters/10-packet-headers-l2fwd/README.md)) | Intermediate | 9 | Safe header parsing and building with lib/net, byte order, the Internet checksum, packet types and the l2fwd sample. |
| 11 | [EAL Services in One Evolving App: Timers, Service Cores, Alarms, Keepalive, a Control Shell and App Options](chapters/11-eal-services-timers/index.html) ([README](chapters/11-eal-services-timers/README.md)) | Intermediate | 3, 8, 10 | One app grows step by step: rte_timer, a service core, keepalive, a cmdline shell, rte_argparse and rte_cfgfile. |
| 12 | [Port Control, Statistics, Events, Live Reconfiguration and Composite PMDs](chapters/12-port-control-stats-events/index.html) ([README](chapters/12-port-control-stats-events/README.md)) | Intermediate | 8, 9, 10, 11 | MAC, MTU, promiscuous mode, the 26.11 stats model, events and callbacks, hotplug, live reconfig, bonding and failsafe. |
| 13 | [Observability and Debugging: Telemetry, Metrics, Tracing, Logs, gdb and Post-Mortem Analysis](chapters/13-observability-debugging/index.html) ([README](chapters/13-observability-debugging/README.md)) | Intermediate | 3, 7, 8, 9, 11, 12 | Telemetry, metrics, rte_trace, fast-path logging, gdb, ASan and core dumps, five debug labs and the band 2 project. |
| 14 | [Concurrency: Atomics, Memory Ordering, Locks and RCU](chapters/14-concurrency-atomics-rcu/index.html) ([README](chapters/14-concurrency-atomics-rcu/README.md)) | Advanced | 5, 6, 11, 12 | C11 atomics and memory ordering on x86 and Arm, the DPDK lock zoo, the 128-bit CAS, RCU QSBR and per-lcore data. |
| 15 | [Scaling Out Across Cores: Multi-Queue, RSS and Toeplitz, Run-to-Completion vs Pipeline, Distributor and Reorder](chapters/15-scale-out-rss-pipelines/index.html) ([README](chapters/15-scale-out-rss-pipelines/README.md)) | Advanced | 5, 6, 7, 9, 12, 14 | Multi-queue and RSS with Toeplitz, the RETA, run-to-completion vs ring pipelines, distributor and reorder. |
| 16 | [Multi-Process DPDK and Packet Capture: Primary/Secondary, IPC, dumpcap, pcapng and proc-info](chapters/16-multi-process-capture/index.html) ([README](chapters/16-multi-process-capture/README.md)) | Advanced | 4, 5, 6, 7, 12, 13, 14 | Primary/secondary processes, rte_mp IPC, then capture with pdump, pcapng and dpdk-dumpcap, and dpdk-proc-info. |
| 17 | [Exact-Match Lookup: rte_hash, EFD and Member](chapters/17-hash-exact-match/index.html) ([README](chapters/17-hash-exact-match/README.md)) | Advanced | 7, 10, 14 | Flow-key design, the rte_hash cuckoo table with bulk lookups and RCU-safe deletes, fbk hash, EFD and member. |
| 18 | [Routing and Classification: LPM, RIB, FIB, ACL and l3fwd](chapters/18-lpm-fib-acl/index.html) ([README](chapters/18-lpm-fib-acl/README.md)) | Advanced | 14, 15, 17 | Longest-prefix match with DIR-24-8, RIB/FIB, RCU-safe route updates, multi-field ACLs and l3fwd in four modes. |
| 19 | [Offloads, Timestamps and Packet Transforms: Checksums, TSO, PTP, GSO, GRO and IP Fragmentation](chapters/19-offloads-gso-gro-frag/index.html) ([README](chapters/19-offloads-gso-gro-frag/README.md)) | Advanced | 10, 12 | The offload capability model, checksum and TSO requests, timestamps and PTP, and GSO, GRO and IP fragmentation. |
| 20 | [rte_flow: Classifying and Steering Traffic in Hardware (and the E-Switch Model)](chapters/20-rte-flow-steering/index.html) ([README](chapters/20-rte-flow-steering/README.md)) | Advanced | 12, 15, 19 | rte_flow patterns and actions, validation errors, groups, MARK, RSS actions, template/async API and representors. |
| 21 | [QoS: Metering, Policing, Hierarchical Scheduling and Their Hardware Offloads](chapters/21-qos-meter-sched/index.html) ([README](chapters/21-qos-meter-sched/README.md)) | Advanced | 10, 18, 20 | Token buckets, srTCM/trTCM meters, the rte_sched hierarchy, RED/WRED/PIE, rte_mtr/rte_tm, and the band 3 project. |
| 22 | [Performance Engineering: Cycles, Caches, Batching, SIMD, NUMA and Power](chapters/22-performance-engineering/index.html) ([README](chapters/22-performance-engineering/README.md)) | Expert | 8, 14, 15 | Measure first: cycle budgets, batching, cache-line layout, prefetch, SIMD, NUMA, isolation, Rx interrupts and power. |
| 23 | [Inside a Poll Mode Driver: Descriptor Rings, Vector Paths, eth_dev_ops, Buses, VFIO and Writing Your Own vdev PMD](chapters/23-inside-a-pmd/index.html) ([README](chapters/23-inside-a-pmd/README.md)) | Expert | 8, 9, 12, 22 | Descriptor rings, doorbell ordering, vector Rx paths, eth_dev_ops, buses and VFIO, and a vdev PMD written from scratch. |
| 24 | [Virtio, vhost-user and memif: Networking Between VMs, Containers and Processes](chapters/24-virtio-vhost-memif/index.html) ([README](chapters/24-virtio-vhost-memif/README.md)) | Expert | 9, 12, 13, 16, 23 | Split and packed virtqueues, virtio_user, the vhost-user protocol and librte_vhost, and memif between processes. |
| 25 | [Event-Driven Scheduling: eventdev, Adapters, Event Vectors and the Dispatcher](chapters/25-eventdev-pipelines/index.html) ([README](chapters/25-eventdev-pipelines/README.md)) | Expert | 11, 14, 15 | Dynamic load balancing with flow ordering: eventdev, schedule types, event_sw, Rx/Tx/timer adapters and the dispatcher. |
| 26 | [Lookaside Crypto: cryptodev, rte_security and IPsec](chapters/26-cryptodev-ipsec/index.html) ([README](chapters/26-cryptodev-ipsec/README.md)) | Expert | 7, 11, 18, 19, 25 | The lookaside pattern: cryptodev sessions and ops, AEAD, the scheduler, rte_security, lib/ipsec and the crypto adapter. |
| 27 | [Other Lookaside Accelerators: compressdev, dmadev and the DMA Adapter, bbdev, mldev/gpudev/regexdev and rawdev](chapters/27-other-accelerators/index.html) ([README](chapters/27-other-accelerators/README.md)) | Expert | 7, 11, 25, 26 | The same pattern for compressdev, dmadev and the DMA adapter, bbdev, the driverless gpu/ml/regex classes and rawdev. |
| 28 | [Programmable Data Planes: graph/node, BPF and the SWX Pipeline](chapters/28-graph-bpf-swx/index.html) ([README](chapters/28-graph-bpf-swx/README.md)) | Expert | 14, 15, 18, 19 | Programmable data planes: graph and its inbuilt nodes, eBPF with verifier and JIT, and the P4-like SWX pipeline. |
| 29 | [Running DPDK in Production: System Setup, Containers, Hardening, Testing, Releases and Contributing](chapters/29-production-operations/index.html) ([README](chapters/29-production-operations/README.md)) | Expert | 4, 10, 12, 13, 16, 22, 23 | Host setup, non-root and containers, hardening and fuzzing, CI with golden pcaps, a runbook, releases and contributing. |
| 30 | [Capstone: A Tiny IP Router That Lives Next to the Kernel](chapters/30-capstone-ip-router/index.html) ([README](chapters/30-capstone-ip-router/README.md)) | Expert | 10, 11, 12, 13, 15, 16, 17, 18, 19, 21, 22, 24 | Build, in five tested stages, a small IPv4 router that hands everything it does not route to the Linux kernel. |

Suggested tracks after the common core (chapters 1-13):

- **Fast forwarding:** 14, 15, 22, 23.
- **Routing and classification:** 14, 15, 17, 18, 19, 20, 21.
- **Virtual networking:** 16, 22, 23, 24.
- **Accelerators:** 14, 15, 25, 26, 27.
- **Operations:** 16, 22, 23, 29.
- **Capstone:** 30, after the core and the routing track.

## Building DPDK

The course targets **DPDK 26.11.0** (LTS). Shared helpers are in [`common/`](common/):

| File | What it does |
|---|---|
| [`common/build_dpdk.sh`](common/build_dpdk.sh) | installs build dependencies (apt), clones tag `v26.11`, builds with meson/ninja including all examples, installs to a prefix |
| [`common/env.sh.example`](common/env.sh.example) | template for `common/env.sh`: sets `DPDK_SRC`, `DPDK_PREFIX`, `PKG_CONFIG_PATH`, `PATH` and `E` (the prebuilt examples dir) |
| [`common/setup_hugepages.sh`](common/setup_hugepages.sh) | reserves and mounts 2 MB or 1 GB hugepages; `--status`, `--clear` |
| [`common/Makefile.inc`](common/Makefile.inc) | shared Makefile rules (static pkg-config link) |

```sh
cd common
./build_dpdk.sh --prefix $HOME/dpdk-install --src $HOME/dpdk   # 5-30 minutes
cp env.sh.example env.sh        # check DPDK_SRC and DPDK_PREFIX
source env.sh
pkg-config --modversion libdpdk # 26.11.0
sudo ./setup_hugepages.sh 512 2M   # optional: only a few chapters need hugepages
```

Build your own program the way every chapter does:

```sh
gcc app.c -o app $(pkg-config --cflags libdpdk) $(pkg-config --libs --static libdpdk)
```

Optional libraries that enable more drivers (installed by `build_dpdk.sh`): libpcap (`net_pcap`,
`dpdk-dumpcap`), libbpf/libxdp (`net_af_xdp`), OpenSSL (`crypto_openssl`), zlib (`compress_zlib`),
libelf (BPF loader), libnuma, jansson, libarchive.

## Running the examples

One chapter:

```sh
sudo ENV_SH=$PWD/common/env.sh chapters/05-rings/code/run.sh
```

All chapters, in order, with a PASS/FAIL line per chapter and one log file per chapter:

```sh
sudo ./run_all.sh                    # all 30 chapters (about 40-50 minutes, two chapters take ~9 min each)
sudo ./run_all.sh --quick            # skip the long optional sweeps (ch09 ladder, ch24 matrix)
sudo ./run_all.sh --only 5,7,10-12   # a selection
sudo ./run_all.sh --from 20 --stop   # 20..30, stop at the first failure
./run_all.sh --list                  # list the chapters
```

`run_all.sh` finds the environment script in this order: `--env FILE`, `$ENV_SH`, `$DPDK_ENV`,
`common/env.sh`, and exports it as both `ENV_SH` and `DPDK_ENV` (the names the chapter scripts read).
A chapter passes when its `run.sh` exits 0 within the time limit (`--timeout`, default 1200 s).
Some programs deliberately show failures (wrong API order, `-ENOTSUP`, a sloppy shutdown printing
FAIL): those are lessons, and the chapter still passes as long as `run.sh` completes.

Compare a chapter's output with its `code/expected_output.txt`. Timing numbers will differ; the shape
(which calls succeed, which errors appear, which ratio is larger) should match.

## Environment notes: no real NIC needed

All examples use virtual or software devices:

- **Ethernet:** `net_null` (infinite source/sink), `net_ring` (ports joined by rings), `net_pcap` (pcap files in
  and out), `net_tap` (a kernel interface backed by DPDK), `net_af_packet` and `net_af_xdp` on veth pairs the
  scripts create, `net_vhost` + `virtio_user` (two processes on one machine), `net_memif`, `net_bonding`,
  `net_failsafe`, and `net_toy`, the PMD you write in chapter 23.
- **Other classes:** `crypto_null`, `crypto_openssl`, `crypto_scheduler`, `event_sw`, `event_skeleton`,
  `dma_skeleton`, `baseband_null`, `compress_zlib`, `ml_null`, `raw_skeleton`.
- **Traffic:** no tcpdump, ping or scapy is assumed. The chapters use small Python raw-socket and pcap
  writers (run with `python3 -I`) and testpmd's generators.
- **Isolation:** every run passes `--no-pci`, a unique `--file-prefix=chNN-*` and (mostly) `--no-huge -m 256`
  or less, runs under `timeout -s INT`, and removes its own taps, veths (`chNNa/chNNb`), namespaces,
  sockets and `/run/dpdk/<prefix>` directories. Hugepages are used only where the topic needs them
  (memory, multi-process, capture), with `-m 64..128`.
- **Safety:** nothing binds or attaches to your real NIC. If you experiment, never bind the interface that
  carries your SSH session, and never point `af_packet`/`af_xdp` at it; create a veth pair instead.
- **Prebuilt samples** are not on `PATH`: they are called as `$DPDK_SRC/build/examples/dpdk-<name>`.
  `dpdk-testpmd`, `dpdk-dumpcap`, `dpdk-proc-info` and the usertools are in `$DPDK_PREFIX/bin`.
- **testpmd** always gets `--total-num-mbufs=4096..16384`: its default pool does not fit in
  `--no-huge -m 256`.

## Known limitations

- **Software PMDs, shared VM.** Every number was measured on a 4-core VM shared with other jobs, with
  software devices. Numbers are medians of 5+ runs with min/max and are meant for ratios and shapes, not
  as NIC benchmarks. Hardware-only behaviour (real RSS on a NIC, descriptor write-back, hardware
  timestamps, rte_flow on a real e-switch, inline crypto) is explained and, where possible, modelled in
  software; the limits are stated where they apply.
- **Unsupported features are shown as errors.** On this setup: `rte_flow` create/isolate fail on `net_tap`
  (rules are validated, and a software matcher applies them); tap has no RETA; `net_af_packet` fanout is
  used for real multi-queue steering (kernel hash, not Toeplitz); no cpufreq, WAITPKG, PMU or `perf`;
  no mldev/gpudev/regexdev hardware drivers; OpenSSL 3.0 limits the asymmetric crypto algorithms.
- **Missing tools on the lab VM:** no systemd as PID 1 and no Docker daemon (units are linted with
  `systemd-analyze verify`, containers are shown with `unshare`); no clang sanitizer/libFuzzer runtimes
  (gcc `-fsanitize=address,undefined` is used); no `ptp4l`, `pahole` or babeltrace (gdb `ptype /o` and a
  tiny CTF reader are used instead). `af_xdp` on veth prints benign libxdp warnings.
- **Not built:** DPDK's unit tests (`dpdk-test`), `test-security-perf`, `fips_validation`; a few tools
  (`dpdk-test-fib`, `dpdk-test-acl`, `dpdk-test-sad`, `dpdk-validate-bpf`) are built from source by the
  chapters that use them.
- **Root required** for tap, veth, af_xdp, netns and hugepages.
- **Long chapters:** ch09 (throughput ladder) and ch22 (performance measurements) take about 9 minutes
  each, ch24 about 5 and ch25 about 3; `run_all.sh --quick` skips the optional sweeps where a chapter
  offers a switch.
- **Version-specific.** API details follow DPDK 26.11 (for example: removed `rte_atomic32`/`rte_smp_*mb`,
  `__rte_packed_begin/end`, `struct rte_ipv6_addr`, no per-queue arrays in `rte_eth_stats`, removed legacy
  pipeline API). Older releases differ; the chapters point out the changes they rely on.

## Repository layout

```
index.html            course home page (table of contents)
README.md             this file
run_all.sh            run every chapter's code/run.sh
assets/               shared course.css / course.js (see assets/README.md, assets/demo.html)
common/               build_dpdk.sh, env.sh.example, setup_hugepages.sh, Makefile.inc
chapters/NN-slug/     the 30 chapters
_template/            chapter page template
research/, PLAN.md    background research and the course plan
```
