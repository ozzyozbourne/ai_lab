#!/usr/bin/env python3
"""build_page.py - render index.html from page.tmpl.html.

Code excerpts and terminal output are pulled from code/ and
code/expected_output.txt at build time, so what the page shows is exactly
what is in the files and what really ran. Placeholders:

  @@CODE file FUNC name@@          a whole C function (with its leading comment)
  @@CODE file RANGE start end@@    lines from the first match of regex start
                                   through the next match of regex end
  @@OUT start end@@                lines of expected_output.txt (regexes),
                                   inclusive, as terminal HTML
  @@OUTFILE file start end@@       same for another output file
  @@VAL name@@                     a number measured in expected_output.txt
                                   (see measured()); the same numbers are
                                   injected as window.CH30_DATA for ch30.js

  python3 build_page.py && echo ok
"""
import html, re, sys, os

HERE = os.path.dirname(os.path.abspath(__file__))
CODE = os.path.join(HERE, "code")


def lines_of(path):
    with open(os.path.join(CODE, path)) as f:
        return f.read().split("\n")


def func(path, name):
    L = lines_of(path)
    for i, l in enumerate(L):
        if re.match(r"^" + re.escape(name) + r"\(", l):
            start = i - 1                       # return type line
            while start > 0 and (L[start - 1].startswith((" *", "/*")) or L[start - 1].startswith("static")):
                start -= 1
            end = i
            while not L[end].startswith("}"):
                end += 1
            return start, end
    raise SystemExit(f"function {name} not found in {path}")


def rng(path, a, b):
    L = lines_of(path)
    for i, l in enumerate(L):
        if re.search(a, l):
            for j in range(i, len(L)):
                if re.search(b, L[j]) and (j > i or a == b):
                    return i, j
    raise SystemExit(f"range {a!r}..{b!r} not found in {path}")


def code_block(m):
    path, kind, rest = m.group(1), m.group(2), m.group(3)
    if kind == "FUNC":
        s, e = func(path, rest.strip())
    else:
        a, b = rest.strip().split(" ", 1)
        s, e = rng(path, a.replace("~", " "), b.replace("~", " "))
    L = lines_of(path)[s:e + 1]
    lang = "c" if path.endswith((".c", ".h")) else ("bash" if path.endswith(".sh") else "python")
    body = html.escape("\n".join(L), quote=False)
    return (f'<div class="code-block"><div class="code-head"><span class="file">code/{path}</span>'
            f'<span class="lang">{lang.upper() if lang == "c" else lang}</span></div>\n'
            f'<pre data-lines data-start="{s + 1}"><code class="language-{lang}">{body}</code></pre></div>')


def term(lines, title):
    out = []
    for l in lines:
        e = html.escape(l, quote=False)
        if l.startswith("$ "):
            out.append(f'<span class="prompt">$ </span><span class="cmd">{e[2:]}</span>')
        elif "[PASS]" in l or l.rstrip().endswith(": PASS"):
            out.append(f'<span class="ok">{e}</span>')
        elif "[FAIL]" in l or "refused" in l or "Error" in l:
            out.append(f'<span class="err">{e}</span>')
        elif l.startswith("EAL: Detected") or l.startswith("EAL: Multi") or l.startswith("EAL: Selected") or l.startswith("IPFRAG"):
            out.append(f'<span class="dim">{e}</span>')
        elif l.startswith(("################", "========", "---")):
            out.append(f'<span class="hl">{e}</span>')
        else:
            out.append(e)
    return (f'<div class="terminal" data-copy><div class="term-bar"><span class="title">{title}</span></div>\n'
            f'<pre>' + "\n".join(out) + '</pre></div>')


def out_block(m, fname="expected_output.txt"):
    a, b = m.group(1).replace("~", " "), m.group(2).replace("~", " ")
    L = lines_of(fname)
    for i, l in enumerate(L):
        if re.search(a, l):
            for j in range(i, len(L)):
                if re.search(b, L[j]) and (j > i or a == b):
                    return term(L[i:j + 1], "code/" + fname)
    raise SystemExit(f"output range {a!r}..{b!r} not found")


