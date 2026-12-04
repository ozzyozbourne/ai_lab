# Chapter 01, exercise 2: burst size vs cycles per packet

bypass_bench already accepts burst sizes after `--`:

    ./bypass_bench -l 1 --no-pci --no-huge -m 128 --file-prefix=ch01-bb --vdev=net_null0 -- 1 4 8 16 32 64

run.sh runs exactly this; see the bypass_bench part of ../expected_output.txt
for the measured numbers (median of 5 runs, with min and max). On this VM:

    burst   1    4    8    16   32   64
    ns/pkt 17.3  7.9  6.8  8.7  9.2  10.4

The curve is U-shaped, and the shape repeated in every run we made (minimum
at burst 8 each time), so it is not noise:

- Falling part (1 -> 8): each rx_burst()+tx_burst() pair has a fixed cost
  (the call, the dispatch through the driver's function table, reading queue
  state). Shared by n packets, it shrinks as 1/n.
- Rising part (past 8): the per-packet work is not constant. net_null takes an
  mbuf per packet from the pool (rte_pktmbuf_alloc_bulk) and Tx gives it back
  (rte_pktmbuf_free_bulk). A burst of 32 or 64 touches that many mbuf headers,
  a bigger pointer array and more of the mempool's per-core cache in one call,
  so more accesses miss in L1 and the cost per packet climbs again.

Where the minimum lies depends on the driver and the CPU. On a real NIC, larger
bursts also mean fewer doorbell writes and better use of vector Rx paths, which
is why 32 is the usual default. Measure the curve on your own machine before
you tune.
