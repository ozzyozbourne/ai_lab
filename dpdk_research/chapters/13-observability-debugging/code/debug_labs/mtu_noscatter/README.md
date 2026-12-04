# Debug lab 2: mtu_noscatter: "big packets arrive broken"

Ports: net_tap (`ch13tap2`), root needed. The source is `lab.c`; `make` (in `debug_labs/`) builds `lab` (with the bug) and `lab_fixed` (the same source with `-DFIXED`).

## Story and symptom

The network now carries 9000-byte jumbo frames. The port was left at MTU 1500, the pool has the default 2 KB data room and the SCATTER RX offload is off, so a frame would have to fit in one 2 KB mbuf. The kernel side of `ch13tap2` (MTU 9000) sends ten 9014-byte frames.

## Run it

```sh
source <dpdk-env.sh>; make -C ..          # from this folder
./lab -l 0 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-mtu --vdev=net_tap0,iface=ch13tap2
./lab_fixed -l 0 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-mtu --vdev=net_tap0,iface=ch13tap2
```

`../run_all.sh` runs all five labs with the diagnosis commands below and cleans up. The output in this file is copied from `../../expected_output.txt` section 11 (real output captured on the course VM).

## Diagnose (while `lab` runs, from another shell)

```
$ python3 -I ../../tq.py ch13-dbg-mtu /ethdev/stats,0 ipackets ierrors imissed
{"/ethdev/stats,0": {"ipackets": 0, "ierrors": 10, "imissed": 0}}
```

```
$ python3 -I ../../tq.py ch13-dbg-mtu /ethdev/info,0 mtu rx_mbuf_size_min scattered_rx rx_offloads
{"/ethdev/info,0": {"mtu": 1500, "rx_mbuf_size_min": 2176, "scattered_rx": 0, "rx_offloads": []}}
```

Program output of `lab`:

```
dev_info: max_rx_pktlen=16128 max_mtu=65535, SCATTER supported, mbuf data room 2048
port init: mtu=1500 offloads=0x0 -> 0
kernel sent 10 frames of 9014 bytes; app received 0 frames, 0 bytes (0 per frame), 0.0 mbufs per frame; ierrors=10
FAIL: frames lost or truncated
```

## What the numbers say

`ierrors` = 10, one per frame, and `imissed` = 0: the PMD saw the frames and threw them away. `/ethdev/info` shows `mtu 1500`, `scattered_rx 0` and empty `rx_offloads`. What a driver does with a frame that does not fit is driver specific: net_tap drops it and counts `ierrors`; other drivers truncate it or count it in an xstat such as `rx_length_errors`.

## Fix

Check `dev_info.rx_offload_capa`, set `rxmode.mtu = 9000` and `RTE_ETH_RX_OFFLOAD_SCATTER` at configure time. `lab_fixed` receives each frame complete as a chain of 5 mbufs. The last two lines of the output show that with `mtu=9000` but no SCATTER flag, net_tap (driven here by testpmd) only warns and scatters anyway; a real NIC may refuse the queue or drop the frames.

```
$ mtu_noscatter/lab_fixed -l 0 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-mtu --vdev=net_tap0,iface=ch13tap2
--- diag: python3 -I ../tq.py ch13-dbg-mtu /ethdev/info,0 mtu scattered_rx rx_offloads
{"/ethdev/info,0": {"mtu": 9000, "scattered_rx": 0, "rx_offloads": ["SCATTER"]}}
dev_info: max_rx_pktlen=16128 max_mtu=65535, SCATTER supported, mbuf data room 2048
port init: mtu=9000 offloads=0x2000 -> 0
kernel sent 10 frames of 9014 bytes; app received 10 frames, 90140 bytes (9014 per frame), 5.0 mbufs per frame; ierrors=0
PASS: frames complete
--- what net_tap logs with rxmode.mtu=9000 but no SCATTER flag (warning only):
testpmd: Warning: max-pkt-len (9018) is greater than mbuf size (2176) without scattered Rx enabled
TAP: tap_rx_queue_setup(): net_tap0: MTU 9000 requires 5 scatter segments, but offload not set
```

## Also try

`--log-level=pmd.net.tap:debug` prints the queue setup decisions (the "requires 5 scatter segments" warning is from that logtype).
`tq.py <prefix> <endpoint> [keys...]` (in `code/`) is a small telemetry client that prints only the keys you name; `dpdk-telemetry.py -f <prefix>` works too.
