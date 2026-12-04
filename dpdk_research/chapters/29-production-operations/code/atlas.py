#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: atlas.py <DPDK_SRC> [course-chapters-dir] > atlas.json
#
# The sample-application and tools atlas. It lists, from the source tree,
# every program under examples/ and app/ and every script in usertools/,
# then joins three sources of truth:
#   - the build directory: is there a binary for it here?
#   - the course: which chapter's scripts (run.sh and its helpers under
#     code/) actually run it ("ran_in"), and
#     which chapter pages mention it ("mentioned_in"), found by grep
#   - the table below: owning chapter, device class, and whether/why it can
#     run on this machine (4-vCPU VM, no physical NIC for DPDK, no IOMMU)
# Run with python3 -I. Prints JSON on stdout and a summary on stderr.
import json
import os
import re
import sys

# name: (owning chapter, class, runnable-here note; "" = yes)
EX = {
    "helloworld": (3, "eal", ""), "skeleton": (8, "ethdev", ""),
    "l2fwd": (10, "ethdev", ""), "cmdline": (11, "eal", ""),
    "timer": (11, "eal", ""), "service_cores": (11, "eal", ""),
    "l2fwd-jobstats": (11, "eal", ""), "l2fwd-keepalive": (11, "eal", ""),
    "link_status_interrupt": (12, "ethdev", "needs a NIC with link interrupts"),
    "bond": (12, "ethdev", ""),
    "rxtx_callbacks": (12, "ethdev", ""), "ethtool": (13, "ethdev", ""),
    "distributor": (15, "distributor", ""), "packet_ordering": (15, "reorder", ""),
    "simple_mp": (16, "multi-process", ""), "symmetric_mp": (16, "multi-process", ""),
    "hotplug_mp": (16, "multi-process", ""), "mp_server": (16, "multi-process", ""),
    "mp_client": (16, "multi-process", ""),
    "efd_server": (17, "efd", ""), "efd_node": (17, "efd", ""),
    "l3fwd": (18, "lpm/fib/acl", ""), "ipv4_multicast": (18, "lpm", ""),
    "ip_fragmentation": (19, "ip_frag", ""), "ip_reassembly": (19, "ip_frag", ""),
    "ptpclient": (19, "ethdev/ptp", "needs a NIC with IEEE 1588 timestamps"),
    "ptp_tap_relay_sw": (19, "ethdev/ptp", ""),
    "flow_filtering": (20, "rte_flow", "net_tap/null refuse most rte_flow rules"),
    "vmdq": (20, "ethdev/vmdq", "needs a NIC with VMDq pools"),
    "vmdq_dcb": (20, "ethdev/dcb", "needs a NIC with VMDq+DCB"),
    "qos_meter": (21, "meter", ""), "qos_sched": (21, "sched", ""),
    "l3fwd-power": (22, "power", "no cpufreq or Rx interrupts on this VM"),
    "vm_power_manager": (22, "power", "not built: needs libvirt"),
    "l2fwd-cat": (22, "eal", "not built: needs Intel CAT (libpqos)"),
    "ntb": (23, "rawdev", "not built: needs a Non-Transparent Bridge"),
    "vhost": (24, "vhost", ""), "vhost_blk": (24, "vhost", ""),
    "vhost_crypto": (24, "vhost/crypto", ""), "vdpa": (24, "vdpa", "needs a vDPA device"),
    "eventdev_pipeline": (25, "eventdev", ""), "l2fwd-event": (25, "eventdev", ""),
    "l2fwd-crypto": (26, "cryptodev", ""), "ipsec-secgw": (26, "ipsec", ""),
    "l2fwd-macsec": (26, "security", "needs inline MACsec hardware"),
    "dma": (27, "dmadev", ""), "bbdev_app": (27, "bbdev", ""),
    "l3fwd-graph": (28, "graph", ""), "pipeline": (28, "swx", ""),
    "bpf": (28, "bpf", "BPF program sources (t1.c...), not an application"),
}
APP = {
    "test-pmd": ("dpdk-testpmd", 9, "ethdev", ""),
    "proc-info": ("dpdk-proc-info", 16, "multi-process", ""),
    "pdump": ("dpdk-pdump", 16, "pdump", ""),
    "dumpcap": ("dpdk-dumpcap", 16, "pdump", ""),
    "test-fib": ("dpdk-test-fib", 18, "fib", "built from source in ch18"),
    "test-acl": ("dpdk-test-acl", 18, "acl", "built from source in ch18"),
    "test-flow-perf": ("dpdk-test-flow-perf", 20, "rte_flow", ""),
    "test-eventdev": ("dpdk-test-eventdev", 25, "eventdev", ""),
    "test-crypto-perf": ("dpdk-test-crypto-perf", 26, "cryptodev", ""),
    "test-sad": ("dpdk-test-sad", 26, "ipsec", "built from source in ch26"),
    "test-security-perf": ("dpdk-test-security-perf", 26, "security", "not built: needs inline/lookaside security HW"),
    "fips_validation": ("dpdk-fips_validation", 26, "cryptodev", "not built"),
    "wycheproof_validation": ("dpdk-wycheproof_validation", 26, "cryptodev", "not built"),
    "test-compress-perf": ("dpdk-test-compress-perf", 27, "compressdev", "one build attempt in ch27"),
    "test-dma-perf": ("dpdk-test-dma-perf", 27, "dmadev", "one build attempt in ch27"),
    "test-bbdev": ("dpdk-test-bbdev", 27, "bbdev", "not built here (needs test vectors)"),
    "test-mldev": ("dpdk-test-mldev", 27, "mldev", "no mldev driver with models here"),
    "test-gpudev": ("dpdk-test-gpudev", 27, "gpudev", "no gpudev driver here"),
    "test-regex": ("dpdk-test-regex", 27, "regexdev", "no regexdev driver here"),
    "graph": ("dpdk-graph", 28, "graph", ""),
    "validate-bpf": ("dpdk-validate-bpf", 28, "bpf", "built from source in ch28"),
    "test-cmdline": ("dpdk-test-cmdline", 11, "cmdline", "not built (interactive cmdline unit test)"),
    "test": ("dpdk-test", 29, "unit tests", "not built: tests=false in this build"),
}
TOOLS = {
    "cpu_layout.py": (29, "system", ""), "dpdk-hugepages.py": (4, "system", ""),
    "dpdk-devbind.py": (9, "system", "--status needs lspci (not installed); never bind eth0"),
    "dpdk-pmdinfo.py": (2, "build", ""), "dpdk-telemetry.py": (13, "telemetry", ""),
    "dpdk-telemetry-client.py": (13, "telemetry", ""),
    "dpdk-telemetry-exporter.py": (13, "telemetry", ""),
    "dpdk-telemetry-watcher.py": (13, "telemetry", ""),
    "dpdk-rss-flows.py": (15, "rss", ""),
    "dpdk-mbuf-history-parser.py": (13, "mbuf", ""),
}


