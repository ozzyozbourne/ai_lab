# Debug lab 1: promisc_off: "the port is up but nothing arrives"

Ports: net_tap (`ch13tap1`), root needed. The source is `lab.c`; `make` (in `debug_labs/`) builds `lab` (with the bug) and `lab_fixed` (the same source with `-DFIXED`).

## Story and symptom

The app owns a "service" MAC, 02:13:00:00:00:fe. The upstream device (here: the kernel side of `ch13tap1`) sends every frame to that MAC. Promiscuous mode was turned off, and nobody told the port about the service MAC, so its receive filter only accepts the port's own MAC and broadcast.

## Run it

```sh
source <dpdk-env.sh>; make -C ..          # from this folder
./lab -l 0 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-promisc --vdev=net_tap0,iface=ch13tap1
./lab_fixed -l 0 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-promisc --vdev=net_tap0,iface=ch13tap1
```

`../run_all.sh` runs all five labs with the diagnosis commands below and cleans up. The output in this file is copied from `../../expected_output.txt` section 11 (real output captured on the course VM).

## Diagnose (while `lab` runs, from another shell)

```
$ python3 -I ../../tq.py ch13-dbg-promisc /ethdev/stats,0 ipackets ierrors imissed
{"/ethdev/stats,0": {"ipackets": 6, "ierrors": 0, "imissed": 0}}
```

```
$ python3 -I ../../tq.py ch13-dbg-promisc /ethdev/info,0 mac_addr promiscuous all_multicast
{"/ethdev/info,0": {"mac_addr": "DE:14:38:50:A0:95", "promiscuous": 0, "all_multicast": 0}}
```

```
$ python3 -I ../../tq.py ch13-dbg-promisc /ethdev/macs,0
{"/ethdev/macs,0": ["DE:14:38:50:A0:95"]}
```

```
$ ip -d link show ch13tap1   # kernel side
    link/ether de:14:38:50:a0:95 brd ff:ff:ff:ff:ff:ff promiscuity 0  allmulti 0 
```

Program output of `lab`:

```
port MAC DE:14:38:50:A0:95, promiscuous=0, service MAC 02:13:00:00:00:fe
t=1.25s: app received 5 frames so far (sent 105)
app received 10 of 210 frames (200 service + 10 broadcast sent)
```

## What the numbers say

`ipackets` is tiny (only the broadcasts get in) while `ierrors` and `imissed` are 0: filtering is not an error, so no error counter moves. `/ethdev/info` says `promiscuous: 0` and `/ethdev/macs` lists only the port's own MAC. The kernel side agrees (`promiscuity 0`).

## Fix

`rte_eth_dev_mac_addr_add(port, &svc, 0)` adds the service MAC to the port's filter (turning promiscuous mode on would also work, but accepts everything). `lab_fixed` receives all 210 frames.

```
$ promisc_off/lab_fixed -l 0 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-promisc --vdev=net_tap0,iface=ch13tap1
mac_addr_add(service MAC) -> 0
port MAC EA:13:35:C8:CC:AC, promiscuous=0, service MAC 02:13:00:00:00:fe
t=1.25s: app received 105 frames so far (sent 105)
app received 210 of 210 frames (200 service + 10 broadcast sent)
```

## Also try

`--log-level=pmd.net.tap:debug` shows the tap PMD's filter and link handling.
`tq.py <prefix> <endpoint> [keys...]` (in `code/`) is a small telemetry client that prints only the keys you name; `dpdk-telemetry.py -f <prefix>` works too.
