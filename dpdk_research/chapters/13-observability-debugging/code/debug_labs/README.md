# Chapter 13 debug labs

Five seeded bugs. Each folder has `lab.c` and a `README.md` with the story, the commands to run, the diagnosis commands with their real captured output, the cause and the fix.

| Lab | Symptom | Cause |
|---|---|---|
| [1 promisc_off](promisc_off/README.md) | port up, almost nothing arrives | MAC filter drops frames for an address the port was never given |
| [2 mtu_noscatter](mtu_noscatter/README.md) | jumbo frames never arrive, `ierrors` rises | MTU 1500, 2 KB mbufs, no SCATTER offload |
| [3 leak](leak/README.md) | forwards briefly, then stops | drop path does not free the mbuf |
| [4 double_free](double_free/README.md) | packets carry wrong data, pool short of mbufs | error path and cleanup label both free |
| [5 two_lcores_one_queue](two_lcores_one_queue/README.md) | counters do not add up, mbufs lost | two lcores share one single-threaded queue |

Build all: `make` (after `source <dpdk-env.sh>`). Run all with diagnostics: `./run_all.sh` (root; uses `ch13tap1`, `ch13tap2` and `--file-prefix=ch13-dbg-*`, removed on exit).

Try each lab blind first: read only the story and the symptom, guess the cause, then run the diagnosis commands. The chapter page (section 9) has the same labs as an interactive "predict, then reveal" widget.
