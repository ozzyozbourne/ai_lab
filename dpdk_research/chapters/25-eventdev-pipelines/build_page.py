#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Build index.html from page.tmpl.html.

Placeholders (fields separated by ' ~~ '):
  @@START ~~ file ~~ pat@@          line number of the first line containing pat
  @@HL ~~ file ~~ after ~~ pat@@    line number of pat, searched after 'after'
  @@CODE ~~ file ~~ a ~~ b@@        HTML-escaped lines from 'a' through 'b'
  @@OUT ~~ start ~~ end ~~ hl@@     expected_output.txt from the line starting
                                    with 'start' through the line containing
                                    'end' (exclusive when end starts with # or -)
  @@OUTGREP ~~ start ~~ end ~~ re@@ same range, only lines matching regex re
  @@DATA@@                          JSON parsed from expected_output.txt
Everything shown on the page is copied from the real code and output.
usage: python3 build_page.py
"""
import html
import json
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
CODE = os.path.join(HERE, "code")
OUT = open(os.path.join(CODE, "expected_output.txt")).read().split("\n")


def src(f):
    return open(os.path.join(CODE, f)).read().split("\n")


def find(lines, pat, start=0):
    for i in range(start, len(lines)):
        if pat in lines[i]:
            return i
    raise SystemExit("pattern not found: %r" % pat)


def code(f, a, b):
    lines = src(f)
    i = find(lines, a)
    j = find(lines, b, i)
    return html.escape("\n".join(lines[i:j + 1]), quote=False)


def out_range(start, end):
    i = next(k for k, l in enumerate(OUT) if l.startswith(start))
    if end[0] in "#-":
        j = next(k for k in range(i + 1, len(OUT)) if OUT[k].startswith(end)) - 1
    else:
        j = find(OUT, end, i + 1)
    lines = OUT[i:j + 1]
    while lines and not lines[-1].strip():
        lines.pop()
    return lines


def fmt_term(lines, hl=""):
    words = [w for w in hl.split("|") if w]
    res = []
    for l in lines:
        e = html.escape(l, quote=False)
        if l.startswith("$ "):
            res.append('<span class="prompt">$ </span><span class="cmd">%s</span>' % e[2:])
            continue
        if re.match(r"^(EAL|EVENTDEV|EVENT_SW|TELEMETRY):", l) or "EVENT_SW: sw_start" in l:
            cls = "err" if ("Invalid" in l or "Warning" in l) else "dim"
            res.append('<span class="%s">%s</span>' % (cls, e))
            continue
        if l.startswith("#"):
            res.append('<span class="dim">%s</span>' % e)
            continue
        if "LEAK!" in l or "FAIL" in l or "BROKEN" in l:
            res.append('<span class="err">%s</span>' % e)
            continue
        if "PASS" in l or "Result: Success" in l or "(no leak)" in l:
            res.append('<span class="ok">%s</span>' % e)
            continue
        if any(w in l for w in words):
            res.append('<span class="hl">%s</span>' % e)
            continue
        res.append(e)
    return "\n".join(res)


def data():
    d = {"sched": {}, "timer": [], "perf": {}, "caps": {}}
    # event_sw_atomic: matrices + medians
    i = find(OUT, "########## 2.")
    j = find(OUT, "########## 3.")
    cur = None
    for l in OUT[i:j]:
        m = re.match(r"=== queue \d = (\w+),", l)
        if m:
            cur = m.group(1)
            d["sched"][cur] = {"matrix": [], "stats": {}}
            continue
        m = re.match(r"f(\d)\s+(\d+)\s+(\d+)", l)
        if m and cur:
            d["sched"][cur]["matrix"].append([int(m.group(2)), int(m.group(3))])
            continue
        m = re.match(r"\s+(collisions|migrations|reordered|time ms)\s+median\s+([\d.]+)\s+\(min ([\d.]+) \.\. max ([\d.]+)\)", l)
        if m and cur:
            d["sched"][cur]["stats"][m.group(1)] = [float(m.group(2)), float(m.group(3)), float(m.group(4))]
    # timer demo
    i = find(OUT, "########## 4.")
    j = find(OUT, "########## 5.")
    for l in OUT[i:j]:
        m = re.search(r"periodic tick #(\d+)\s+at\s+([\d.]+) ms", l)
        if m:
            d["timer"].append({"kind": "periodic", "n": int(m.group(1)), "at": float(m.group(2))})
        m = re.search(r"one-shot\s+(\d+) ms fired at\s+([\d.]+) ms", l)
        if m:
            d["timer"].append({"kind": "oneshot", "due": int(m.group(1)), "at": float(m.group(2))})
        m = re.search(r"cancelled periodic timer at\s+([\d.]+) ms", l)
        if m:
            d["timer_cancel_periodic"] = float(m.group(1))
    # perf
    for l in OUT:
        m = re.match(r"stlist=(\w)\s+runs:(.*)-> median ([\d.]+) \(min ([\d.]+) \.\. max ([\d.]+)\)", l)
        if m:
            d["perf"][m.group(1)] = {"runs": [float(x) for x in m.group(2).split()],
                                     "median": float(m.group(3)), "min": float(m.group(4)),
                                     "max": float(m.group(5))}
    # caps (hex)
    for l in OUT:
        m = re.match(r"=== eventdev \d \((\w+)\) ===", l)
        if m:
            name = m.group(1)
        m = re.match(r"\s+event_dev_cap = (0x[0-9a-f]+)", l)
        if m:
            d["caps"][name] = int(m.group(1), 16)
    return d


def main():
    t = open(os.path.join(HERE, "page.tmpl.html")).read()

    def rep(m):
        f = m.group(1).split(" ~~ ")
        k = f[0]
        if k == "START":
            return str(find(src(f[1]), f[2]) + 1)
        if k == "HL":
            lines = src(f[1])
            return str(find(lines, f[3], find(lines, f[2])) + 1)
        if k == "CODE":
            return code(f[1], f[2], f[3])
        if k == "OUT":
            return fmt_term(out_range(f[1], f[2]), f[3] if len(f) > 3 else "")
        if k == "OUTGREP":
            lines = [l for l in out_range(f[1], f[2]) if re.search(f[3], l)]
            return fmt_term(lines)
        if k == "DATA":
            return json.dumps(data(), separators=(",", ":"))
        raise SystemExit("bad placeholder " + k)

    page = re.sub(r"@@(.*?)@@", rep, t, flags=re.S)
    page = page.replace("<!-- GENERATED by build_page.py", "<!-- GENERATED by build_page.py", 1)
    open(os.path.join(HERE, "index.html"), "w").write(page)
    print("wrote index.html (%d bytes)" % len(page))


if __name__ == "__main__":
    main()
