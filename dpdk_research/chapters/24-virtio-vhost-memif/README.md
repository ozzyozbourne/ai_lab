# Chapter 24: Virtio, vhost-user and memif

Networking between VMs, containers and processes through shared memory:
split and packed virtqueues, feature negotiation, `virtio_user` and its data
paths, the vhost-user protocol and `librte_vhost`, descriptor status on
`net_vhost`, other vhost back-ends, and `net_memif`. Everything runs as pairs
of ordinary processes on one machine (no VM, no NIC).

Open `index.html` in a browser (works from `file://`).

## Files

| File | What it is |
|---|---|
| `index.html`, `ch24.js`, `perf_data.js` | the chapter page, its widgets (split ring, packed ring, vhost-user handshake + GPA->HVA, feature decoder, throughput chart) and the measured data |
| `build_page.py` | refreshes the output excerpts and source listings in `index.html` and regenerates `perf_data.js` from `code/expected_output.txt` |
| `code/vhostapp.c` | raw librte_vhost echo back-end (server or `--client`); `-DVHOSTAPP_TELEMETRY` adds `/vhostapp/stats` (exercise 1) |
| `code/desc_status_vhost.c` | queue count / descriptor status / queue info / burst mode on `net_vhost` and `virtio_user` |
| `code/feature_decode.py` | decodes virtio and vhost-user feature masks (or scans a log) |
| `code/matrix.sh` | virtio path matrix: devargs x SIMD width -> chosen Rx/Tx path and Mpps |
| `code/solutions/reconnect.sh` | exercise 2: `virtio_user,server=1` + `vhostapp --client`, back-end restarted twice |
| `code/perf_to_js.py` | numbers from `expected_output.txt` -> `perf_data.js` |
| `code/run.sh` | builds and runs everything; `code/expected_output.txt` is its real captured output |

## Run

```sh
source <path>/dpdk-env.sh          # puts libdpdk.pc and dpdk-testpmd on the paths
cd code
make
./run.sh 2>&1 | tee expected_output.txt   # ~5 minutes; SKIP_MATRIX=1 skips the 3-minute matrix
cd .. && python3 -I build_page.py         # refresh the page from the new output
```

All runs use `--no-pci`, unique `--file-prefix=ch24-*`, `timeout`, and
`--no-huge -m 256`, except the memif zero-copy client, which needs hugepages
(`-m 64 --single-file-segments`). Sockets are created in `code/` and removed
on exit, together with `/run/dpdk/ch24-*` and `/dev/hugepages/ch24-mz*`.

Not runnable here (described only): QEMU guests, vhost-kernel
(`/dev/vhost-net` is not loaded), vDPA (needs a vDPA NIC), VDUSE (needs the
`vduse` module).
