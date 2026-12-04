# Debug lab 5: two_lcores_one_queue: "counters do not add up"

Ports: two net_ring ports, no root needed. The source is `lab.c`; `make` (in `debug_labs/`) builds `lab` (with the bug) and `lab_fixed` (the same source with `-DFIXED`).

## Story and symptom

To "use more cores", the same forwarding function was launched on two lcores, and both poll and transmit on port 0 queue 0. An ethdev queue is single-threaded; net_ring's queue is an rte_ring created single-producer/single-consumer. 256 frames are injected into the loopback.

## Run it

```sh
source <dpdk-env.sh>; make -C ..          # from this folder
./lab -l 0-2 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-2lc --vdev=net_ring0 --vdev=net_ring1
./lab_fixed -l 0-2 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-2lc --vdev=net_ring0 --vdev=net_ring1
```

`../run_all.sh` runs all five labs with the diagnosis commands below and cleans up. The output in this file is copied from `../../expected_output.txt` section 11 (real output captured on the course VM).

## Diagnose (while `lab` runs, from another shell)

```
$ python3 -I ../../tq.py ch13-dbg-2lc /ethdev/stats,0 ipackets opackets
{"/ethdev/stats,0": {"ipackets": 1013376, "opackets": 1013984}}
```

```
$ python3 -I ../../tq.py ch13-dbg-2lc /mempool/info,lab_pool size common_pool_count
{"/mempool/info,lab_pool": {"size": 2047, "common_pool_count": 1791}}
```

```
$ python3 -I ../../tq.py ch13-dbg-2lc /eal/lcore/info,1 lcore_id role cpuset
{"/eal/lcore/info,1": {"lcore_id": 1, "role": "RTE", "cpuset": [1]}}
```

Program output of `lab`:

```
injected 256 frames on port 0
2 lcores forwarding, both on port 0 queue 0
app counted 1925920 RX, the PMD counted 1013376 (DIFFERENT)
in_use before drain: 256
drained 0 mbufs (expected 256), 0 duplicates
in_use after drain: 256 -> FAIL
```

## What the numbers say

The app counted far more RX than the PMD (1925920 against 1013376), and `ipackets` and `opackets` disagree. After the run, draining the queue gives back 0 of the 256 mbufs and 256 stay in use. The exact numbers change from run to run (sometimes the drain returns thousands of duplicates): that randomness is itself the clue to a race.

## Fix

One queue per lcore. Here each lcore owns one port; with a NIC you would configure one RX/TX queue per lcore and spread traffic with RSS (chapter 15). `lab_fixed` gets equal counters and all 512 mbufs back.

```
$ two_lcores_one_queue/lab_fixed -l 0-2 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-2lc --vdev=net_ring0 --vdev=net_ring1
injected 256 frames on port 0 and 256 on port 1
2 lcores forwarding, one port each
app counted 974169888 RX, the PMD counted 974169888 (equal)
in_use before drain: 512
drained 512 mbufs (expected 512), 0 duplicates
in_use after drain: 0 -> PASS
```

## Also try

Attach gdb while it runs (`gdb -p <pid>`, then `info threads` and `thread apply all bt 3`) and look at which port and queue each worker thread passes to `rte_eth_rx_burst()`. Two threads with the same port and queue is the bug.
`tq.py <prefix> <endpoint> [keys...]` (in `code/`) is a small telemetry client that prints only the keys you name; `dpdk-telemetry.py -f <prefix>` works too.
