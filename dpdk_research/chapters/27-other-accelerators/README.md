# Chapter 27: Other Lookaside Accelerators

This chapter covers compressdev, dmadev, the DMA adapter, bbdev, mldev, gpudev, regexdev and rawdev on DPDK 26.11, using only software drivers. No hardware is needed.

- `index.html`: the chapter. It is generated, so do not edit it directly. Edit `page.tmpl.html` and run `python3 -I build_page.py`, which inserts code snippets from `code/` and output from `code/expected_output.txt`.
- `ch27.js`: the chapter's widgets. It uses the shared `../../assets/course.js`.
- `code/`: the programs.

| file | what it shows |
|---|---|
| `comp_roundtrip.c` | compress_zlib: capabilities, levels 1 to 9 (median of 7), fixed vs dynamic Huffman, OUT_OF_SPACE, independent chunks vs carried history |
| `dma_copy.c` | dma_skeleton: capability errors, doorbell, fill/FENCE/copy_sg, full ring (-ENOSPC), drain and stats, copy benchmark (median of 5), `rte_dma_dump` |
| `dma_adapter.c` | eventdev DMA adapter in OP_FORWARD mode (event_sw + dma_skeleton, software service) |
| `bbdev_null.c` | baseband_null: op-type rule per queue, enqueue backpressure, device and queue stats |
| `census.c` | device count for each of the 10 classes, rawdev self-test, guarded mldev calls (`-- unsafe` shows the crash) |
| `ml_quantize.c` | mldev float32/int8/float16 conversion helpers, no device needed |
| `solutions/two_vchans.c`, `solutions/dma_payload.c` | solutions to exercises 1 and 2 |
| `dma_perf.ini` | config for `dpdk-test-dma-perf` (`make tools` builds it and `dpdk-test-compress-perf` from `$DPDK_SRC/app`) |

## Run

```sh
source /path/to/dpdk-env.sh      # sets PKG_CONFIG_PATH and DPDK_SRC
cd code
make                             # static build with pkg-config libdpdk
./run.sh 2>&1 | tee expected_output.txt
```

`run.sh` builds everything and runs each example, the solutions, the two perf tools and the shipped `dpdk-dma` sample. Every run uses `--no-pci --no-huge`, a unique `--file-prefix=ch27-*` and `timeout -s INT`. On exit it removes the runtime directories and any generated files. It does not create network interfaces or use any NIC.
