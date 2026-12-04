# Debug lab 4: double_free: "random packets carry the wrong data"

Ports: no ports, no root needed. The source is `lab.c`; `make` (in `debug_labs/`) builds `lab` (with the bug) and `lab_fixed` (the same source with `-DFIXED`).

## Story and symptom

Every 100th packet is malformed. Its error path frees the mbuf and then jumps to the common cleanup label, which frees it again. A freed mbuf keeps refcnt 1 and looks valid, so `rte_mbuf_check()` and `rte_mbuf_sanity_check()` say nothing, and this release build of DPDK has no mempool cookies.

## Run it

```sh
source <dpdk-env.sh>; make -C ..          # from this folder
./lab -l 0 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-dfree
./lab_fixed -l 0 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-dfree
```

`../run_all.sh` runs all five labs with the diagnosis commands below and cleans up. The output in this file is copied from `../../expected_output.txt` section 11 (real output captured on the course VM).

## Diagnose (while `lab` runs, from another shell)

```
$ python3 -I ../../tq.py ch13-dbg-dfree /mempool/info,lab_pool size common_pool_count total_cache_count
{"/mempool/info,lab_pool": {"size": 511, "common_pool_count": 321, "total_cache_count": 0}}
```

Program output of `lab`:

```
after the first free: rte_mbuf_check() = 0, refcnt=1
processed 1000 packets, 10 malformed
with 200 posted: size=511 avail=321 in_use=190 (should be avail=311 in_use=200)
READY
after returning the 200: avail=457 in_use=54
audit: took the 457 free objects out of the pool: 10 duplicate pointers; 64 mbufs missing from a pool of 511
FAIL: duplicates in the pool and mbufs lost
```

## What the numbers say

With 200 mbufs held, `in_use` should be 200 but is 190, and the pool ring holds 321 entries for 311 free objects: 10 pointers are in it twice. When the 200 come back, the ring has no room for all of them and a release build silently drops a whole bulk put. The audit (take every free object out of the pool and sort the pointers) finds 10 duplicates and 64 missing mbufs. A double free is also a leak, and `in_use` lies in both directions.

## Fix

Free in exactly one place (the cleanup label). A DPDK build with `RTE_LIBRTE_MEMPOOL_DEBUG` would panic on the second put; it is not enabled in this course build.

```
$ double_free/lab_fixed -l 0 --no-pci --no-huge -m 128 --file-prefix=ch13-dbg-dfree
processed 1000 packets, 10 malformed
with 200 posted: size=511 avail=311 in_use=200 (should be avail=311 in_use=200)
READY
after returning the 200: avail=511 in_use=0
audit: took the 511 free objects out of the pool: 0 duplicate pointers; 0 mbufs missing from a pool of 511
PASS: every object is unique and back in the pool
```

## Also try

Do not expect AddressSanitizer to catch this: the mbufs live in DPDK hugepage/memfd memory, not in `malloc()` blocks, and the second free is just another `rte_mempool_put`. The audit and `/mempool/info` are the tools that work here.
`tq.py <prefix> <endpoint> [keys...]` (in `code/`) is a small telemetry client that prints only the keys you name; `dpdk-telemetry.py -f <prefix>` works too.
