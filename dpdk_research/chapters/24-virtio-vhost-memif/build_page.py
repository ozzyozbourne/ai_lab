#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""build_page.py - Chapter 24: refresh the generated parts of index.html.

index.html contains marked regions that this script fills:

  <!--OUT:key-->...<!--/OUT:key-->     excerpt of code/expected_output.txt
  <!--SRC:file:a-b-->...<!--/SRC-->     lines a..b of code/<file>, escaped

and it regenerates perf_data.js with code/perf_to_js.py. Run it after
code/run.sh has refreshed expected_output.txt:

  python3 -I build_page.py
"""
import html
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
CODE = os.path.join(HERE, "code")


def sections(text):
    """split expected_output.txt into {number: [lines]} by '########## N.'"""
    out, cur = {}, None
    for line in text.splitlines():
        m = re.match(r"^########## (\d+)\.", line)
        if m:
            cur = m.group(1)
            out[cur] = [line]
        elif cur:
            out[cur].append(line)
    return out


def between(lines, start, end=None, include_end=True):
    res, on = [], False
    for ln in lines:
        if not on and start in ln:
            on = True
        if on:
            if end and end in ln and res:
                if include_end:
                    res.append(ln)
                break
            res.append(ln)
    return res


HL = re.compile(r"(negotiated|ready for processing|SET_MEM_TABLE|guest physical|host  virtual|"
                r"Vector|vectorized|Incorrect secret|Zero-copy doesn't|Failed to probe|"
                r"reconnection succeeds|new_device|destroy_device|echoed      256|"
                r"rx_queue_count|-95|refused_total|Mpps median|size_64|mismatches|"
                r"not-reading +256|\[x\])")
DIM = re.compile(r"^(EAL:|  \[ \] bit|VHOST_CONFIG: \(\./vh\.sock\) \t-|testpmd: |Warning)")


def render(lines):
    out = []
    for ln in lines:
        e = html.escape(ln, quote=False)
        if ln.startswith("$ "):
            out.append('<span class="prompt">$ </span><span class="cmd">' + e[2:] + "</span>")
        elif ln.startswith("--- ") or ln.startswith("########## "):
            out.append('<span class="dim">' + e + "</span>")
        elif re.search(r"\b(err|error|ERROR|Failed)\b|Incorrect secret|doesn't support", ln):
            out.append('<span class="err">' + e + "</span>")
        elif HL.search(ln):
            out.append('<span class="hl">' + e + "</span>")
        elif DIM.search(ln):
            out.append('<span class="dim">' + e + "</span>")
        else:
            out.append(e)
    return "\n".join(out)


def excerpts(sec):
    s = sec
    x = {}
    x["hs"] = between(s["1"], "--- process A (vhost side)", "virtio is now ready")
    x["hs_end"] = between(s["1"], "virtio is now ready", "--- process A: 'show port xstats")[1:-1]
    x["xstats"] = between(s["1"], "--- process A: 'show port xstats", "--- process B", include_end=False)
    x["vside"] = between(s["1"], "--- process B (virtio side)")
    x["decode"] = s["2"][1:]
    x["matrix"] = s["3"][1:]
    x["vhostapp"] = s["4"][1:]
    x["desc"] = s["5"][1:]
    x["memif_a"] = between(s["6"], "--- 6a.", "--- 6b.")[:-1]
    x["memif_b"] = between(s["6"], "--- 6b.", "--- 6c.")[:-1]
    x["memif_c"] = between(s["6"], "--- 6c.", "--- 6d.")[:-1]
    x["memif_d"] = between(s["6"], "--- 6d.")
    x["bench"] = s["7"][1:]
    x["tel"] = s["8"][1:]
    x["reconnect"] = s["9"][1:]
    for k in list(x):
        while x[k] and not x[k][-1].strip():
            x[k].pop()
    return x


def main():
    page = os.path.join(HERE, "index.html")
    text = open(os.path.join(CODE, "expected_output.txt"), encoding="utf-8").read()
    ex = excerpts(sections(text))
    doc = open(page, encoding="utf-8").read()

    def out_sub(m):
        key = m.group(1)
        if key not in ex:
            sys.exit("unknown OUT key " + key)
        return "<!--OUT:%s-->%s<!--/OUT:%s-->" % (key, render(ex[key]), key)
    doc = re.sub(r"<!--OUT:(\w+)-->.*?<!--/OUT:\1-->", out_sub, doc, flags=re.S)

    def src_sub(m):
        fn, a, b = m.group(1), int(m.group(2)), int(m.group(3))
        lines = open(os.path.join(CODE, fn), encoding="utf-8").read().splitlines()[a - 1:b]
        return "<!--SRC:%s:%d-%d-->%s<!--/SRC-->" % (fn, a, b, html.escape("\n".join(lines), quote=False))
    doc = re.sub(r"<!--SRC:([\w./]+):(\d+)-(\d+)-->.*?<!--/SRC-->", src_sub, doc, flags=re.S)
    open(page, "w", encoding="utf-8").write(doc)

    js = subprocess.run([sys.executable, "-I", os.path.join(CODE, "perf_to_js.py"),
                         os.path.join(CODE, "expected_output.txt")],
                        check=True, capture_output=True, text=True).stdout
    # the SET_MEM_TABLE region of the captured handshake, for the GPA->HVA widget
    reg = {}
    for key, pat in (("size", r"guest memory region size: (0x[0-9a-f]+)"),
                     ("gpa", r"guest physical addr: (0x[0-9a-f]+)"),
                     ("hva", r"host  virtual  addr: (0x[0-9a-f]+)")):
        m = re.search(pat, text)
        if m:
            reg[key] = m.group(1)
    if len(reg) == 3:
        js += "window.CH24_REGION = { gpa: %s, size: %s, hva: %s };\n" % (
            reg["gpa"], reg["size"], reg["hva"])
    open(os.path.join(HERE, "perf_data.js"), "w", encoding="utf-8").write(js)
    print("index.html and perf_data.js refreshed")


if __name__ == "__main__":
    main()
