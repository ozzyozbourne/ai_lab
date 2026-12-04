# Chapter 19: Offloads, Timestamps and Packet Transforms: Checksums, TSO, PTP, GSO, GRO and IP Fragmentation

Open `index.html` in a browser (it works from `file://`). The chapter covers:

- the offload capability model: per-port vs per-queue `rx/tx_offload_capa`, "want & capa", and `-EINVAL` from configure
- RX checksum flags (the 2-bit GOOD/BAD/NONE/UNKNOWN states) and TX checksum/TSO metadata (`l2/l3/l4_len`, pseudo-header seed, `tso_segsz`, `rte_eth_tx_prepare`)
- tunnel offloads (outer lengths, `rte_eth_dev_udp_tunnel_port_add`), buffer split, multi-mempool Rx and the IP reassembly offload API
- RX timestamps as a dynamic field, the timesync API, PTP offset/delay math and the `ptp_tap_relay_sw` sample
- software GSO and GRO (lightweight and heavyweight), and `librte_ip_frag` fragmentation and reassembly

Widgets: an RX ol_flags decoder, a TSO "who does what" stepper, a PTP asymmetry animator,
a GRO table stepper (choose the arrival order) and a fragmentation/reassembly stepper with refcounts.

## Code (`code/`)

| Program | What it shows |
|---|---|
| `offload_caps.c` | Capabilities of net_null, net_ring, net_tap and net_af_packet; configuring an unsupported offload; buffer split, multi-mempool, IP reassembly and UDP tunnel probes |
| `txoff.c` + `cap.py` | TX IP/UDP checksum and TSO on net_tap, verified from the kernel side; `rxfirst` reproduces the net_tap queue-order TSO bug |
| `rx_cksum.c` + `inject.py` | RX checksum flags for good, bad and zero checksums, with the offload off and on |
| `gso_gro.c` | GSO into direct+indirect mbufs, lightweight GRO in and out of order, heavyweight GRO with timeout flush |
| `frag_reasm.c` | IPv4 fragmentation (DF, refcounts), out-of-order reassembly, a lost fragment and the death row |
| `timesync_probe.c` + `ptp_inject.py` | timesync API on software PMDs (-ENOTSUP) and the af_packet RX timestamp dynfield |
| `solutions/vlan_tx.c` | Exercise 1: VLAN insert offload with a software fallback |
| `solutions/frag6.c` | Exercise 2: IPv6 fragmentation and reverse-order reassembly |

`run.sh` also runs the prebuilt `dpdk-ptp_tap_relay_sw` sample over a veth pair and a tap.

## Run (as root)

```sh
source /tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh
cd code && ./run.sh 2>&1 | tee my_output.txt     # builds and runs everything in about 25 s
```

Every run uses `--no-pci --no-huge -m 256` or less, a unique `--file-prefix=ch19-*` and `timeout`.
It creates `ch19tap*` taps and `ch19a..f`/`ch19va/vb` veths, and the exit trap removes them.
`expected_output.txt` is the real output captured on the course VM. Timestamps and PTP correction values vary between runs.