def grep_course(chdir, binary):
    """Chapters whose scripts run `binary`, and chapter pages that mention it.

    "ran": any *.sh or *.py under a chapter's code/ directory (run.sh and the
    helper scripts it calls) names the binary outside a comment line. This
    chapter's own atlas.py is skipped: its tables name every program.
    "mentioned": the chapter's index.html names it."""
    ran, men = set(), set()
    if not chdir or not os.path.isdir(chdir):
        return [], []
    pat = re.compile(r"(?<![\w-])" + re.escape(binary) + r"(?![\w-])")
    for ch in sorted(os.listdir(chdir)):
        m = re.match(r"(\d\d)-", ch)
        if not m:
            continue
        n = int(m.group(1))
        cands = [(os.path.join(chdir, ch, "index.html"), men)]
        for root, _, files in os.walk(os.path.join(chdir, ch, "code")):
            for f in files:
                if f.endswith((".sh", ".py")) and not (n == 29 and f == "atlas.py"):
                    cands.append((os.path.join(root, f), ran))
        for path, dest in cands:
            try:
                text = open(path, errors="replace").read()
            except OSError:
                continue
            if dest is ran:
                text = "\n".join(l for l in text.split("\n") if not l.lstrip().startswith("#"))
            if pat.search(text):
                dest.add(n)
    return sorted(ran), sorted(men)


