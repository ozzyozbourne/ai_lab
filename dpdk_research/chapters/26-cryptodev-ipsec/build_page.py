#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Build chapters/26-cryptodev-ipsec/index.html from page.tmpl.html.

The template holds the prose, diagrams and widgets. Code and terminal output
are pulled in from code/ so that the page always shows the real sources and
the real captured output (code/expected_output.txt):

  {{SRC file}}                       whole source file, HTML-escaped
  {{EXC file|start text|end text}}   lines from the first line containing
                                     "start text" to the next line containing
                                     "end text" (inclusive); emits
                                     data-start="N" via {{EXCSTART ...}}
  {{OUT n|regex1|regex2...}}         section "=== n." of expected_output.txt
                                     as terminal HTML; lines matching a regex
                                     are highlighted
  {{PERFJSON}}                       measured crypto-perf medians as JSON

Run: python3 -I build_page.py   (from any directory)
"""
import html
import json
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
CODE = os.path.join(HERE, "code")


def read(name):
    with open(os.path.join(CODE, name), encoding="utf-8") as f:
        return f.read()


def excerpt(name, start, end):
    lines = read(name).split("\n")
    for i, l in enumerate(lines):
        if start in l:
            break
    else:
        raise SystemExit("EXC: %r not found in %s" % (start, name))
    for j in range(i, len(lines)):
        if end in lines[j] and (j > i or start == end):
            break
    else:
        raise SystemExit("EXC: end %r not found in %s" % (end, name))
    return i + 1, "\n".join(lines[i:j + 1])


OUT = read("expected_output.txt")


def section(n):
    m = re.search(r"^=== %s\. .*?$(.*?)(?=^=== |\Z)" % re.escape(n), OUT, re.S | re.M)
    if not m:
        raise SystemExit("OUT: section %s not found" % n)
    body = m.group(1).strip("\n")
    return body


DIM = re.compile(r"^(CRYPTODEV:|EAL:|SCHEDULER_DRIVER:|OPENSSL_DRIVER:|EVENTDEV:|USER1:|init |generate |Allocated pool)")


def term(n, hls):
    out = []
    for line in section(n).split("\n"):
        e = html.escape(line)
        if line.startswith("$ "):
            out.append('<span class="prompt">$ </span><span class="cmd">%s</span>' % html.escape(line[2:]))
        elif any(re.search(h, line) for h in hls):
            out.append('<span class="hl">%s</span>' % e)
        elif DIM.search(line) or line.startswith("run.sh"):
            out.append('<span class="dim">%s</span>' % e)
        else:
            out.append(e)
    return "\n".join(out)


def perf_json():
    """Parse the median tables printed by perf_median.py."""
    data = {}
    cur = None
    for line in OUT.split("\n"):
        if line.startswith(("AES-128", "crypto_scheduler", "crypto_null alone")):
            cur = line.strip()
            data[cur] = []
            continue
        m = re.match(r"\s+(\d+)\s+(\d+)\s+([\d.]+) \(([\d.]+)\.\.([\d.]+)\)\s+([\d.]+) \(([\d.]+)\.\.([\d.]+)\)\s+(\d+)", line)
        if m and cur:
            g = m.groups()
            data[cur].append({"buf": int(g[0]), "runs": int(g[1]),
                              "mops": float(g[2]), "mops_min": float(g[3]), "mops_max": float(g[4]),
                              "gbps": float(g[5]), "gbps_min": float(g[6]), "gbps_max": float(g[7]),
                              "cycles": int(g[8])})
    return json.dumps(data, indent=None)


def bytes_json():
    """Real bytes for the widgets: CBC+HMAC result and the ESP packet."""
    s2, s7 = section("2"), section("7")
    ct = re.search(r"ciphertext: ([0-9a-f]+)", s2).group(1)
    mac = re.search(r"hmac-sha1:\s+([0-9a-f]+)", s2).group(1)
    pt = re.search(r'plaintext:\s+"(.*)"', s2).group(1)
    inner = re.search(r"inner packet 0:.*\n\s+hex: ([0-9a-f]+)", s7).group(1)
    m = re.search(r"ESP packet, \d+ bytes:.*?hex:\n((?:\s+[0-9a-f]+\n)+)", s7, re.S)
    esp = "".join(m.group(1).split())
    return json.dumps({"cbc_ct": ct, "cbc_mac": mac, "cbc_pt": pt,
                       "esp_inner": inner, "esp": esp})


def main():
    with open(os.path.join(HERE, "page.tmpl.html"), encoding="utf-8") as f:
        page = f.read()

    def rep(m):
        kind, arg = m.group(1), m.group(2)
        if kind == "SRC":
            return html.escape(read(arg.strip()))
        if kind in ("EXC", "EXCSTART"):
            name, start, end = [s for s in arg.split("|")]
            n, text = excerpt(name.strip(), start, end)
            return str(n) if kind == "EXCSTART" else html.escape(text)
        if kind == "OUT":
            parts = arg.split("|")
            return term(parts[0].strip(), parts[1:])
        raise SystemExit("unknown placeholder " + kind)

    page = page.replace("{{PERFJSON}}", perf_json())
    page = page.replace("{{BYTESJSON}}", bytes_json())
    page = re.sub(r"\{\{(SRC|EXCSTART|EXC|OUT) ([^}]*)\}\}", rep, page)
    if "{{" in page:
        raise SystemExit("unreplaced placeholder near: " + page[page.index("{{"):page.index("{{") + 80])
    with open(os.path.join(HERE, "index.html"), "w", encoding="utf-8") as f:
        f.write(page)
    print("wrote index.html (%d bytes)" % len(page))


if __name__ == "__main__":
    main()
