# Debug lab 3: leak: "it forwards for a moment, then stops"

Ports: two net_null ports, no root needed. The source is `lab.c`; `make` (in `debug_labs/`) builds `lab` (with the bug) and `lab_fixed` (the same source with `-DFIXED`).

## Story and symptom

A filter now forwards only IPv4 and drops the rest. The drop branch does `continue` and forgets to free the mbuf. net_null delivers zero-filled frames (ether_type 0), so every frame takes the drop branch.

## Run it

```sh
source <dpdk-env.sh>; make -C ..          # from this folder
./lab -l 0 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-leak --vdev=net_null0 --vdev=net_null1
./lab_fixed -l 0 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-leak --vdev=net_null0 --vdev=net_null1
```

`../run_all.sh` runs all five labs with the diagnosis commands below and cleans up. The output in this file is copied from `../../expected_output.txt` section 11 (real output captured on the course VM).

## Diagnose (while `lab` runs, from another shell)

```
$ python3 -I ../../tq.py ch13-dbg-leak /mempool/info,lab_pool size populated_size common_pool_count total_cache_count
{"/mempool/info,lab_pool": {"size": 8191, "populated_size": 8191, "common_pool_count": 31, "total_cache_count": 0}}
```

```
$ python3 -I ../../tq.py ch13-dbg-leak /ethdev/stats,0 ipackets rx_nombuf
{"/ethdev/stats,0": {"ipackets": 8160, "rx_nombuf": 0}}
```

```
$ python3 -I ../../tq.py ch13-dbg-leak /ethdev/stats,0 ipackets rx_nombuf
{"/ethdev/stats,0": {"ipackets": 8160, "rx_nombuf": 0}}
```

Program output of `lab`:

```
t=0.5s in_use=8160/8191 avail=31  rx=8160 rx_nombuf=0 dropped=8160
t=1.0s in_use=8160/8191 avail=31  rx=8160 rx_nombuf=0 dropped=8160
t=1.5s in_use=8160/8191 avail=31  rx=8160 rx_nombuf=0 dropped=8160
t=2.0s in_use=8160/8191 avail=31  rx=8160 rx_nombuf=0 dropped=8160
t=2.5s in_use=8160/8191 avail=31  rx=8160 rx_nombuf=0 dropped=8160
```

## What the numbers say

`in_use` = 8160 = exactly the number of packets received, `common_pool_count` is stuck at 31 (less than one burst of 32) and `ipackets` is frozen: the pool is empty, the PMD cannot allocate, RX returns 0. `rx_nombuf` stays 0 because net_null does not count failed allocations; a real NIC driver would.

## Fix

Free what you drop: `rte_pktmbuf_free(m)` on the drop path. `lab_fixed` runs with `in_use=0` at every sample.

```
$ leak/lab_fixed -l 0 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-leak --vdev=net_null0 --vdev=net_null1
t=0.5s in_use=0/8191 avail=8191  rx=49215712 rx_nombuf=0 dropped=49215712
t=1.0s in_use=0/8191 avail=8191  rx=103016480 rx_nombuf=0 dropped=103016480
t=1.5s in_use=0/8191 avail=8191  rx=159147520 rx_nombuf=0 dropped=159147520
t=2.0s in_use=0/8191 avail=8191  rx=214495040 rx_nombuf=0 dropped=214495040
t=2.5s in_use=0/8191 avail=8191  rx=270477408 rx_nombuf=0 dropped=270477408
```

## Also try

At a quiet moment, `rte_mempool_in_use_count()` must equal the number of mbufs you know you hold; anything above that is a leak.
`tq.py <prefix> <endpoint> [keys...]` (in `code/`) is a small telemetry client that prints only the keys you name; `dpdk-telemetry.py -f <prefix>` works too.