def main():
    src = sys.argv[1]
    chdir = sys.argv[2] if len(sys.argv) > 2 else None
    bexa = os.path.join(src, "build", "examples")
    bapp = os.path.join(src, "build", "app")
    rows = []
    # examples/: one directory per sample, except the two that hold several
    names = []
    for d in sorted(os.listdir(os.path.join(src, "examples"))):
        if not os.path.isdir(os.path.join(src, "examples", d)) or d == "common":
            continue
        if d == "multi_process":
            names += [("simple_mp", "multi_process/simple_mp"), ("symmetric_mp", "multi_process/symmetric_mp"),
                      ("hotplug_mp", "multi_process/hotplug_mp"),
                      ("mp_server", "multi_process/client_server_mp/mp_server"),
                      ("mp_client", "multi_process/client_server_mp/mp_client")]
        elif d == "server_node_efd":
            names += [("efd_server", "server_node_efd/efd_server"), ("efd_node", "server_node_efd/efd_node")]
        else:
            names.append((d, d))
    for name, path in names:
        ch, cls, note = EX.get(name, (None, "?", "not in the atlas table"))
        binary = "dpdk-" + name
        built = os.access(os.path.join(bexa, binary), os.X_OK)
        ran, men = grep_course(chdir, binary)
        rows.append({"kind": "example", "name": name, "path": "examples/" + path,
                     "binary": "$DPDK_SRC/build/examples/" + binary if built else None,
                     "built": built, "chapter": ch, "class": cls,
                     "runnable": built and not note, "note": note or "runs on virtual devices",
                     "ran_in": ran, "mentioned_in": men})
    for d in sorted(os.listdir(os.path.join(src, "app"))):
        if not os.path.isdir(os.path.join(src, "app", d)):
            continue
        binary, ch, cls, note = APP.get(d, ("dpdk-" + d, None, "?", "not in the atlas table"))
        built = os.access(os.path.join(bapp, d, binary), os.X_OK) or \
            os.access(os.path.join(bapp, binary), os.X_OK)
        ran, men = grep_course(chdir, binary)
        rows.append({"kind": "app", "name": binary, "path": "app/" + d,
                     "binary": "dpdk-install/bin/" + binary if built else None,
                     "built": built, "chapter": ch, "class": cls,
                     "runnable": (built and not note) or
                                 (note.startswith(("built from source", "one build")) and bool(ran)),
                     "note": note or "installed on PATH",
                     "ran_in": ran, "mentioned_in": men})
    for f in sorted(os.listdir(os.path.join(src, "usertools"))):
        if not f.endswith(".py"):
            continue
        ch, cls, note = TOOLS.get(f, (None, "?", "not in the atlas table"))
        ran, men = grep_course(chdir, f)
        rows.append({"kind": "usertool", "name": f, "path": "usertools/" + f,
                     "binary": "usertools/" + f, "built": True, "chapter": ch, "class": cls,
                     "runnable": not note, "note": note or "python script",
                     "ran_in": ran, "mentioned_in": men})
    json.dump(rows, sys.stdout, indent=1)
    print()
    k = {}
    for r in rows:
        s = k.setdefault(r["kind"], [0, 0, 0, 0])
        s[0] += 1
        s[1] += r["built"]
        s[2] += r["runnable"]
        s[3] += bool(r["ran_in"])
    # "prebuilt": a binary in $DPDK_SRC/build (or a usertools script).
    # "runnable here" can be larger for app/: a few tools are not prebuilt
    # but a chapter builds them from source and runs them.
    for kind, (n, b, run, ran) in k.items():
        print("%-9s %3d total, %3d prebuilt, %3d runnable here, %3d run by a course chapter"
              % (kind, n, b, run, ran), file=sys.stderr)
    missing = [r["name"] for r in rows if r["chapter"] is None]
    print("not in the table:", ", ".join(missing) or "none", file=sys.stderr)


if __name__ == "__main__":
    main()
