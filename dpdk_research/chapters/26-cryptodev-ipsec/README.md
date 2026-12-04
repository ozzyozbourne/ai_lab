# Chapter 26: Lookaside Crypto: cryptodev, rte_security and IPsec

Open `index.html` in a browser. It works from `file://` and needs no network.

## Files

| Path | What it is |
|---|---|
| `index.html` | The chapter page. It is generated, so do not edit it by hand. |
| `page.tmpl.html` | The page source: prose, SVG diagrams and widget markup. |
| `build_page.py` | `python3 -I build_page.py` regenerates `index.html`. It pulls in the code from `code/` and the real terminal output and perf medians from `code/expected_output.txt`. |
| `ch26.js` | The five widgets: order-ticket animation, session-vs-op byte coverage, chain builder, measured throughput chart, ESP stepper. |
| `code/*.c` | The examples: `crypto_caps`, `aes_cbc_hmac`, `aes_gcm`, `asym_modexp`, `ipsec_sad`, `ipsec_esp`, `crypto_event_adapter`. |
| `code/solutions/` | Exercise solutions: `aes_ctr_inplace.c` and `gcm_burst32.c`. |
| `code/Makefile` | Builds against `pkg-config libdpdk` (static). It also builds `dpdk-test-sad` from `$DPDK_SRC/app/test-sad`. |
| `code/run.sh` | Builds and runs everything with bounded runs. It cross-checks the results with the `openssl` CLI and Python, and cleans up after itself. |
| `code/perf_median.py` | Reduces repeated `dpdk-test-crypto-perf` runs to median (min..max). |
| `code/expected_output.txt` | The captured output of `run.sh` (DPDK 26.11, OpenSSL 3.0.13). |

## Running

```sh
cd code
DPDK_SRC=/path/to/dpdk-26.11 ./run.sh            # about 10 s
./run.sh 2>&1 | tee expected_output.txt          # refresh the capture
```

Every run uses these settings:

- `--no-pci --no-huge -m <=256`
- a unique `--file-prefix=ch26-*`
- a `timeout` wrapper

Only virtual devices are used: crypto_null, crypto_openssl, crypto_scheduler and event_sw. No NIC, veth, tap or hugepage is touched.

Performance numbers come from software PMDs on a shared VM. Each is the median of 5 runs, shown with its min and max. They are not hardware figures.
