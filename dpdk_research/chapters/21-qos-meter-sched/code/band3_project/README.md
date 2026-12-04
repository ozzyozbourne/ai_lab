# Band 3 project: an L3 forwarder with an ACL drop list and per-flow meters

Chapter 21 closes band 3 (chapters 14 to 21). This project uses most of it.

## Specification

Build `l3fwd_qos`, a DPDK application that:

1. **Ports and lcores.** Runs with `-l 0-1` and two `net_pcap` ports:
   port 0 reads `in.pcap` and writes `out0.pcap`, port 1 reads `empty.pcap`
   and writes `out1.pcap`. Lcore 1 runs the whole data path; the main lcore
   is the control plane. Use `--file-prefix=ch21-b3 --no-pci --no-huge -m 256`.
2. **Pipeline per packet**, in this order; the first stage that rejects a
   packet decides its bucket:
   * not IPv4 (or too short) -> `not_ipv4`
   * TTL <= 1 -> `ttl`
   * ACL drop list (`rte_acl`, one classify call per burst, ch18):
     source 10.21.66.0/24, destination port 23, host 10.21.2.99 -> `acl`
   * longest-prefix match (`rte_lpm`, ch18): 10.21.1.0/24 -> port 0,
     10.21.2.0/24 -> port 1, 10.21.0.0/16 -> port 1; no match -> `no_route`
   * per-flow srTCM meter (`rte_meter`, ch21) found through an `rte_hash`
     flow table keyed by the 5-tuple (ch17): CIR 1 MB/s, CBS = EBS = 10000 B,
     metering the IP total length, time = the packet's Rx timestamp (pcap
     time, `RTE_ETH_RX_OFFLOAD_TIMESTAMP`) in TSC cycles. Red -> `meter_red`;
     yellow is forwarded with DSCP AF12 (count it as `yellow`)
   * rewrite: TTL - 1, new IPv4 checksum, destination MAC of the next hop
     (02:21:00:00:01:01, 02:21:00:00:02:01, 02:21:00:00:02:fe for the three
     routes), source MAC of the output port -> `fwd_port0` / `fwd_port1`
     (packets the PMD does not accept -> `tx_fail`)
3. **RCU-protected route updates (ch14).** Create the LPM with only 8 tbl8
   groups and attach an RCU QSBR variable (`rte_lpm_rcu_qsbr_add`, defer-queue
   mode). While the data path runs, the main lcore deletes and re-adds
   10.21.9.0/25 2000 times; the data-path lcore reports a quiescent state
   once per loop. All 4000 updates must succeed.
4. **End of run.** When no packet arrived for 200 ms, stop the worker and
   print one line `RESULT rx=... not_ipv4=... ttl=... acl=... no_route=...
   meter_red=... fwd_port0=... fwd_port1=... tx_fail=... yellow=...`.
5. **Throughput mode.** `-- --perf S` runs for S seconds and prints
   `PERF ... rate=X Mpps`.

## Acceptance check

```sh
source <path>/dpdk-env.sh
make                 # builds the reference solution as ./l3fwd_qos
./run.sh             # ... BAND 3 PROJECT: PASS
./run.sh perf        # median of 5 runs of 2 s, min and max
# your own version:
cp my_version.c my_l3fwd_qos.c && make mine && BIN=./my_l3fwd_qos ./run.sh
```

`gen_band3.py` writes `in.pcap` (4195 packets, 1 s) and `expected.txt`.
The meter numbers come from a nanosecond model of srTCM, so the checker
accepts +-2 packets for `meter_red`, `yellow` and `fwd_port0`; every other
count must be exact. `check_band3.py` then reads both output pcaps and checks
every packet: TTL 63, valid IPv4 checksum, the right next-hop MAC for its
route, and no packet that the ACL should have dropped.

In throughput mode the pcap is replayed endlessly (`infinite_rx=1`) and the
Rx timestamps are wall-clock time, so the 41 flows run far above 1 MB/s and
most packets are metered red: the number measures the full pipeline cost
(parse, ACL, LPM, hash, meter) on one lcore of this shared VM.

## Files

* `solution/l3fwd_qos.c` - the reference solution
* `gen_band3.py` - test traffic and expected counts
* `check_band3.py` - the acceptance check
* `Makefile`, `run.sh`
