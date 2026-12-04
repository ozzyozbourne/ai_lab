# Chapter 17: Exact-Match Lookup: rte_hash, EFD and Member

Open `index.html` in a browser (works from `file://`). It covers flow-key
design, the rte_hash cuckoo table (buckets, signatures, BFS displacement,
extendable buckets), bulk lookups, concurrency flags with RCU-safe deletes,
rte_fbk_hash, EFD and the member library, with measured numbers.

Widgets: cuckoo displacement stepper (predict, then step), load-factor
simulator (the real 26.11 insert algorithm in JS), single vs bulk lookup
timeline (animation), Bloom filter grid. The chapter JS is `chapter17.js`.

## Code (`code/`)

| Program | What it shows |
|---|---|
| `hash_fill.c` | load factor at the first `-ENOSPC` (crc, jhash, EXT_TABLE, non power-of-two size); lookup cycles: single, with_hash, bulk, bulk_data, miss (median of 5) |
| `flow_table.c` + `mkflows.py` | per-flow counters from a pcap via `net_pcap`, bulk lookup per burst, top 10 by `rte_hash_iterate()` |
| `hash_rcu.c` | lock-free table, 1 writer + 2 readers; RCU (`rte_hash_rcu_qsbr_add`) gives 0 errors, `unsafe` mode shows use-after-free |
| `efd_member.c` | memory and false positives for 100k flows: rte_hash, fbk, EFD, member HT, member vBF |
| `zero_key.c` | 26.11 pitfall: all-zero key + CRC seed 0 is duplicated on update |
| `solutions/flow_aging.c` | exercise 1 (flow aging) |
| `solutions/cuckoo_xray.c` | exercise 2 (forced displacement chains; primary/secondary split). Uses the PRIVATE header `lib/hash/rte_cuckoo_hash.h` (`-I$DPDK_SRC/lib/hash`), learning only |

## Run

```sh
source /tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh
cd code && ./run.sh            # builds and runs everything, ~15 s
```

All runs use `--no-pci --no-huge`, `-m <= 256`, a unique `--file-prefix=ch17-*`
and `timeout`. No interfaces are created. `expected_output.txt` is the real
output captured on the course VM (cycle counts vary 20-30% between runs on
this shared machine).