def measured():
    """Numbers quoted in the prose and the widgets, taken from the run.

    Returns (vals, data): vals feeds @@VAL name@@ placeholders, data is
    injected as window.CH30_DATA for ch30.js. Nothing here is typed by hand.
    """
    import json, statistics
    L = lines_of("expected_output.txt")
    rounds = [json.loads(l) for l in L if l.startswith('{"mode"')]
    on = [r for r in rounds if r["mode"] == "on"]
    off = [r for r in rounds if r["mode"] == "off"]
    med = lambda rs, k: statistics.median(r[k] for r in rs)
    hz = int(re.search(r'"tsc_hz": (\d+)', "\n".join(L)).group(1))
    tap_on, tap_off = med(on, "tap_cpu_pct"), med(off, "tap_cpu_pct")
    avail = hz * (1 - tap_on / 100)
    # CoPP on: the highest receive rate with no ring drop is only a LOWER
    # bound on capacity (the flooder was the limit), so the per-frame cost
    # derived from it is an UPPER bound.
    clean = [r for r in on if r["imissed"] == 0]
    rmax = max(r["router_rx"] for r in clean) if clean else med(on, "router_rx")
    a_ub = avail / rmax
    # CoPP off: the ring overflowed in every round, so the lcore was
    # saturated and its drain rate is a real capacity.
    off_rx = med(off, "router_rx")
    c_off = avail / off_rx
    drops = [r["imissed"] for r in on if r["imissed"] > 0]
    grace = re.search(r"freed after a ([0-9.]+) us grace period", "\n".join(L)).group(1)
    tcp = re.search(r"connected to \S+ in ([0-9.]+) ms", "\n".join(L)).group(1)
    mm = re.search(r"router forwarding rate, Mpps\s+median\s+([0-9.]+) \[min ([0-9.]+) \.\. max ([0-9.]+)\]", "\n".join(L))
    cm = re.search(r"cycles per packet, mean\s+median\s+(\d+) \[min (\d+) \.\. max (\d+)\]", "\n".join(L))
    p50 = re.search(r"cycles/packet p50 \(log2 bucket\)\s+median\s+(\d+)", "\n".join(L))
    p99 = re.search(r"cycles/packet p99 \(log2 bucket\)\s+median\s+(\d+)", "\n".join(L))
    mpps = float(mm.group(1))
    loop = hz / (mpps * 1e6)
    cyc = int(cm.group(1))
    n = lambda x: f"{round(x):,}"
    k = lambda x: f"{round(x / 1000):,}"
    dropped_floods = [r["flood"] for r in on if r["imissed"] > 0]
    higher = (", while a round with a higher offered rate dropped none"
              if dropped_floods and any(r["flood"] > min(dropped_floods) for r in clean) else "")
    if drops:
        drop_s = (f"In {len(drops)} of the {len(on)} CoPP-on rounds the kernel did drop a few frames "
                  f"(at most {max(drops):,} in one second)" + higher + ". "
                  "That looks like scheduling noise on a shared 4-core VM (the data lcore briefly losing its CPU), "
                  "not a capacity limit, but these counters cannot prove it either way.")
    else:
        drop_s = f"In this run none of the {len(on)} CoPP-on rounds lost a frame at the ring."
    vals = {
        "tap_on": f"{tap_on:.1f}", "tap_off": f"{tap_off:.1f}",
        "avail_g": f"{avail / 1e9:.2f}",
        "on_flood_m": f"{med(on, 'flood') / 1e6:.2f}",
        "on_flood_k": k(med(on, "flood")),
        "on_rmax": n(rmax), "on_rmax_k": k(rmax),
        "on_stream_med": n(med(on, "stream_delivered")),
        "on_stream_min": n(min(r["stream_delivered"] for r in on)),
        "off_flood_k": k(med(off, "flood")),
        "off_rx_k": k(off_rx), "off_miss_k": k(med(off, "imissed")),
        "off_stream_med": n(med(off, "stream_delivered")),
        "a_ub": n(round(a_ub, -1)), "c_off": n(round(c_off, -1)),
        "on_drop_sentence": drop_s,
        "grace_us": grace, "tcp_ms": tcp,
        "memif_med": f"{mpps:.2f}", "memif_min": f"{float(mm.group(2)):.2f}",
        "memif_max": f"{float(mm.group(3)):.2f}",
        "cyc_med": cm.group(1), "cyc_min": cm.group(2), "cyc_max": cm.group(3),
        "loop_cyc": n(loop), "other_pct": n(100 * (1 - cyc / loop)),
        "p50_lo": str(int(p50.group(1)) // 2), "p50_hi": str(int(p50.group(1)) - 1),
        "p99_hi": p99.group(1),
    }
    data = {"hz": hz, "tap_on": tap_on, "on_rmax": rmax, "off_rx": off_rx,
            "on_flood_med": med(on, "flood"), "on_rx_med": med(on, "router_rx"),
            "on_imissed_med": med(on, "imissed"), "on_punt_med": med(on, "punt_arp"),
            "on_stream_med": med(on, "stream_delivered"),
            "off_flood_med": med(off, "flood"), "off_rx_med": off_rx,
            "off_imissed_med": med(off, "imissed"), "off_stream_med": med(off, "stream_delivered"),
            "grace_us": float(grace), "tcp_ms": float(tcp)}
    return vals, data


VALS, DATA = measured()
t = open(os.path.join(HERE, "page.tmpl.html")).read()
t = re.sub(r"@@VAL (\w+)@@", lambda m: VALS[m.group(1)], t)
t = t.replace('<script src="ch30.js"></script>',
              '<script>window.CH30_DATA = ' + __import__("json").dumps(DATA) +
              ';</script>\n<script src="ch30.js"></script>')
t = re.sub(r"@@CODE (\S+) (FUNC|RANGE) ([^@]+)@@", code_block, t)
t = re.sub(r"@@OUT (\S+) (\S+)@@", out_block, t)
left = re.findall(r"@@[A-Z]+[^@]*@@", t)
if left:
    raise SystemExit(f"unresolved placeholders: {left}")
open(os.path.join(HERE, "index.html"), "w").write(t)
print("index.html written,", len(t), "bytes")
