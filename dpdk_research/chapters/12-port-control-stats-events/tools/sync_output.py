#!/usr/bin/env python3
"""Keep chapter 12's page in sync with code/expected_output.txt.

    python3 -I tools/sync_output.py          # check only
    python3 -I tools/sync_output.py --write  # rewrite index.html + ch12-data.js

1. Every terminal block of index.html is re-cut from expected_output.txt
   (EAL start-up lines folded, log lines dimmed), and the script asserts
   that the '$' command of each failure-lab block matches its section.
2. Measured numbers quoted in the prose (<span data-m="key">) and in the
   widgets (ch12-data.js, read by ch12.js) are taken from the same run.
"""
import re, html, sys, os, json
D=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..') + '/'
H=open(D+'index.html').read()
E=open(D+'code/expected_output.txt').read().rstrip('\n').split('\n')

def find(pat, after=0):
    r=re.compile(pat)
    for k in range(after, len(E)):
        if r.search(E[k]): return k
    raise SystemExit('not found: '+pat)

def run_end(start):
    """index of last non-blank line of the run that starts at 'start'"""
    k=start+1
    while k < len(E) and not E[k].startswith(('$ ', '##########', 'leftover ')):
        k+=1
    k-=1
    while not E[k].strip(): k-=1
    return k

def rng(spat, epat=None, after=0, whole=False):
    s=find(spat, after)
    e=run_end(s) if (whole or epat is None) else find(epat, s)
    return s, e

EALSTART=re.compile(r'^EAL: (Detected |Multi-process socket|Selected IOVA)')
DIM=re.compile(r'^([A-Z][A-Z0-9_]*: |testpmd: |Warning)')
HL=re.compile(r'\[(event|alarm|uevent)\]|\[uevent\] callbacks')
OK=re.compile(r'-> OK, ports now|-> PASS$|-> no leak$')
ERR=re.compile(r'-> FAIL$')

def render(s, e, drop=None):
    out=[]; placed=False
    for l in E[s:e+1]:
        if EALSTART.search(l):
            if not placed:
                out.append('<span class="dim">(EAL start-up lines omitted)</span>'); placed=True
            continue
        if drop and re.search(drop, l): continue
        t=html.escape(l, quote=True).replace('&#x27;','&#x27;')
        if l.startswith('$ '):
            out.append('<span class="prompt">$ </span><span class="cmd">%s</span>' % t[2:])
        elif DIM.search(l): out.append('<span class="dim">%s</span>' % t)
        elif ERR.search(l): out.append('<span class="err">%s</span>' % t)
        elif OK.search(l): out.append('<span class="ok">%s</span>' % t)
        elif HL.search(l): out.append('<span class="hl">%s</span>' % t)
        else: out.append(t)
    return '\n'.join(out)

rr1=find(r'^\$ \./runtime_reconf .*ch12tap3$')
rr2=find(r'^\$ \./runtime_reconf .*--sloppy$')
qc=find(r'^\$ \./queue_ctl ')
spec=[ # (expected command/first line regex for check, range)
 ('./port_ctl', rng(r'^\$ \./port_ctl ', r'^\(numbers = counts')),
 ('Part 2', rng(r'^=== Part 2: net_tap walk-through', r'get_id_by_name\("rx_q0_errors"\)')),
 ('./events', rng(r'^\$ \./events ', whole=True)),
 ('./rxtx_latency', rng(r'^\$ \./rxtx_latency ', whole=True)),
 ('./queue_ctl', (qc, find(r'^=== Part B', qc)-2)),
 ('Part B', rng(r'^=== Part B', whole=True)),
 ('./runtime_reconf', (rr1, find(r'^  tap +stop\+configure', rr1))),
 ('=== Part 3: ordered teardown ===', rng(r'^=== Part 3: ordered teardown ===$', r'^\[stopped by SIGINT', rr1)),
 ('SLOPPY', rng(r'^=== Part 3: ordered teardown \(SLOPPY\)', r'^\[stopped by SIGINT', rr2)),
 ('--mode pool_dry', rng(r'^\$ \./failure_lab .*--mode pool_dry$', whole=True)),
 ('--mode tx_full', rng(r'^\$ \./failure_lab .*--mode tx_full$', whole=True)),
 ('--mode link_flap', rng(r'^\$ \./failure_lab .*--mode link_flap$', whole=True)),
 ('--mode reset', rng(r'^\$ \./failure_lab .*--mode reset$', whole=True)),
 ('./bonding_modes', rng(r'^\$ \./bonding_modes ', whole=True), r'Device with port_id=\d+ already stopped'),
 ('failsafe in testpmd', rng(r'^########## 7\. failsafe', r'^  none$')),
 ('NIC statistics', rng(r'NIC statistics for port 0', r'^tx_sub0_q0_bytes:')),
 ('./lsc_poll', rng(r'^\$ \./lsc_poll ', whole=True)),
 ('./drain_restart', rng(r'^\$ \./drain_restart ', whole=True)),
]
pat=re.compile(r'(<div class="terminal"[^>]*>\s*<div class="term-bar">.*?</div>\s*<pre>)(.*?)(</pre>)', re.S)
blocks=list(pat.finditer(H))
assert len(blocks)==len(spec), (len(blocks), len(spec))
newH=[]; last=0
for m,sp in zip(blocks, spec):
    key,(s,e)=sp[0],sp[1]
    drop=sp[2] if len(sp)>2 else None
    body=render(s,e,drop)
    first=html.unescape(re.sub(r'<[^>]+>','',body.split('\n')[0] if 'omitted' not in body.split('\n')[0] else body.split('\n')[1]))
    plain=html.unescape(re.sub(r'<[^>]+>','',body))
    assert key in plain.split('\n')[0] or key in first, (key, first)
    newH.append(H[last:m.start(2)]); newH.append(body); last=m.end(2)
