# Chapter 23: Inside a Poll Mode Driver

Descriptor rings, doorbell ordering, vector paths, `eth_dev_ops`, buses, VFIO, and writing your own vdev PMD.

Open `index.html` in a browser; it works from `file://`. The chapter widgets live in `ch23.js`. `features_data.js` holds the NIC feature matrix that `code/nic_features.py` generates from `doc/guides/nics/features/*.ini`.

## What is here

| File | What it shows |
|---|---|
| `code/desc_ring_sim.c` | **Part 1:** a live RX descriptor ring. A "NIC" lcore DMA-writes packets and sets DD with release stores; the PMD lcore harvests, refills and rings the doorbell. It reports packets per doorbell for `rx_free_thresh` 0/32/128 and checks for torn descriptors. **Part 2:** a deterministic cost model of drops (imissed) against doorbells for thresholds 0..224 at 50/80/95 % load. Options: `--load=PCT`, `--scan`, `--skip-live`. |
| `code/my_pmd.c` | `net_toy`, a complete vdev PMD with a descriptor ring and a software NIC model. It covers devargs (`pattern=`, `rate=`), `rte_eth_vdev_allocate` and the probe, `eth_dev_ops` (configure, infos, start/stop, queue setup and release, link, `stats_get` with `qstats`, `rxq_info_get`, `burst_mode_get`, close), burst functions, `rx_queue_count`, RX/TX descriptor status and `tx_done_cleanup`. The app section covers hotplug with `rte_dev_probe` (NEW event), threshold validation, ring maps, lazy TX cleanup and mbuf accounting down to 0. Building with `-DTOY_XSTATS` gives exercise 1 (`my_pmd_xstats`). |
| `code/knobs_probe.c` | The physical-port knobs table (FEC, flow control, link speeds, EEPROM, registers, cman, ...) asked of net_null, net_tap and net_ring: which return `-ENOTSUP` and which work. |
| `code/nic_features.py` | Parses the features `.ini` files into JSON, or into `--js` for the NIC feature filter widget. |
| `code/pci_status.sh` | A read-only sysfs view of PCI devices, drivers, IOMMU groups and `/dev/vfio` / `/dev/iommu`. It binds nothing. |
| `code/solutions/min_doorbells.sh` | Exercise 2: finds the threshold with the fewest doorbells and zero imissed at 80 % load. |
| `code/expected_output.txt` | Real output of `run.sh`. |

## How to run

```bash
source <dpdk-env.sh>          # sets PKG_CONFIG_PATH, PATH, DPDK_SRC
cd code
./run.sh 2>&1 | tee expected_output.txt
```

`my_pmd.c` includes the driver-side headers `ethdev_driver.h`, `ethdev_vdev.h` and `bus_vdev_driver.h`. The Makefile adds `-DALLOW_INTERNAL_API` and `-I$(DPDK_SRC)/...` for them, so `DPDK_SRC` must point at the 26.11 source tree.

Every program uses `--no-pci --no-huge -m 64..256`, a unique `--file-prefix=ch23-*`, `timeout`, and virtual devices only: net_toy, net_null, net_ring, and net_tap with `iface=ch23tap1`. `run.sh` removes the runtime directories and the TAP interface on exit. Nothing is bound to a driver, and the management NIC is never touched: `pci_status.sh` only reads sysfs. net_tap needs root.

Widgets: RX ring stepper (predict, then step), RX ring under load, TX ring stepper, doorbell ordering (reorder stores, with and without `rte_io_wmb()`), SIMD lanes, Rx path selection (an ice / `ci_rx_path_select` model), probe anatomy, `eth_dev_ops` map, and the NIC feature filter.
