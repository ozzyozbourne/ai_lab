# Chapter 30: Capstone, a tiny IP router that lives next to the kernel

Open `index.html` in a browser (it uses `../../assets/course.css` and
`course.js`, plus the chapter-local `ch30.css` and `ch30.js`).

The page is generated: `page.tmpl.html` holds the prose, and
`python3 build_page.py` pulls code excerpts from `code/` and terminal output
from `code/expected_output.txt` into `index.html`. Edit the template, not
`index.html`.

## Code (`code/`)

| File | Stage | What it is |
|---|---|---|
| `responder.c` | 1 | ch10 ARP/ICMP/UDP responder on a tap port (recap) |
| `responder_plus.c` | 2 | ARP cache in rte_hash with rte_timer aging, gratuitous ARP, TX checksum offload with software fallback, fragment policy (drop or reassemble) |
| `router.c` | 3 | two-port IPv4 router: LPM, TTL and RFC 1624 checksum, MAC rewrite, ICMP errors, parked packets for unresolved neighbours, tap exception path, netlink route sync under RCU QSBR (with resync after an ENOBUFS overrun), per-class CoPP with rte_meter, telemetry, shell, pdump |
| `router_mq.c` | 4 | the same router with 2 queues per port (af_packet fanout) and 2 data lcores |
| `cap.h` | all | shared helpers (port init, RFC 1624, checksum offload) |
| `topo.sh` | 3-5 | namespaces `ch30nsr`, `ch30ns1`, `ch30ns2`, veths `ch30a..d`, tc drop on the wires |
| `ops_and_load.sh` | 5 | dpdk-dumpcap, telemetry, memif + testpmd load test (5 runs) |
| `solutions/` | ex | patches for exercises 1 and 2 (`make solutions`), VLAN frame sender |
| `*.py` | | small test tools (no tcpdump/ping/ethtool on the lab VM) |

## Run

Needs root, DPDK 26.11 installed with pkg-config, Python 3.

```sh
cd code
export ENV_SH=/path/to/dpdk-env.sh  # sets PATH/PKG_CONFIG_PATH for the DPDK install; run.sh sources it
make                                # static build, no warnings
./run.sh                            # all stages + acceptance tests, about 105 seconds on the lab VM
./run.sh 3 4                        # only some stages: 1 2 3 copp 4 5 ex
```

`expected_output.txt` is the real output of `./run.sh` on the lab VM
(4 vCPUs, software PMDs only). Every test prints `[PASS]` or `[FAIL]`;
measured numbers are medians of 5 runs with min and max. Everything uses
virtual devices, `--no-pci` and unique `--file-prefix` values, and the
script's trap removes the namespaces, veths and hugepage files it created.
The host network namespace and `eth0` are never touched.
