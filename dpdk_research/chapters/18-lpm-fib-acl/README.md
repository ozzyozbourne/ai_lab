# Chapter 18: Routing and Classification: LPM, RIB, FIB, ACL and l3fwd

Open `index.html` in a browser (it works from `file://`). The chapter covers:

- longest-prefix match and DIR-24-8 (tbl24, tbl8 groups, prefix expansion, deletes)
- the `rte_lpm` and `rte_lpm6` APIs (in 26.11, IPv6 addresses are `struct rte_ipv6_addr`)
- the RIB/FIB split (`rte_rib`, and `rte_fib` DIR24_8 with 1/2/4/8-byte next hops)
- RCU-safe route updates (`rte_lpm_rcu_qsbr_add`, `rte_fib_rcu_qsbr_add`), shown against a measured race
- `rte_acl` fields, rules, categories and classify algorithms
- the `l3fwd` sample in lpm, fib, acl and em modes on `net_pcap` ports
- `dpdk-test-fib` and `dpdk-test-acl`, built from source

Widgets (in `chapter18.js`):

- **DIR-24-8 stepper** (predict, then step): an exact model of 10.0.0.0/8 with 4 tbl8 groups.
- **DIR-24-8 painter**: toggle routes on and off, then look up addresses.
- **RIB tree and FIB arrays**: an animation of the two staying in sync.
- **ACL trie walk**: packets move through the trie in SIMD lanes; you choose the lane count.

## Code (`code/`)

| Program | What it shows |
|---|---|
| `dir24_visual.c` | An x-ray of `struct rte_lpm`. It shows which tbl24/tbl8 entries each add and delete writes, walks each lookup read by read, and reaches `-ENOSPC` with 4 groups. |
| `lpm_fib.c` | 1000 routes in LPM, FIB and RIB give identical answers for 1M lookups. It also reports memory per table type, walks the FIB's RIB with `get_nxt`, shows the tbl8 and next-hop limits, runs an LPM6 demo and times lookups (pass `perf` for the timings only). |
| `acl_5tuple.c` | 5-tuple field definitions and 8 rules in 2 categories. Shows three pitfalls: the category count, rules added after build, and byte order. Then builds 2000 random rules, triggers `-ERANGE`, and times every classify algorithm. |
| `route_update_rcu.c` | A writer churns /25 routes while a reader checks every answer. Modes `none`, `none-real`, `dq` and `sync` (LPM) and `fib-dq` (FIB with `rte_fib_rcu_qsbr_add`): wrong next hops appear without RCU and never with it. |
| `solutions/routes100k.c` | Exercise 1: 100k routes, LPM vs FIB |
| `solutions/dns_acl.c` | Exercise 2: drop UDP to port 53, except from 10/8 |
| `solutions/mkpcap_em.py` | Exercise 3: a pcap whose packets hit l3fwd's `em_default_v4.cfg` |
| `solutions/rib_walk.c` | Exercise 4: `rte_rib_get_nxt` (ALL and COVER), the `lookup_parent` chain and per-node extension metrics, first on a stand-alone RIB, then on the RIB inside a DIR24_8 FIB (`rte_fib_get_rib`) |
| `gen_pcap.py`, `pcap_summary.py`, `gen_acl_input.py`, `acl_rules_v4/6.txt` | Input generators, a summariser for the output pcaps, and the l3fwd ACL rule files |

The Makefile also compiles `dpdk-test-fib` and `dpdk-test-acl` from
`$DPDK_SRC/app/test-{fib,acl}/main.c`, because this DPDK build does not ship them.

## Run

```sh
source /tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh
cd code && ./run.sh 2>&1 | tee my_output.txt     # builds and runs everything in about 40 s
```

Every run uses `--no-pci --no-huge`, a unique `--file-prefix=ch18-*` and `timeout`.
Memory is limited to `-m 256` or less. The one exception is l3fwd in em mode, which needs `-m 1024` for its 4M-entry hash.
Only `net_pcap` vdevs are used, and no network interfaces are created.

`expected_output.txt` is the real output captured on the course VM.
Cycle counts and the race counts in `route_update_rcu` vary from run to run on this shared machine.