newH.append(H[last:])
H2=''.join(newH)
# automated check: section heading before each terminal must agree with its '$' command
sec_expect={'pool-dry':'--mode pool_dry','tx-full':'--mode tx_full','link-flap':'--mode link_flap','reset':'--mode reset'}
for sid,cmd in sec_expect.items():
    a=H2.index('id="%s"'%sid); b=H2.index('<h3',a+5) if '<h3' in H2[a+5:] else len(H2)
    b=min(b, H2.index('<h2',a+5))
    seg=H2[a:b]
    cmds=re.findall(r'<span class="cmd">(.*?)</span>',seg)
    assert cmds and all(cmd in c for c in cmds), (sid, cmds)
    print('check ok:', sid, len(cmds), 'command(s)')

# ---------------- measured numbers ----------------
def grab(pat, after=0, grp=1):
    k=find(pat, after)
    return re.search(pat, E[k]).group(grp), k
def num(s):
    return float(s) if '.' in s else int(s)
M={}
M['lat_w2000'],_=grab(r'^ 2000 cycles +(\d+) cycles')
M['lat_w0'],_=grab(r'^    0 cycles +(\d+) cycles')
M['null_restart_us'],_=grab(r'^  null +stop\+configure.*median +([\d.]+) us', rr1)
M['tap_restart_us'],_=grab(r'^  tap +stop\+configure.*median +([\d.]+) us', rr1)
M['q1_stale'],_=grab(r'stopped tap queue returned (\d+) packets')
M['ring_drained'],_=grab(r'app ring drained: (\d+) mbufs', rr1)
M['loop_drained'],_=grab(r'loopback drained: (\d+) mbufs', rr1)
M['sloppy_fail'],_=grab(r'in_use_count = (\d+) -> FAIL', rr2)
k=find(r'^net_pcap, finite file')
for i,key in enumerate(['pool_recv','pool_ipk','pool_nombuf','pool_inuse']):
    M[key],_=grab(r'200 polls, app holds mbufs +(\d+) +(\d+) +(\d+) +(\d+)', k, i+1)
M['pool_after'],_=grab(r'app freed all, 20 more polls +(\d+)', k)
for i,key in enumerate(['drop_slow','drop_fast','drop_oerr','drop_app']):
    M[key],_=grab(r'^drop +(\d+) +(\d+) +(\d+) +(\d+)', 0, i+1)
for i,key in enumerate(['retry_slow','retry_fast','retry_loops','retry_stalls']):
    M[key],_=grab(r'^retry +(\d+) +(\d+) +\d+ +\d+ +(\d+)/(\d+)', 0, (1,2,3,4)[i])
for i,key in enumerate(['bp_slow','bp_fast']):
    M[key],_=grab(r'^back-pressure +(\d+) +(\d+)', 0, i+1)
tdown,k=grab(r'^ +([\d.]+) ms  operator: ip link set \S+ down')
tpoll,_=grab(r'^ +([\d.]+) ms  poll: link DOWN', k)
M['flap_detect_ms']='%.1f' % (float(tpoll)-float(tdown))
k=find(r'operator: ip link set \S+ up')
M['flap_oerr'],_=grab(r'poll: link UP .*oerrors \+(\d+)', k)
M['reset_ms'],_=grab(r'resumed after ([\d.]+) ms outage')
M['reset_pkts'],_=grab(r'forwarded (\d+) pkts in the 50 ms after recovery')
M['bond_oerr'],_=grab(r'primary link down \(not noticed\).*oerrors: member0 (\d+)')
M['fs_rx'],_=grab(r'^rx_good_packets: (\d+)')
M['fs_tx'],_=grab(r'^tx_good_packets: (\d+)')
F={k:(format(num(v),',') if isinstance(num(v),int) else v) for k,v in M.items()}
F['reset_pkts_M']='%.2f M' % (int(M['reset_pkts'])/1e6)
def sub(m):
    key=m.group(2)
    if key not in F: raise SystemExit('unknown data-m key '+key)
    return m.group(1)+F[key]+m.group(3)
H2,nsub=re.subn(r'(<span data-m="(\w+)">)[^<]*(</span>)', sub, H2)
print('prose numbers filled:', nsub)
js='/* Generated by tools/sync_output.py from code/expected_output.txt. Do not edit. */\nwindow.CH12_DATA = ' + json.dumps({'raw':{k:num(v) for k,v in M.items()},'fmt':F}, indent=1) + ';\n'
if '--write' in sys.argv:
    open(D+'index.html','w').write(H2)
    open(D+'ch12-data.js','w').write(js)
    print('written index.html and ch12-data.js')
else:
    old=open(D+'index.html').read()
    print('index.html in sync' if old==H2 else 'index.html OUT OF SYNC (run with --write)')
