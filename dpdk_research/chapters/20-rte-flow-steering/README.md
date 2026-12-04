# Chapter 20: rte_flow: Classifying and Steering Traffic in Hardware (and the E-Switch Model)

Open `index.html` in a browser (works from `file://`, no network needed).
`chapter20.js` holds the five widgets: masked-compare stepper (predict, then
step), rule builder and lookup, indirect COUNT/QUEUE animation, sync vs async
insertion timeline, and the e-switch model.

## Code (`code/`)

| File | What it shows |
|---|---|
| `flow_validate.c` | `rte_flow_conv()` default masks and item sizes (26.11 ops); 14 good and bad rules validated on net_tap, with `error.type`, message and the offending `pattern[i]`/`actions[i]` from `error.cause` |
| `flow_steer_sw.c` | `rte_flow_create`/`rte_flow_isolate` on net_tap fail with ENOTSUP (no `multiq` qdisc in this kernel); a software matcher then applies the same rte_flow arrays (groups, priorities, spec/last/mask, QUEUE, RSS, DROP, JUMP, PASSTHRU, COUNT) to `flows.pcap` via net_pcap; `-- isolate` drops misses |
| `switch_probe.c` | e-switch capability probe: `switch_info`, `rte_eth_representor_info_get`, `rte_flow_pick_transfer_proxy`, transfer rules with `REPRESENTED_PORT`/`PORT_REPRESENTOR`, a `representor=` devarg on a vdev |
| `flow_caps.c` | `rte_eth_rx_metadata_negotiate`, DCB/VMDq/RSS configure under the 26.11 rules, `rte_flow_info_get`/`rte_flow_configure`, indirect COUNT, aged flows, `rte_flow_dev_dump`, flush |
| `flow_cmds.txt`, `reta_cmds.txt` | testpmd command files (tap with 2 queues; null with 4 queues for RETA) |
| `mkflows.py` | writes `flows.pcap` (37 packets) with the standard library only |
| `flow_common.h` | port init and `struct rte_flow_error` printing helpers |
| `solutions/tap_items.c` | exercise 1: which items tap accepts, with default masks |
| `solutions/flow_steer_mark.c` | exercise 2: MARK implemented in the software matcher |
| `solutions/template_sketch.c` | exercise 4: template/async API for 1M rules (stops at `rte_flow_info_get` here) |

## Run

```sh
source <course env script>        # sets PKG_CONFIG_PATH, DPDK_SRC, PATH
cd code && ./run.sh               # builds everything, runs all examples (~20 s)
./run.sh 2>&1 | tee expected_output.txt   # refresh the captured output
```

Every run uses `--no-pci --no-huge`, a unique `--file-prefix=ch20-*` and
`timeout -s INT`. net_tap creates `ch20tap0..7` and removes them on close; the
trap in `run.sh` deletes leftovers and `/var/run/dpdk/ch20-*`.
The binaries and `flows.pcap` it builds stay in `code/` (listed in
`code/.gitignore`); `make clean` removes them.

## Limits on this VM

No PMD here can install a flow rule: net_tap validates (ETH/VLAN/IPV4/IPV6/UDP/TCP
items; QUEUE/DROP/PASSTHRU actions) but creation and isolate mode fail because the
kernel lacks the `multiq` qdisc; net_null has no flow ops (ENOSYS). The template
API, indirect actions, transfer rules and representors are therefore shown as
real error codes, the software matcher and the widgets. `template_sketch.c` is
complete code for a template-capable NIC (for example mlx5).
