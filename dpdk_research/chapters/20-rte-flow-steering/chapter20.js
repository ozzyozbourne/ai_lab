/* Chapter 20 widgets: mask stepper, rule builder, indirect COUNT,
 * sync vs async insertion, e-switch model. Vanilla JS on CourseJS. */
(function () {
  'use strict';

  function ip2n(s) {
    var p = String(s).trim().split('.');
    if (p.length !== 4) return NaN;
    var n = 0;
    for (var i = 0; i < 4; i++) {
      var v = Number(p[i]);
      if (!/^\d+$/.test(p[i]) || v > 255) return NaN;
      n = n * 256 + v;
    }
    return n >>> 0;
  }
  function n2ip(n) {
    n = n >>> 0;
    return [n >>> 24, (n >>> 16) & 255, (n >>> 8) & 255, n & 255].join('.');
  }
  function esc(s) {
    return String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
  }

  /* ================================================================
   * Widget 1: spec / mask / last, byte by byte (predict, then step)
   * ================================================================ */
  function maskStepper() {
    var root = document.getElementById('w-mask');
    if (!root) return;
    var S = CourseJS.svg;
    var svg = root.querySelector('svg');
    var rows = ['packet', 'spec', 'mask', 'last', 'packet & mask', 'spec & mask', 'result'];
    var cells = [], labels = [];
    var X0 = 150, CW = 66, RH = 30, Y0 = 34;
    S.text(svg, X0 + 2 * CW, 16, 'ipv4 hdr.src_addr', 'svg-label center bold small');
    S.text(svg, X0 + 6 * CW, 16, 'ipv4 hdr.dst_addr', 'svg-label center bold small');
    S.line(svg, X0 + 4 * CW, 22, X0 + 4 * CW, Y0 + rows.length * RH);
    for (var r = 0; r < rows.length; r++) {
      labels.push(S.text(svg, 8, Y0 + r * RH + RH / 2, rows[r], 'svg-label small'));
      cells.push([]);
      for (var c = 0; c < 8; c++) {
        var g = S.group(svg, 'svg-fade');
        var rect = S.rect(g, X0 + c * CW + 3, Y0 + r * RH + 3, CW - 6, RH - 6, 'svg-box c7');
        var t = S.text(g, X0 + c * CW + CW / 2, Y0 + r * RH + RH / 2, '', 'svg-label center mono');
        cells[r].push({ g: g, rect: rect, t: t });
      }
    }
    function bytes(n) { return [n >>> 24, (n >>> 16) & 255, (n >>> 8) & 255, n & 255]; }
    function hex(b) { return b < 16 ? '0' + b.toString(16) : b.toString(16); }

    function draw(d) {
      var pkt = bytes(d.src).concat(bytes(d.dst));
      var spec = bytes(d.sSrc).concat(bytes(d.sDst));
      var mask = d.mask ? bytes(d.mask[0]).concat(bytes(d.mask[1])) : null;
      var last = d.last ? bytes(d.last[0]).concat(bytes(d.last[1])) : null;
      var vals = [pkt, spec, mask, last, null, null, null];
      var pm = [], sm = [], lm = [];
      for (var i = 0; i < 8; i++) {
        pm.push(mask ? pkt[i] & mask[i] : 0);
        sm.push(mask ? spec[i] & mask[i] : 0);
        lm.push(mask && last ? last[i] & mask[i] : 0);
      }
      vals[4] = pm; vals[5] = sm;
      var ok = [];
      if (d.cmp) {
        if (last) {
          /* range on the field group: compare 4-byte halves numerically */
          for (var h = 0; h < 2; h++) {
            var P = 0, Sv = 0, L = 0;
            for (var k = 0; k < 4; k++) { P = P * 256 + pm[h * 4 + k]; Sv = Sv * 256 + sm[h * 4 + k]; L = L * 256 + lm[h * 4 + k]; }
            var inR = (L === 0 || L === Sv) ? P === Sv : (P >= Sv && P <= L);
            for (var k2 = 0; k2 < 4; k2++) ok[h * 4 + k2] = inR;
          }
        } else {
          for (var j = 0; j < 8; j++) ok.push(pm[j] === sm[j]);
        }
      }
      for (var r = 0; r < rows.length; r++) {
        for (var c = 0; c < 8; c++) {
          var cell = cells[r][c], v = vals[r];
          var txt = '', cls = 'svg-box c7';
          if (r === 6) {
            if (d.cmp) { txt = ok[c] ? 'ok' : 'differ'; cls = ok[c] ? 'svg-box c2' : 'svg-box c4'; }
          } else if (v) {
            txt = r === 2 || r >= 4 ? hex(v[c]) : String(v[c]);
            if (r === 2) cls = v[c] ? 'svg-box c5' : 'svg-box ghost';
            else if (r >= 4) cls = d.cmp ? 'svg-box c1' : 'svg-box ghost';
            else if (r === 3) cls = 'svg-box c3';
            else cls = r === 0 ? 'svg-box c3' : 'svg-box c1';
            if (r >= 4 && !d.cmp) txt = '';
          } else if (r === 2) { txt = '?'; cls = 'svg-box ghost'; }
          else if (r === 3) { txt = ''; cls = 'svg-box ghost'; }
          cell.rect.setAttribute('class', cls);
          cell.t.textContent = txt;
        }
      }
      var res = root.querySelector('.mask-verdict');
      if (res) {
        if (!d.cmp) res.textContent = 'verdict: (not compared yet)';
        else res.textContent = 'verdict: ' + (ok.every(Boolean) ? 'MATCH, the rule fires' : 'NO MATCH, the rule is skipped');
      }
    }
    var base = function () {
      return { src: ip2n('10.20.0.1'), dst: ip2n('10.20.0.2'), sSrc: ip2n('10.20.0.1'), sDst: 0, mask: null, last: null, cmp: false };
    };
    new CourseJS.Stepper(root, {
      reset: function (ctx) { ctx.data = base(); },
      steps: [
        { caption: 'Rule: <code>eth / ipv4 src spec 10.20.0.1 / end</code> (in C: <code>.spec = &amp;ip</code>, <code>.mask = NULL</code>). Packet: 10.20.0.1 &rarr; 10.20.0.2.' },
        { caption: 'No mask was given, so the PMD uses the default mask <code>rte_flow_item_ipv4_mask</code>: <b>both</b> addresses all ones. The spec&apos;s dst is 0.0.0.0 because we never set it.',
          run: function (ctx) { ctx.data.mask = [0xffffffff, 0xffffffff]; } },
        { caption: 'Masked compare, byte by byte: (packet &amp; mask) must equal (spec &amp; mask).',
          run: function (ctx) { ctx.data.cmp = true; },
          predict: { question: 'Does the packet from 10.20.0.1 match this rule?', options: ['Yes, the source is right', 'No'], answer: 1,
            explain: 'The default mask also covers dst_addr, and the spec has dst 0.0.0.0, so 10.20.0.2 differs. This is why flow_steer_sw&apos;s "src-only-no-mask" rule has 0 hits.' } },
        { caption: 'Fix: give an explicit mask that covers only the source (<code>src is 10.20.0.1</code> in testpmd, or <code>.mask = &amp;src_only</code> in C).',
          run: function (ctx) { ctx.data.mask = [0xffffffff, 0]; },
          predict: { question: 'With mask src = 255.255.255.255, dst = 0: match?', options: ['Yes', 'No'], answer: 0,
            explain: 'Masked-out bytes are 00 on both sides, so only the source decides.' } },
        { caption: 'A prefix: mask 255.255.255.0 (<code>src prefix 24</code>). Now any 10.20.0.x source matches, like a /24 route.',
          run: function (ctx) { ctx.data.mask = [0xffffff00, 0]; ctx.data.src = ip2n('10.20.0.66'); } },
        { caption: 'A range: spec 10.20.0.1, last 10.20.0.9 (<code>src spec 10.20.0.1 src last 10.20.0.9 src mask 255.255.255.255</code>). The mask applies to spec AND last.',
          run: function (ctx) { ctx.data.mask = [0xffffffff, 0]; ctx.data.last = [ip2n('10.20.0.9'), 0]; ctx.data.src = ip2n('10.20.0.66'); },
          predict: { question: 'Packet source 10.20.0.66, range .1 to .9: match?', options: ['Yes', 'No'], answer: 1,
            explain: '66 &gt; 9. Ranges are allowed by rte_flow but many PMDs (tap included: "item not supported") refuse them, because TC flower has no ranges.' } },
        { caption: 'Packet source 10.20.0.5 falls inside the range: the rule fires.',
          run: function (ctx) { ctx.data.src = ip2n('10.20.0.5'); } }
      ],
      onStep: function (i, ctx) { draw(ctx.data); }
    });
  }

  /* ================================================================
   * The rte_flow model used by the rule builder (testpmd-like syntax)
   * ================================================================ */
  var NQ = 4;
  var FIELDS = {
    eth:   { type: { bits: 16 } },
    vlan:  { vid: { bits: 12 } },
    ipv4:  { src: { bits: 32, ip: true, dflt: true }, dst: { bits: 32, ip: true, dflt: true },
             proto: { bits: 8 }, ttl: { bits: 8 } },
    udp:   { src: { bits: 16, dflt: true }, dst: { bits: 16, dflt: true } },
    tcp:   { src: { bits: 16, dflt: true }, dst: { bits: 16, dflt: true } },
    vxlan: { vni: { bits: 24, dflt: true } }
  };
  /* eth's default mask is dst+src MAC; packets here all use the same MACs
   * and specs never set them, so we model it as "default mask includes
   * fields the spec leaves at 0": an eth 'spec' without mask never matches. */
  var ETH_DEFAULT_TRAP = true;

  function fullMask(bits) { return bits >= 32 ? 0xffffffff : ((1 << bits) - 1) >>> 0; }
  function parseVal(str, f) {
    if (f.ip) return ip2n(str);
    if (!/^(0x[0-9a-f]+|\d+)$/i.test(str)) return NaN;
    var v = Number(str);
    return v > fullMask(f.bits) ? NaN : v >>> 0;
  }

  /* Parse "eth / ipv4 src is 1.2.3.4 / udp dst spec 6000 dst last 6009 dst mask 0xffff" */
  function parsePattern(text) {
    var parts = text.split('/').map(function (s) { return s.trim(); }).filter(function (s) { return s.length; });
    var items = [];
    for (var i = 0; i < parts.length; i++) {
      var tok = parts[i].split(/\s+/);
      var type = tok[0].toLowerCase();
      if (type === 'end') break;
      var it = { type: type, spec: {}, last: {}, mask: {}, explicitMask: false, hasSpec: false, text: parts[i] };
      if (!FIELDS[type]) return { error: { idx: i, type: 'ITEM', msg: 'unknown item "' + type + '"' }, items: items };
      for (var k = 1; k < tok.length; k += 3) {
        var fname = tok[k], op = tok[k + 1], val = tok[k + 2];
        var f = FIELDS[type][fname];
        if (!f) return { error: { idx: i, type: 'ITEM', msg: type + ' has no field "' + fname + '"' }, items: items };
        if (['is', 'spec', 'last', 'mask', 'prefix'].indexOf(op) < 0 || val === undefined)
          return { error: { idx: i, type: 'ITEM', msg: 'expected "' + fname + ' is|spec|last|mask|prefix VALUE"' }, items: items };
        var v;
        if (op === 'prefix') {
          var n = Number(val);
          if (!(n >= 0 && n <= f.bits)) return { error: { idx: i, type: 'ITEM_MASK', msg: 'bad prefix ' + val }, items: items };
          v = n === 0 ? 0 : (fullMask(f.bits) & ~((1 << (f.bits - n)) - 1 >>> 0)) >>> 0;
          if (f.bits === 32 && n === 32) v = 0xffffffff;
          if (f.bits === 32 && n < 32) v = (0xffffffff << (32 - n)) >>> 0;
        } else {
          v = parseVal(val, f);
          if (isNaN(v)) return { error: { idx: i, type: 'ITEM_SPEC', msg: 'bad value "' + val + '" for ' + fname }, items: items };
        }
        if (op === 'is') { it.spec[fname] = v; it.mask[fname] = fullMask(f.bits); it.explicitMask = true; it.hasSpec = true; }
        else if (op === 'spec') { it.spec[fname] = v; it.hasSpec = true; }
        else if (op === 'last') { it.last[fname] = v; it.hasLast = true; }
        else { it.mask[fname] = v; it.explicitMask = true; }
      }
      if (!it.hasSpec && (it.explicitMask || it.hasLast))
        return { error: { idx: i, type: 'ITEM', msg: 'mask or last without spec' }, items: items };
      items.push(it);
    }
    return { items: items };
  }

  function parseActions(text) {
    var parts = text.split('/').map(function (s) { return s.trim(); }).filter(function (s) { return s.length; });
    var acts = [];
    for (var i = 0; i < parts.length; i++) {
      var t = parts[i].split(/\s+/), a = { type: t[0].toLowerCase() };
      if (a.type === 'end') break;
      if (a.type === 'queue') {
        if (t[1] !== 'index' || !/^\d+$/.test(t[2] || '')) return { error: { idx: i, type: 'ACTION_CONF', msg: 'use "queue index N"' } };
        a.q = Number(t[2]);
        if (a.q >= NQ) return { error: { idx: i, type: 'ACTION', msg: 'queue index out of range (' + NQ + ' queues)' } };
      } else if (a.type === 'rss') {
        a.queues = [];
        for (var k = 1; k < t.length; k++) {
          if (t[k] === 'queues' || t[k] === 'end') continue;
          if (t[k] === 'level') { a.level = Number(t[++k]); continue; }
          var q = Number(t[k]);
          if (!(q >= 0 && q < NQ)) return { error: { idx: i, type: 'ACTION_CONF', msg: 'bad rss queue "' + t[k] + '"' } };
          a.queues.push(q);
        }
        if (!a.queues.length) a.queues = [0, 1, 2, 3];
      } else if (a.type === 'mark') {
        if (t[1] !== 'id' || !/^\d+$/.test(t[2] || '')) return { error: { idx: i, type: 'ACTION_CONF', msg: 'use "mark id N"' } };
        a.id = Number(t[2]);
      } else if (a.type === 'jump') {
        if (t[1] !== 'group' || !/^\d+$/.test(t[2] || '')) return { error: { idx: i, type: 'ACTION_CONF', msg: 'use "jump group N"' } };
        a.group = Number(t[2]);
        if (a.group > 1) return { error: { idx: i, type: 'ACTION_CONF', msg: 'this widget draws groups 0 and 1 only' } };
      } else if (['drop', 'count', 'passthru', 'flag'].indexOf(a.type) < 0) {
        return { error: { idx: i, type: 'ACTION', msg: 'action "' + a.type + '" not supported here' } };
      }
      acts.push(a);
    }
    var fates = acts.filter(function (a) { return ['queue', 'rss', 'drop', 'jump', 'passthru'].indexOf(a.type) >= 0; });
    if (fates.length > 1) return { error: { idx: acts.indexOf(fates[1]), type: 'ACTION', msg: 'more than one fate action' } };
    if (fates.length === 0) return { error: { idx: 0, type: 'ACTION_NUM', msg: 'no fate action: behaviour is undefined, add passthru' } };
    return { acts: acts };
  }

  /* What net_tap's validate() would say (drivers/net/tap/tap_flow.c) */
  function tapCheck(rule) {
    if (rule.group > 15) return { type: 'ATTR_GROUP', msg: 'group value too big: cannot exceed 15' };
    var next = { '': ['eth'], eth: ['vlan', 'ipv4', 'ipv6'], vlan: ['ipv4', 'ipv6'], ipv4: ['udp', 'tcp'], ipv6: ['udp', 'tcp'] };
    var prev = '';
    for (var i = 0; i < rule.items.length; i++) {
      var it = rule.items[i];
      if ((next[prev] || []).indexOf(it.type) < 0 || it.hasLast) return { idx: i, type: 'ITEM', msg: 'item not supported', where: 'pattern' };
      if (it.type === 'ipv4' && (it.mask.ttl || it.spec.ttl)) return { idx: i, type: 'ITEM', msg: 'item not supported', where: 'pattern' };
      prev = it.type;
    }
    for (var j = 0; j < rule.acts.length; j++) {
      var a = rule.acts[j];
      if (['queue', 'drop', 'passthru'].indexOf(a.type) < 0) return { idx: j, type: 'ACTION', msg: 'action not supported', where: 'actions' };
    }
    return null;
  }

  var PKTS = [
    { name: 'udp 5001',        l: { eth: { type: 0x0800 }, ipv4: { src: ip2n('10.20.0.1'), dst: ip2n('10.20.0.2'), proto: 17, ttl: 64 }, udp: { src: 40000, dst: 5001 } } },
    { name: 'udp 5002',        l: { eth: { type: 0x0800 }, ipv4: { src: ip2n('10.20.0.1'), dst: ip2n('10.20.0.2'), proto: 17, ttl: 64 }, udp: { src: 41000, dst: 5002 } } },
    { name: 'udp 6003',        l: { eth: { type: 0x0800 }, ipv4: { src: ip2n('10.20.0.1'), dst: ip2n('10.20.0.2'), proto: 17, ttl: 64 }, udp: { src: 42001, dst: 6003 } } },
    { name: 'udp 6010',        l: { eth: { type: 0x0800 }, ipv4: { src: ip2n('10.20.0.1'), dst: ip2n('10.20.0.2'), proto: 17, ttl: 64 }, udp: { src: 42100, dst: 6010 } } },
    { name: 'vxlan vni 100',   l: { eth: { type: 0x0800 }, ipv4: { src: ip2n('10.20.0.1'), dst: ip2n('10.20.0.2'), proto: 17, ttl: 64 }, udp: { src: 43000, dst: 4789 }, vxlan: { vni: 100 } } },
    { name: 'tcp 80',          l: { eth: { type: 0x0800 }, ipv4: { src: ip2n('10.20.0.1'), dst: ip2n('10.20.0.2'), proto: 6, ttl: 64 }, tcp: { src: 44000, dst: 80 } } },
    { name: 'tcp 22',          l: { eth: { type: 0x0800 }, ipv4: { src: ip2n('10.20.0.1'), dst: ip2n('10.20.0.2'), proto: 6, ttl: 64 }, tcp: { src: 45000, dst: 22 } } },
    { name: 'udp from .66',    l: { eth: { type: 0x0800 }, ipv4: { src: ip2n('10.20.0.66'), dst: ip2n('10.20.0.2'), proto: 17, ttl: 64 }, udp: { src: 46000, dst: 5001 } } },
    { name: 'udp 7000',        l: { eth: { type: 0x0800 }, ipv4: { src: ip2n('10.20.0.1'), dst: ip2n('10.20.0.2'), proto: 17, ttl: 64 }, udp: { src: 47000, dst: 7000 } } },
    { name: 'arp',             l: { eth: { type: 0x0806 } } }
  ];
  PKTS.forEach(function (p) {
    p.order = ['eth', 'ipv4', 'udp', 'tcp', 'vxlan'].filter(function (k) { return p.l[k]; });
  });
  function pktHash(p) {
    var s = 0, ip = p.l.ipv4, l4 = p.l.udp || p.l.tcp;
    if (!ip) return 0;
    s = (ip.src ^ ip.dst ^ (l4 ? (l4.src * 31 + l4.dst) : 0)) >>> 0;
    s = Math.imul(s ^ (s >>> 16), 0x45d9f3b) >>> 0;
    return (s ^ (s >>> 13)) >>> 0;
  }

  function matchItem(it, layerType, layer) {
    if (it.type !== layerType) return false;
    if (!it.hasSpec) return true;
    var fdefs = FIELDS[it.type];
    if (it.type === 'eth' && !it.explicitMask && ETH_DEFAULT_TRAP) return false;
    for (var f in fdefs) {
      var m = it.explicitMask ? (it.mask[f] || 0) : (fdefs[f].dflt ? fullMask(fdefs[f].bits) : 0);
      if (!m) continue;
      var pv = ((layer[f] || 0) & m) >>> 0, sv = ((it.spec[f] || 0) & m) >>> 0;
      var lv = it.last[f] !== undefined ? ((it.last[f] & m) >>> 0) : 0;
      if (lv && lv !== sv) { if (pv < sv || pv > lv) return false; }
      else if (pv !== sv) return false;
    }
    return true;
  }
  function matchPattern(items, p) {
    if (items.length > p.order.length) return false;
    for (var i = 0; i < items.length; i++)
      if (!matchItem(items[i], p.order[i], p.l[p.order[i]])) return false;
    return true;
  }

  /* ================================================================
   * Widget 2: the rule builder
   * ================================================================ */
  function ruleBuilder() {
    var root = document.getElementById('w-builder');
    if (!root) return;
    var S = CourseJS.svg;
    var svg = root.querySelector('svg');
    var tbody = root.querySelector('tbody');
    var msg = root.querySelector('.w-msg');
    var isoBox = root.querySelector('#rb-isolate');
    var tapBox = root.querySelector('#rb-tap');
    var sel = root.querySelector('#rb-pkt');
    var presetSel = root.querySelector('#rb-preset');

    var PRESETS = {
      demo: [
        [0, 0, 'eth / ipv4 src is 10.20.0.66', 'count / drop'],
        [0, 1, 'eth / ipv4 / udp dst is 5001', 'count / queue index 0'],
        [0, 1, 'eth / ipv4 / udp dst is 5002', 'queue index 1'],
        [0, 1, 'eth / ipv4 / udp dst spec 6000 dst last 6009 dst mask 0xffff', 'rss queues 2 3 end'],
        [0, 1, 'eth / ipv4 / udp dst is 4789 / vxlan', 'mark id 4789 / queue index 3'],
        [0, 2, 'eth / ipv4 / tcp', 'jump group 1'],
        [1, 0, 'eth / ipv4 / tcp dst is 80', 'mark id 80 / queue index 2'],
        [1, 1, 'eth', 'queue index 0']
      ],
      trap: [
        [0, 0, 'eth / ipv4 src spec 10.20.0.1', 'count / queue index 3'],
        [0, 0, 'eth / ipv4 / udp dst spec 5001', 'count / queue index 2'],
        [0, 1, 'eth / ipv4 / udp dst is 5001', 'count / queue index 0']
      ],
      overlap: [
        [0, 1, 'eth / ipv4 / tcp', 'queue index 1'],
        [0, 1, 'eth / ipv4 / tcp dst is 80', 'queue index 2']
      ],
      tap: [
        [0, 0, 'eth / ipv4 / udp dst is 5001', 'queue index 0'],
        [0, 0, 'eth / ipv4 / udp dst is 5002', 'queue index 1'],
        [0, 1, 'eth / ipv4 src is 10.20.0.66', 'drop']
      ]
    };
    var rules = [];
    var qCount = [0, 0, 0, 0], dropCount = 0, rssCount = 0, busy = false;
    /* run token: load() and resetCounts() bump it, which cancels any
       packet (and any 'Send all' sequence) that is still in flight */
    var gen = 0;

    /* ---- SVG layout ---- */
    var src = S.box(svg, 8, 105, 92, 40, 'Rx packet', 'c3');
    var g0 = S.box(svg, 150, 30, 190, 80, '', 'c5');
    var g1 = S.box(svg, 150, 150, 190, 80, '', 'c5');
    S.text(svg, 245, 46, 'group 0', 'svg-label center bold');
    S.text(svg, 245, 166, 'group 1 (via JUMP)', 'svg-label center bold');
    var g0r = S.text(svg, 245, 80, '', 'svg-label center small mono');
    var g1r = S.text(svg, 245, 200, '', 'svg-label center small mono');
    var rssBox = S.box(svg, 395, 92, 120, 66, '', 'c1');
    S.text(svg, 455, 112, 'miss:', 'svg-label center small');
    var rssLbl = S.text(svg, 455, 132, 'port RSS', 'svg-label center bold small');
    var rssCnt = S.text(svg, 455, 149, '0', 'svg-label center small mono');
    var qBoxes = [], qLbls = [];
    for (var q = 0; q < NQ; q++) {
      qBoxes.push(S.box(svg, 580, 10 + q * 50, 120, 38, '', 'c2'));
      qLbls.push(S.text(svg, 640, 29 + q * 50, 'queue ' + q + ': 0', 'svg-label center small mono'));
    }
    var dropBox = S.box(svg, 580, 214, 120, 30, '', 'c4');
    var dropLbl = S.text(svg, 640, 229, 'DROP: 0', 'svg-label center small mono');
    S.arrow(svg, 100, 125, 146, 80, 'c7');
    var layer = S.group(svg);

    function compile(r) {
      r.err = null;
      var p = parsePattern(r.pattern);
      if (p.error) { r.err = p.error; r.err.where = 'pattern'; r.items = null; return; }
      var a = parseActions(r.actions);
      if (a.error) { r.err = a.error; r.err.where = 'actions'; r.items = null; return; }
      r.items = p.items; r.acts = a.acts;
      if (tapBox.checked) {
        var e = tapCheck(r);
        if (e) { r.err = e; r.err.tap = true; }
      }
    }
    function sorted() {
      return rules.map(function (r, i) { return { r: r, i: i }; })
        .filter(function (x) { return x.r.items && !x.r.err; })
        .sort(function (a, b) { return a.r.group - b.r.group || a.r.prio - b.r.prio || a.i - b.i; });
    }
    function classify(p) {
      var steps = [], group = 0, hops = 0, mark = null;
      var list = sorted();
      outer:
      while (hops < 4) {
        for (var k = 0; k < list.length; k++) {
          var r = list[k].r;
          if (r.group !== group || !matchPattern(r.items, p)) continue;
          steps.push({ group: group, rule: list[k].i });
          for (var j = 0; j < r.acts.length; j++) {
            var a = r.acts[j];
            if (a.type === 'count') r.hits++;
            else if (a.type === 'mark') mark = a.id;
            else if (a.type === 'flag') mark = mark === null ? 'flag' : mark;
            else if (a.type === 'queue') return { steps: steps, fate: 'q', q: a.q, mark: mark };
            else if (a.type === 'rss') return { steps: steps, fate: 'q', q: a.queues[pktHash(p) % a.queues.length], mark: mark, rss: true };
            else if (a.type === 'drop') return { steps: steps, fate: 'drop', mark: mark };
            else if (a.type === 'jump') { group = a.group; hops++; continue outer; }
          }
        }
        break; /* no terminating rule matched in this group: a miss.
                  SIMPLIFICATION: a miss in group 1 (after a JUMP) is
                  undefined / device-specific in rte_flow (flow_offload.rst,
                  Action: JUMP); this model treats it like a group-0 miss. */
      }
      steps.push({ group: group, rule: null });
      if (isoBox.checked) return { steps: steps, fate: 'drop', miss: true, mark: mark };
      return { steps: steps, fate: 'q', q: pktHash(p) % NQ, miss: true, mark: mark };
    }

    function render() {
      tbody.innerHTML = '';
      rules.forEach(function (r, i) {
        compile(r);
        var tr = document.createElement('tr');
        tr.dataset.idx = i;
        var status = r.err ? '<span class="rb-err">' + (r.err.tap ? 'tap: ' : '') + esc(r.err.type) +
          (r.err.idx !== undefined ? ' ' + r.err.where + '[' + r.err.idx + ']' : '') + ': ' + esc(r.err.msg) + '</span>' : '<span class="rb-ok">valid</span>';
        tr.innerHTML =
          '<td class="num">' + i + '</td>' +
          '<td><input class="rb-num" data-k="group" type="number" min="0" max="16" value="' + r.group + '" aria-label="group"></td>' +
          '<td><input class="rb-num" data-k="prio" type="number" min="0" max="7" value="' + r.prio + '" aria-label="priority"></td>' +
          '<td><input class="rb-txt" data-k="pattern" value="' + esc(r.pattern) + '" aria-label="pattern"><div class="rb-status">' + status + '</div></td>' +
          '<td><input class="rb-txt" data-k="actions" value="' + esc(r.actions) + '" aria-label="actions"></td>' +
          '<td class="num rb-hits">' + r.hits + '</td>' +
          '<td><button class="btn small rb-del" type="button" aria-label="delete rule">&times;</button></td>';
        if (r.err) tr.classList.add('rb-bad');
        tbody.appendChild(tr);
      });
      var n0 = rules.filter(function (r) { return r.group === 0 && !r.err; }).length;
      var n1 = rules.filter(function (r) { return r.group === 1 && !r.err; }).length;
      g0r.textContent = n0 + ' valid rule(s)';
      g1r.textContent = n1 + ' valid rule(s)';
      rssLbl.textContent = isoBox.checked ? 'ISOLATE: drop' : 'port RSS';
      rssBox.rect.setAttribute('class', isoBox.checked ? 'svg-box c4 dashed' : 'svg-box c1');
    }
    function updateCounts() {
      for (var q = 0; q < NQ; q++) qLbls[q].textContent = 'queue ' + q + ': ' + qCount[q];
      dropLbl.textContent = 'DROP: ' + dropCount;
      rssCnt.textContent = String(rssCount);
      CourseJS.$$('tr', tbody).forEach(function (tr) {
        var r = rules[Number(tr.dataset.idx)];
        var hasCount = r.acts && r.acts.some(function (a) { return a.type === 'count'; });
        tr.querySelector('.rb-hits').textContent = hasCount ? String(r.hits) : 'no COUNT';
      });
    }
    function highlightRow(i) {
      CourseJS.$$('tr', tbody).forEach(function (tr) {
        tr.classList.toggle('rb-hit', Number(tr.dataset.idx) === i);
      });
    }

    function animate(p, done) {
      var res = classify(p);
      var pk = S.packet(layer, 54, 125, 30, 16, 'c3', '');
      var pts = [[54, 125]];
      var text = [];
      res.steps.forEach(function (s) {
        pts.push(s.group === 0 ? [245, 62] : [245, 182]);
        text.push(s.rule === null ?
          'g' + s.group + ': no rule matched' + (s.group > 0 ? ' (miss after JUMP: undefined in rte_flow, this model uses the port default)' : '') :
          'g' + s.group + ': rule #' + s.rule);
      });
      if (res.miss && !isoBox.checked) pts.push([455, 125]);
      if (res.miss && isoBox.checked) pts.push([455, 125]);
      if (res.fate === 'q') pts.push([640, 29 + res.q * 50]);
      else pts.push([640, 229]);
      var fateTxt = res.fate === 'drop' ? (res.miss ? 'dropped (isolate: no rule asked for it)' : 'DROP') :
        (res.miss ? 'RSS to queue ' + res.q : (res.rss ? 'rule RSS to queue ' + res.q : 'queue ' + res.q));
      if (res.mark !== null) { pk.label.textContent = 'm' + res.mark; fateTxt += ', mark ' + res.mark; }
      msg.innerHTML = '<b>' + esc(p.name) + '</b>: ' + esc(text.join(' → ')) + ' → <b>' + esc(fateTxt) + '</b>';
      var seg = 0, myGen = gen;
      function drop() { if (pk.parentNode) pk.parentNode.removeChild(pk); }
      function hop() {
        if (myGen !== gen) { drop(); return; }   /* cancelled: no count, no done() */
        if (seg >= pts.length - 1) {
          if (res.fate === 'q') qCount[res.q]++; else dropCount++;
          if (res.miss) rssCount++;
          updateCounts();
          pk.body.setAttribute('class', 'svg-packet ' + (res.fate === 'drop' ? 'dropped' : 'c2'));
          setTimeout(function () { drop(); if (myGen !== gen) return; highlightRow(-1); done && done(); }, 350);
          return;
        }
        var a = pts[seg], b = pts[seg + 1];
        var st = res.steps[seg];
        highlightRow(st && st.rule !== null && st.rule !== undefined ? st.rule : -1);
        CourseJS.tween({ from: { x: a[0], y: a[1] }, to: { x: b[0], y: b[1] }, duration: 420,
          onUpdate: function (v) { S.moveTo(pk, v.x, v.y); },
          onDone: function () { seg++; setTimeout(hop, 160); } });
      }
      hop();
    }
    function busyMsg() {
      msg.textContent = 'A packet is still in flight: wait for it, or press Reset counters to cancel.';
    }
    function sendOne(i, done) {
      if (busy) { busyMsg(); return; }
      busy = true;
      animate(PKTS[i], function () { busy = false; done && done(); });
    }
    function sendAll() {
      if (busy) { busyMsg(); return; }
      var i = 0;
      (function next() { if (i < PKTS.length) sendOne(i++, next); })();
    }
    function load(name) {
      rules = PRESETS[name].map(function (x) { return { group: x[0], prio: x[1], pattern: x[2], actions: x[3], hits: 0 }; });
      resetCounts();
    }
    function resetCounts() {
      gen++; busy = false; S.clear(layer); highlightRow(-1);
      qCount = [0, 0, 0, 0]; dropCount = 0; rssCount = 0;
      rules.forEach(function (r) { r.hits = 0; });
      render(); updateCounts();
      msg.textContent = 'Pick a packet and press Send, or Send all. Edit any pattern or action and press Enter.';
    }

    PKTS.forEach(function (p, i) {
      var o = document.createElement('option'); o.value = i; o.textContent = p.name; sel.appendChild(o);
    });
    root.querySelector('#rb-send').addEventListener('click', function () {
      sendOne(Number(sel.value), function () { sel.value = String((Number(sel.value) + 1) % PKTS.length); });
    });
    root.querySelector('#rb-all').addEventListener('click', sendAll);
    root.querySelector('#rb-reset').addEventListener('click', resetCounts);
    root.querySelector('#rb-add').addEventListener('click', function () {
      rules.push({ group: 0, prio: 3, pattern: 'eth / ipv4 / udp dst is 7000', actions: 'count / queue index 3', hits: 0 });
      render(); updateCounts();
    });
    presetSel.addEventListener('change', function () { load(presetSel.value); });
    isoBox.addEventListener('change', function () { render(); updateCounts(); });
    tapBox.addEventListener('change', function () { render(); updateCounts(); });
    tbody.addEventListener('change', function (e) {
      var t = e.target, tr = t.closest('tr');
      if (!tr || !t.dataset.k) return;
      var r = rules[Number(tr.dataset.idx)];
      r[t.dataset.k] = t.type === 'number' ? Math.max(0, Number(t.value) || 0) : t.value;
      render(); updateCounts();
    });
    tbody.addEventListener('click', function (e) {
      if (!e.target.classList.contains('rb-del')) return;
      rules.splice(Number(e.target.closest('tr').dataset.idx), 1);
      render(); updateCounts();
    });
    load('demo');
  }

  /* ================================================================
   * Widget 3: one indirect COUNT (and one indirect QUEUE) shared by 3 rules
   * ================================================================ */
  function indirectCount() {
    var root = document.getElementById('w-indirect');
    if (!root) return;
    var S = CourseJS.svg;
    var svg = root.querySelector('svg');
    var ruleY = [40, 110, 180];
    var names = ['udp dst 5001', 'udp dst 5002', 'tcp dst 80'];
    S.box(svg, 10, 95, 80, 40, 'Rx', 'c3');
    var rb = [], rc = [];
    for (var i = 0; i < 3; i++) {
      rb.push(S.box(svg, 140, ruleY[i] - 22, 170, 44, '', 'c5'));
      S.text(svg, 225, ruleY[i] - 6, 'rule ' + (i + 1) + ': ' + names[i], 'svg-label center small bold');
      rc.push(S.text(svg, 225, ruleY[i] + 11, 'indirect #1, #2', 'svg-label center small mono'));
    }
    var h1 = S.box(svg, 360, 20, 150, 70, '', 'c1');
    S.text(svg, 435, 36, 'handle #1: COUNT', 'svg-label center small bold');
    var h1v = S.text(svg, 435, 62, 'hits 0', 'svg-label center mono');
    var h2 = S.box(svg, 360, 140, 150, 70, '', 'c1');
    S.text(svg, 435, 156, 'handle #2: QUEUE', 'svg-label center small bold');
    var h2v = S.text(svg, 435, 182, 'index 1', 'svg-label center mono');
    var links = [];
    for (var j = 0; j < 3; j++) {
      links.push(S.path(svg, 'M310,' + ruleY[j] + ' L360,55', 'svg-arrow c1 dashed no-head'));
      S.path(svg, 'M310,' + ruleY[j] + ' L360,175', 'svg-arrow c7 dashed no-head');
    }
    var qb = [], ql = [];
    for (var q = 0; q < 4; q++) {
      qb.push(S.box(svg, 580, 12 + q * 54, 120, 40, '', 'c2'));
      ql.push(S.text(svg, 640, 32 + q * 54, 'queue ' + q + ': 0', 'svg-label center small mono'));
    }
    var layer = S.group(svg);
    var st;
    var readout = root.querySelector('.ind-readout');
    var anim = new CourseJS.Animator({
      root: root, autoplay: 'visible', speed: 1,
      onReset: function () {
        S.clear(layer);
        st = { pk: [], t: 0, hits: 0, q: 1, per: [0, 0, 0], qc: [0, 0, 0, 0] };
        render();
      },
      onFrame: function (dt) {
        st.t += dt;
        if (st.t > 0.55) {
          st.t = 0;
          var r = Math.floor(Math.random() * 3);
          var p = S.packet(layer, 50, 115, 22, 12, 'c3', '');
          st.pk.push({ p: p, r: r, s: 0, u: 0 });
        }
        for (var i = st.pk.length - 1; i >= 0; i--) {
          var k = st.pk[i];
          k.u += dt * 1.6;
          var a, b;
          if (k.s === 0) { a = [50, 115]; b = [225, ruleY[k.r]]; }
          else { a = [225, ruleY[k.r]]; b = [640, 32 + k.q * 54]; }
          var u = Math.min(1, k.u);
          S.moveTo(k.p, a[0] + (b[0] - a[0]) * u, a[1] + (b[1] - a[1]) * u);
          if (u >= 1) {
            if (k.s === 0) {
              k.s = 1; k.u = 0; k.q = st.q;
              st.hits++; st.per[k.r]++;
              flash(k.r);
            } else {
              st.qc[k.q]++;
              k.p.remove();
              st.pk.splice(i, 1);
            }
            render();
          }
        }
      }
    });
    function flash(r) {
      links[r].setAttribute('class', 'svg-arrow c1 no-head svg-highlight');
      h1.rect.setAttribute('class', 'svg-box c1 svg-highlight');
      setTimeout(function () {
        links[r].setAttribute('class', 'svg-arrow c1 dashed no-head');
        h1.rect.setAttribute('class', 'svg-box c1');
      }, 180);
    }
    function render() {
      h1v.textContent = 'hits ' + st.hits;
      h2v.textContent = 'index ' + st.q;
      for (var q = 0; q < 4; q++) ql[q].textContent = 'queue ' + q + ': ' + st.qc[q];
      for (var r = 0; r < 3; r++) rc[r].textContent = 'matched ' + st.per[r] + ' -> #1, #2';
    }
    root.querySelector('#ind-update').addEventListener('click', function () {
      st.q = st.q === 1 ? 3 : 1;
      render();
      readout.textContent = 'rte_flow_action_handle_update(port, handle#2, {QUEUE index ' + st.q + '}): all 3 rules now send to queue ' + st.q + ' (packets already past the rules keep their old queue).';
    });
    root.querySelector('#ind-query').addEventListener('click', function () {
      var reset = root.querySelector('#ind-reset').checked;
      readout.textContent = 'rte_flow_action_handle_query(handle#1) -> hits_set=1 hits=' + st.hits +
        ' (sum of rules: ' + st.per.join(' + ') + ')' + (reset ? '; reset=1, counter cleared' : '');
      if (reset) { st.hits = 0; st.per = [0, 0, 0]; render(); }
    });
    void anim;
  }

  /* ================================================================
   * Widget 4: sync vs async insertion (schematic timeline)
   * ================================================================ */
  function syncAsync() {
    var root = document.getElementById('w-async');
    if (!root) return;
    var S = CourseJS.svg;
    var svg = root.querySelector('svg');
    var batch = 8;
    var X0 = 130, W = 570;
    S.text(svg, 8, 40, 'sync CPU', 'svg-label small bold');
    S.text(svg, 8, 100, 'async CPU', 'svg-label small bold');
    S.text(svg, 8, 140, 'async NIC', 'svg-label small bold');
    S.line(svg, X0, 15, X0, 180);
    var lane = S.group(svg);
    var cursor = S.line(svg, X0, 15, X0, 180);
    cursor.setAttribute('class', 'svg-line');
    cursor.style.stroke = 'var(--accent)';
    cursor.style.strokeWidth = '2';
    var cSync = S.text(svg, 8, 60, '', 'svg-label small mono');
    var cAsync = S.text(svg, 8, 160, '', 'svg-label small mono');
    /* schematic costs, in arbitrary time units (not measured) */
    var SYNC_CPU = 1, SYNC_WAIT = 2, ENQ = 0.3, NIC = 0.6, PUSH = 0.6, PULL = 0.4, QSZ = 16;
    var T = 40, sx = W / T;
    var syncDone = [], asyncDone = [];
    function bar(x, y, w, cls) { if (w * sx > 0.5) S.rect(lane, X0 + x * sx, y, w * sx, 22, cls, { rx: 2 }); }
    function build() {
      S.clear(lane);
      syncDone = []; asyncDone = [];
      var t = 0;
      while (t + SYNC_CPU < T) {          /* sync: build, then block until the NIC answers */
        bar(t, 26, SYNC_CPU * 0.98, 'svg-box c1');
        bar(t + SYNC_CPU, 26, Math.min(SYNC_WAIT, T - t - SYNC_CPU) * 0.98, 'svg-box ghost');
        t += SYNC_CPU + SYNC_WAIT;
        if (t <= T) syncDone.push(t);
      }
      /* async: enqueue (bounded by the flow queue size), push per batch,
       * the NIC works through pushed rules, pull now and then */
      var tc = 0, tn = 0, pending = 0, i = 0, pushes = 0, nicDone = [];
      while (tc < T) {
        if (i >= QSZ && nicDone[i - QSZ] !== undefined) tc = Math.max(tc, nicDone[i - QSZ]);
        if (tc + ENQ > T) break;
        bar(tc, 86, ENQ * 0.9, 'svg-box c1');
        tc += ENQ; pending++; i++;
        if (pending === batch) {
          bar(tc, 86, PUSH * 0.95, 'svg-box c3');
          tc += PUSH;
          for (var r = 0; r < pending; r++) {
            var st = Math.max(tn, tc);
            tn = st + NIC;
            nicDone.push(tn);
            if (tn <= T) { bar(st, 126, NIC * 0.9, 'svg-box c5'); asyncDone.push(tn); }
          }
          pending = 0;
          if (++pushes % 2 === 0) { bar(tc, 86, PULL * 0.95, 'svg-box c2'); tc += PULL; }
        }
      }
    }
    var lbl = root.querySelector('#as-bo');
    root.querySelector('#as-batch').addEventListener('input', function (e) {
      batch = Number(e.target.value); lbl.textContent = batch; build();
    });
    build();
    new CourseJS.Animator({
      root: root, autoplay: 'visible',
      onReset: function (a) { a.t = 0; },
      onFrame: function (dt, t, a) {
        a.t = (a.t || 0) + dt * 6;
        if (a.t > T + 6) a.t = 0;
        var tt = Math.min(a.t, T);
        cursor.setAttribute('x1', X0 + tt * sx); cursor.setAttribute('x2', X0 + tt * sx);
        var ns = syncDone.filter(function (x) { return x <= tt; }).length;
        var na = asyncDone.filter(function (x) { return x <= tt; }).length;
        cSync.textContent = 'done: ' + ns;
        cAsync.textContent = 'done: ' + na;
      }
    });
  }

  /* ================================================================
   * Widget 5: the e-switch model
   * ================================================================ */
  function eswitch() {
    var root = document.getElementById('w-eswitch');
    if (!root) return;
    var S = CourseJS.svg;
    var svg = root.querySelector('svg');
    var msg = root.querySelector('.w-msg');
    var auto = root.querySelector('#es-auto');
    /* entities and representor ports */
    var ENT = {
      vf0:  { label: 'VM A (VF0)', x: 70, y: 40, port: 1 },
      vf1:  { label: 'VM B (VF1)', x: 230, y: 40, port: 2 },
      wire: { label: 'wire (uplink)', x: 150, y: 318, port: 0 }
    };
    var REP = { 0: { label: 'port 0: PF (uplink rep)', x: 600, y: 60 },
                1: { label: 'port 1: VF0 representor', x: 600, y: 110 },
                2: { label: 'port 2: VF1 representor', x: 600, y: 160 } };
    S.box(svg, 10, 6, 330, 64, '', 'c6');
    S.text(svg, 300, 44, 'host', 'svg-label small muted');
    S.box(svg, 10, 85, 400, 205, '', 'c4');
    S.text(svg, 22, 102, 'NIC', 'svg-label small bold');
    var sw = S.box(svg, 60, 150, 300, 60, '', 'c5');
    S.text(svg, 210, 167, 'embedded switch (e-switch)', 'svg-label center bold small');
    var swRules = S.text(svg, 210, 192, '', 'svg-label center small mono');
    S.box(svg, 470, 20, 245, 190, '', 'c1');
    S.text(svg, 592, 36, 'DPDK app (e.g. OVS-DPDK)', 'svg-label center small bold');
    Object.keys(ENT).forEach(function (k) {
      var e = ENT[k];
      S.box(svg, e.x - 60, e.y - 18, 120, 36, e.label, k === 'wire' ? 'c7' : 'c6');
    });
    var repBoxes = {};
    Object.keys(REP).forEach(function (p) {
      var r = REP[p];
      repBoxes[p] = S.box(svg, r.x - 112, r.y - 17, 224, 34, r.label, 'c2');
    });
    S.text(svg, 592, 196, 'transfer rules are created on port 0 (proxy)', 'svg-label center small muted');
    /* wires */
    S.path(svg, 'M70,58 L150,150', 'svg-line');
    S.path(svg, 'M230,58 L230,150', 'svg-line');
    S.path(svg, 'M150,210 L150,300', 'svg-line');
    S.path(svg, 'M360,180 L488,110', 'svg-line');
    var layer = S.group(svg);
    var fast = 0, slow = 0, toApp = 0;
    var stat = root.querySelector('.es-stat');

    var RULES = [
      { id: 'T1', from: 'vf0', to: 'vf1', on: false,
        txt: 'flow create 0 transfer pattern represented_port ethdev_port_id is 1 / eth dst is &lt;MAC B&gt; / end actions represented_port ethdev_port_id 2 / end' },
      { id: 'T2', from: 'wire', to: 'vf0', on: false,
        txt: 'flow create 0 transfer pattern represented_port ethdev_port_id is 0 / eth / ipv4 dst is 10.20.0.10 / end actions represented_port ethdev_port_id 1 / end' },
      { id: 'T3', from: 'vf0', to: 'wire', on: false,
        txt: 'flow create 0 transfer pattern represented_port ethdev_port_id is 1 / eth / ipv4 dst is 198.51.100.7 / end actions represented_port ethdev_port_id 0 / end' },
      { id: 'T4', from: 'vf0', to: 'app', on: false,
        txt: 'flow create 0 transfer pattern represented_port ethdev_port_id is 1 / eth / ipv4 / udp dst is 53 / end actions port_representor port_id 1 / end' }
    ];
    var list = root.querySelector('.es-rules');
    function renderRules() {
      list.innerHTML = '';
      RULES.forEach(function (r, i) {
        var lab = document.createElement('label');
        lab.className = 'es-rule';
        lab.innerHTML = '<input type="checkbox" data-i="' + i + '"' + (r.on ? ' checked' : '') + '> <b>' + r.id + '</b> <code>' + r.txt + '</code>';
        list.appendChild(lab);
      });
      swRules.textContent = 'offloaded: ' + (RULES.filter(function (r) { return r.on; }).map(function (r) { return r.id; }).join(', ') || 'none (all misses)');
      stat.textContent = 'fast path (in NIC): ' + fast + '   slow path (via app): ' + slow + '   to app by rule: ' + toApp;
    }
    list.addEventListener('change', function (e) {
      var i = Number(e.target.dataset.i);
      RULES[i].on = e.target.checked; renderRules();
    });
    var busy = false;
    function path(pts, done) {
      var pk = S.packet(layer, pts[0][0], pts[0][1], 24, 14, 'c3', '');
      var seg = 0;
      (function hop() {
        if (seg >= pts.length - 1) { setTimeout(function () { S.clear(layer); done(); }, 300); return; }
        var a = pts[seg], b = pts[seg + 1];
        CourseJS.tween({ from: { x: a[0], y: a[1] }, to: { x: b[0], y: b[1] }, duration: 380,
          onUpdate: function (v) { S.moveTo(pk, v.x, v.y); },
          onDone: function () { seg++; hop(); } });
      })();
    }
    function entPt(k) { var e = ENT[k]; return [e.x, k === 'wire' ? e.y - 18 : e.y + 18]; }
    var SWC = [210, 180];
    function send(from, to) {
      if (busy) return;
      busy = true;
      var rule = RULES.filter(function (r) { return r.on && r.from === from && r.to === to; })[0];
      if (to === 'app') {
        /* T4: explicit PORT_REPRESENTOR action, or an implicit miss */
        var rr = REP[ENT[from].port];
        var endPts = [entPt(from), SWC, [488, 110], [rr.x - 112, rr.y]];
        if (rule) {
          toApp++;
          msg.innerHTML = 'e-switch hit <b>' + rule.id + '</b>: pattern REPRESENTED_PORT(' + ENT[from].port + ') + UDP dst 53 matched, action <b>PORT_REPRESENTOR(' +
            ENT[from].port + ')</b> delivers the packet to ethdev port ' + ENT[from].port + ' itself, the representor the app polls. The app receives it because a rule asked for it.';
        } else {
          slow++;
          msg.innerHTML = 'e-switch <b>miss</b>: with T4 off, the default rule sends it to PORT_REPRESENTOR(' + ENT[from].port +
            ') implicitly, so it also lands on the representor. T4 makes this explicit for selected traffic, even when other rules would forward it in hardware.';
        }
        path(endPts, function () { busy = false; renderRules(); });
        return;
      }
      if (rule) {
        fast++;
        msg.innerHTML = 'e-switch hit <b>' + rule.id + '</b>: pattern REPRESENTED_PORT(' + ENT[from].port + ') matched, action REPRESENTED_PORT(' + ENT[to].port +
          ') delivers to the entity port ' + ENT[to].port + ' represents (' + ENT[to].label + '). The app never sees the packet.';
        path([entPt(from), SWC, entPt(to)], function () { busy = false; renderRules(); });
      } else {
        slow++;
        var rp = REP[ENT[from].port], rq = REP[ENT[to].port];
        msg.innerHTML = 'e-switch <b>miss</b>: the default rule sends it to the representor of its source (PORT_REPRESENTOR(' + ENT[from].port + ')), so the app receives it on port ' +
          ENT[from].port + '. The app decides, then transmits on port ' + ENT[to].port + ' (the representor of the destination), and the NIC delivers it.' +
          (auto.checked ? ' The app also <b>offloads</b> the decision as a transfer rule.' : '');
        path([entPt(from), SWC, [488, 110], [rp.x - 112, rp.y], [rq.x - 112, rq.y], [488, 110], SWC, entPt(to)], function () {
          busy = false;
          if (auto.checked) RULES.forEach(function (r) { if (r.from === from && r.to === to) r.on = true; });
          renderRules();
        });
      }
    }
    root.querySelector('#es-ab').addEventListener('click', function () { send('vf0', 'vf1'); });
    root.querySelector('#es-wa').addEventListener('click', function () { send('wire', 'vf0'); });
    root.querySelector('#es-aw').addEventListener('click', function () { send('vf0', 'wire'); });
    root.querySelector('#es-ap').addEventListener('click', function () { send('vf0', 'app'); });
    root.querySelector('#es-reset').addEventListener('click', function () {
      RULES.forEach(function (r) { r.on = false; }); fast = slow = toApp = 0; renderRules();
      msg.textContent = 'All transfer rules removed (rte_flow_flush on the proxy port).';
    });
    renderRules();
  }

  CourseJS.ready(function () {
    maskStepper();
    ruleBuilder();
    indirectCount();
    syncAsync();
    eswitch();
  });
})();
