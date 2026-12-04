#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Build chapters/29-production-operations/index.html from page.tmpl.html.

Placeholders in the template:
  {{SRC:file}}                         whole code/<file>, HTML-escaped
  {{SNIP:file:start-regex:end-regex}}  lines of code/<file> from the first line
                                       matching start-regex to the next line
                                       matching end-regex (inclusive)
  {{OUT:n}}                            section n of code/expected_output.txt
                                       ('################ n.' up to the next one),
                                       escaped, '$ cmd' lines marked up
  {{OUTCUT:n:start-regex:end-regex}}   part of section n
  {{ATLAS}}                            code/atlas.json, compacted
Run: python3 -I build_page.py
"""
import html
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
CODE = os.path.join(HERE, "code")


def read(p):
    with open(p, encoding="utf-8") as f:
        return f.read()


def esc(s):
    return html.escape(s, quote=False)


OUT = read(os.path.join(CODE, "expected_output.txt"))


def section(n):
    m = re.search(r"^################ %s\..*?$(.*?)(?=^################ |\Z)" % re.escape(str(n)),
                  OUT, re.S | re.M)
    if not m:
        sys.exit("no output section %s" % n)
    return m.group(1).strip("\n")


def cut(text, start, end):
    lines = text.split("\n")
    try:
        a = next(i for i, l in enumerate(lines) if re.search(start, l))
        b = next(i for i in range(a, len(lines)) if re.search(end, lines[i]))
    except StopIteration:
        sys.exit("cut: %r .. %r not found" % (start, end))
    return "\n".join(lines[a:b + 1])


def term(text):
    out = []
    for line in text.split("\n"):
        if line.startswith("$ "):
            out.append('<span class="prompt">$ </span><span class="cmd">%s</span>' % esc(line[2:]))
        elif re.match(r"^\s*EAL: (Detected|Multi-process|Selected|Static)", line):
            out.append('<span class="dim">%s</span>' % esc(line))
        elif re.search(r"PASS|FIRING|-> refusing|connected,|\bsame\b: ", line) and "FAIL" not in line:
            out.append('<span class="ok">%s</span>' % esc(line)
                       if "PASS" in line or "connected," in line else
                       '<span class="hl">%s</span>' % esc(line))
        elif re.search(r"FAIL|ERROR|error|Permission denied|Cannot|failed|SUMMARY|runtime error"
                       r"|exit status [1-9]|cannot find|BAD", line):
            out.append('<span class="err">%s</span>' % esc(line))
        elif line.startswith(("###", "---", "===")):
            out.append('<span class="hl">%s</span>' % esc(line))
        else:
            out.append(esc(line))
    return "\n".join(out)


def repl(m):
    kind, arg = m.group(1), m.group(2)
    if kind == "SRC":
        return esc(read(os.path.join(CODE, arg)).rstrip("\n"))
    if kind == "SNIP":
        f, s, e = arg.split(":", 2)
        return esc(cut(read(os.path.join(CODE, f)), s, e))
    if kind == "OUT":
        return term(section(arg))
    if kind == "OUTCUT":
        n, s, e = arg.split(":", 2)
        return term(cut(section(n), s, e))
    if kind == "ATLAS":
        rows = json.load(open(os.path.join(CODE, "atlas.json")))
        keep = ("kind", "name", "path", "built", "chapter", "class", "runnable", "note", "ran_in")
        return json.dumps([{k: r[k] for k in keep} for r in rows], separators=(",", ":")).replace("</", "<\\/")
    if kind == "RATES":
        rows = re.findall(r"^(\d+\.\d)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+([\d.]+)\s+([\d.]+)\s+(.*)$",
                          section(10), re.M)
        return json.dumps([[float(r[0]), int(r[1]), int(r[2]), int(r[3]), int(r[4]), float(r[5]),
                            float(r[6]), r[7].strip()] for r in rows])
    if kind == "BUDGET":
        rows = re.findall(r"^(--no-huge|hugepages --in-memory|hugepages)\s+(\d+)\s+([\d.]+) \[\s*([\d.]+)\.\.\s*([\d.]+)\]"
                          r"\s+([\d.]+) \[\s*([\d.]+)\.\.\s*([\d.]+)\]", section(11), re.M)
        return json.dumps([[r[0], int(r[1])] + [float(x) for x in r[2:]] for r in rows])
    if kind == "BUDGETTXT":
        return budget_text()
    sys.exit("unknown placeholder " + kind)


def budget_rows():
    rows = re.findall(r"^(--no-huge|hugepages --in-memory|hugepages)\s+(\d+)\s+([\d.]+) \[[^]]*\]"
                      r"\s+([\d.]+) \[", section(11), re.M)
    return {(r[0], int(r[1])): (float(r[2]), float(r[3])) for r in rows}


def budget_text():
    """The numbers quoted in the prose under the restart-budget chart, derived
    from the captured table so the prose cannot drift from the output."""
    b = budget_rows()
    h16, h64, n64 = b[("hugepages", 16)][0], b[("hugepages", 64)][0], b[("--no-huge", 64)][0]
    d = h64 - h16
    per_page = d / ((64 - 16) // 2)
    nh = sorted(v[1] for k, v in b.items() if k[0] == "--no-huge")
    hp = sorted(v[1] for k, v in b.items() if k[0] == "hugepages")
    fmt = lambda lo, hi: ("%.1f" % lo) if lo == hi else ("%.1f&ndash;%.1f" % (lo, hi))
    return ("Hugepage memory adds about %.1f&nbsp;ms per 2&nbsp;MB page here: going from <code>-m 16</code> "
            "to <code>-m 64</code> (8 to 32 pages) costs %.1f&nbsp;ms, and <code>-m 64</code> on hugepages "
            "takes %.1f&nbsp;ms longer than on <code>--no-huge</code> memory. Pool + port set-up is about "
            "%.0f&times; faster on hugepages (%s against %s&nbsp;ms), mostly because creating the mempool "
            "takes far fewer page faults."
            % (per_page, d, h64 - n64, nh[len(nh) // 2] / max(hp[len(hp) // 2], 0.05),
               fmt(hp[0], hp[-1]), fmt(nh[0], nh[-1])))


def main():
    tmpl = read(os.path.join(HERE, "page.tmpl.html"))
    page = re.sub(r"\{\{(SRC|SNIP|OUT|OUTCUT|ATLAS|RATES|BUDGETTXT|BUDGET):?([^}]*)\}\}", repl, tmpl)
    page = page.replace("<!--TEMPLATE-NOTE-->",
                        "<!-- GENERATED by build_page.py from page.tmpl.html + code/*. "
                        "Edit the template, then run: python3 -I build_page.py -->")
    with open(os.path.join(HERE, "index.html"), "w", encoding="utf-8") as f:
        f.write(page)
    print("index.html: %d bytes" % len(page))


if __name__ == "__main__":
    main()
