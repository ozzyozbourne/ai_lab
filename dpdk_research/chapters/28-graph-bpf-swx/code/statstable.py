#!/usr/bin/env python3
"""lasttable.py LOG - print a stats-printing app's log with ANSI/screen-clear
codes removed, keeping every ordinary line but only the FIRST non-empty
node-stats table (l3fwd-graph and dpdk-graph redraw it every second)."""
import re
import sys

text = re.sub(r'\x1b\[[0-9;]*[A-Za-z]', '', open(sys.argv[1], errors='replace').read())
lines = [l for l in text.splitlines() if l.strip()]
out, tables, cur = [], [], None
for i, l in enumerate(lines):
    is_tab = l.startswith('+--') or l.startswith('|')
    starts = l.startswith('+--') and i + 1 < len(lines) and lines[i + 1].startswith('|Node')
    if starts:
        cur = [l]
        tables.append(cur)
        if 'TABLE' not in out:
            out.append('TABLE')
    elif is_tab and cur is not None:
        cur.append(l)
    else:
        cur = None
        out.append(l)
rows = [t for t in tables if any(r.startswith('|') and not r.startswith('|Node') for r in t)]
for l in out:
    if l == 'TABLE':
        if rows:
            print('(first non-empty one of %d stats tables printed once a second; objs/call and cycles/call are per interval)' % len(tables))
            print('\n'.join(rows[0]))
    else:
        print(l)
