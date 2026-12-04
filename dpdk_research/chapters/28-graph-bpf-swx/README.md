# Chapter 28: Programmable Data Planes: graph/node, BPF and the SWX Pipeline

Open `index.html` in a browser (works from `file://`, no network needed).

## What is here

| Path | What it is |
|---|---|
| `index.html` | The chapter: graph library, eBPF, SWX pipeline, 26.11 removals, softnic pointer, 4 widgets, 7 diagrams. Generated: do not edit by hand |
| `page.tmpl.html`, `build_page.py` | Page source; `python3 -I build_page.py` inserts code excerpts and `code/expected_output.txt` sections into it |
| `ch28.js` | Widgets: graph walk stepper, old vs new scheduler, eBPF stepper, SWX packet-thread Gantt |
| `code/graph_mini.c` | Custom nodes (source, per-object classifier, stream move), topological walk, cluster stats, dot export, graph pcap capture |
| `code/graph_dispatch.c` | The mcore dispatch worker model: node-to-lcore affinity, `rte_graph_clone`, `core_bind` |
| `code/bpf_filter.c` | Hand-assembled eBPF: verifier rejection, interpreter vs JIT (median of 5), cBPF via `rte_bpf_convert` and `RTE_BPF_ORIGIN_CBPF`, `rte_bpf_eth_rx_install` |
| `code/swx_run.c` | SWX flow by hand: `rte_swx_pipeline_codegen` -> gcc -> `rte_swx_pipeline_build_from_lib` -> ctl table commit -> run -> stats |
| `code/swx/` | `l2fwd.spec` + `l2fwd_pcap.cli` + `pcap2.io` for `dpdk-pipeline`; `route.spec` + `route.io` + `route_table.txt` for `swx_run` |
| `code/dgraph/l2fwd_pcap_fixed.cli` | `app/graph` l2fwd use case adapted until it runs here (the `err=-22` story) |
| `code/solutions/` | Exercise 1 (`graph_classcount.c`), 2 (`bpf_ttl.c`), 3 (`swx_macport/`) |
| `code/mkpcap.py`, `pcapng_comments.py`, `statstable.py`, `swx_cli.py` | Helpers: make/summarise pcaps, read graph pcapng comments, trim stats tables, talk to the dpdk-pipeline CLI |
| `code/expected_output.txt` | Real output of `run.sh` on the course VM |

## How to run

```bash
export DPDK_SRC=/path/to/dpdk-26.11   # built tree; PKG_CONFIG_PATH and PATH set up as in ch2
cd code
make            # programs, solutions, tools/dpdk-validate-bpf (from app/validate-bpf), t1.o (clang)
./run.sh        # builds, runs everything (~45 s), cleans up
```

Everything uses `--no-pci --no-huge`, `--file-prefix=ch28-*`, `net_null`/`net_pcap` vdevs and
`timeout -s INT`. Needs `clang` (BPF target), `llvm-objdump`, `python3`, and `$DPDK_SRC` pointing at the
26.11 source tree (`dpdk-pipeline` and `swx_run` compile generated C against `lib/pipeline` at run time).

## Findings worth knowing (all captured in `expected_output.txt`)

- Node xstats are mis-addressed in this 26.11 tree: `lib/graph/graph_populate.c` computes
  `xstat_off` after advancing past the node header, so counters land on the next node (see Exercise 1).
- `rte_swx_ctl_pipeline_free()` + `rte_swx_pipeline_free()` double-frees a wildcard table object
  ("EAL: Error: Invalid memory"); `swx_run.c` frees only the pipeline.
- The prebuilt `dpdk-l3fwd-graph` is compiled with `RTE_GRAPH_MODEL_SELECT=RTC`; `--model dispatch` only prints a warning.
- `dpdk-graph`'s `rte_node_eth_config: err=-22` with the shipped `l2fwd_pcap.cli` really comes from
  `ethdev_rx_to_tx_node_link()` after the `ethdev` commands failed; three config edits make it run.
