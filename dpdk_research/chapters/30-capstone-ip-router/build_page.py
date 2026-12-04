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


t = open(os.path.join(HERE, "page.tmpl.html")).read()
t = re.sub(r"@@CODE (\S+) (FUNC|RANGE) ([^@]+)@@", code_block, t)
t = re.sub(r"@@OUT (\S+) (\S+)@@", out_block, t)
left = re.findall(r"@@[A-Z]+[^@]*@@", t)
if left:
    raise SystemExit(f"unresolved placeholders: {left}")
open(os.path.join(HERE, "index.html"), "w").write(t)
print("index.html written,", len(t), "bytes")
