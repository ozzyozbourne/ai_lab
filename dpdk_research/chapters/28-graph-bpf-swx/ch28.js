/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 28 widgets. Needs ../../assets/course.js (CourseJS).
 *   1. w-walk  : one rte_graph_walk() of graph_mini, step by step (Stepper)
 *   2. w-sched : 26.07 circular buffer vs 26.11 pending bitmap (Animator)
 *   3. w-bpf   : eBPF stepper for drop_2001 with the verifier's view
 * Colours come only from course.css classes / CSS variables.
 */
CourseJS.ready(function () {
  'use strict';
  var CJ = CourseJS, S = CJ.svg;

  function $(id) { return document.getElementById(id); }
  function setText(id, v) { var e = $(id); if (e) e.textContent = v; }

  var NAMES = ['gen', 'classify', 'decap', 'ip4', 'sink'];
  /* short labels that fit the 56-px queue / bitmap slots */
  var SHORT = { gen: 'gen', classify: 'cls', decap: 'dec', ip4: 'ip4', sink: 'snk' };

  /* ================================================================
   * 1. One walk of graph_mini (Stepper)
   * ================================================================ */
  (function () {
    var root = $('w-walk');
    if (!root) return;
    var svg = root.querySelector('svg');
    var BW = 118, BH = 58;
    var POS = { gen: [16, 92], classify: [170, 92], decap: [340, 18], ip4: [340, 168], sink: [530, 168] };
    var nodes = {};

    S.arrow(svg, 16 + BW, 121, 167, 121, 'c1');
    S.arrow(svg, 170 + BW, 106, 337, 56, '');
    S.arrow(svg, 170 + BW, 136, 337, 190, '');
    S.arrow(svg, 399, 76, 399, 165, '');
    S.arrow(svg, 340 + BW, 197, 527, 197, 'c3');
    S.text(svg, 318, 102, 'edge 0', 'svg-label small muted');
    S.text(svg, 318, 156, 'edge 1', 'svg-label small muted');
    S.text(svg, 405, 124, 'edge 0', 'svg-label small muted');

    NAMES.forEach(function (n) {
      var p = POS[n];
      var g = S.group(svg);
      var r = S.rect(g, p[0], p[1], BW, BH, 'svg-box' + (n === 'gen' ? ' c1' : n === 'sink' ? ' c3' : ''));
      S.text(g, p[0] + 8, p[1] + 18, n, 'svg-label bold');
      S.rect(g, p[0] + 8, p[1] + 30, BW - 16, 10, 'svg-slot', { rx: 2 });
      var bar = S.rect(g, p[0] + 8, p[1] + 30, 0, 10, 'svg-fill-c2', { rx: 2 });
      var cnt = S.text(g, p[0] + BW - 8, p[1] + 18, '', 'svg-label small mono', { 'text-anchor': 'end' });
      var note = S.text(g, p[0] + 8, p[1] + 53, '', 'svg-label small muted');
      nodes[n] = { rect: r, bar: bar, cnt: cnt, note: note, x: p[0] };
    });

    /* bitmaps */
    var BY = 262, CW = 52;
    S.text(svg, 16, BY - 14, 'pending[0]', 'svg-label small bold');
    S.text(svg, 16, BY + 8, 'bit:', 'svg-label small muted');
    var cells = [];
    for (var b = 4; b >= 0; b--) {
      var x = 120 + (4 - b) * CW;
      var c = S.rect(svg, x, BY - 4, CW - 6, 26, 'svg-slot', { rx: 4 });
      var t = S.text(svg, x + (CW - 6) / 2, BY + 9, '0', 'svg-label center mono');
      S.text(svg, x + (CW - 6) / 2, BY + 34, b + ' ' + SHORT[NAMES[b]], 'svg-label small center muted');
      cells[b] = { r: c, t: t };
    }
    S.text(svg, 400, BY - 14, 'src_pending[0] (constant)', 'svg-label small bold');
    for (var b2 = 4; b2 >= 0; b2--) {
      var x2 = 400 + (4 - b2) * 30;
      S.rect(svg, x2, BY - 4, 24, 26, b2 === 0 ? 'svg-slot full' : 'svg-slot', { rx: 4 });
      S.text(svg, x2 + 12, BY + 9, b2 === 0 ? '1' : '0', 'svg-label center mono');
    }
    var ctzT = S.text(svg, 400, BY + 36, '', 'svg-label small mono');

    function reset(ctx) {
      ctx.data = { objs: { gen: 0, classify: 0, decap: 0, ip4: 0, sink: 0 }, pend: [0, 0, 0, 0, 0],
        active: null, visits: 0, copies: 0, swaps: 0, freed: 0, notes: {}, ctz: '' };
    }
    function render(d) {
      NAMES.forEach(function (n, i) {
        var o = d.objs[n], nd = nodes[n];
        nd.bar.setAttribute('width', Math.min(1, o / 32) * (BW - 16));
        nd.cnt.textContent = o ? o + ' objs' : '';
        nd.note.textContent = d.notes[n] || '';
        nd.rect.classList.toggle('svg-highlight', d.active === n);
        cells[i].t.textContent = d.pend[i] ? '1' : '0';
        cells[i].r.setAttribute('class', d.pend[i] ? 'svg-slot full' : 'svg-slot');
        cells[i].r.classList.toggle('svg-highlight', d.active === n);
      });
      ctzT.textContent = d.ctz;
      setText('wk-visits', d.visits); setText('wk-copies', d.copies);
      setText('wk-swaps', d.swaps); setText('wk-freed', d.freed);
    }
    function take(d, n) {
      d.pend[NAMES.indexOf(n)] = 0; d.active = n; d.visits++;
      d.ctz = 'rte_ctz64 -> bit ' + NAMES.indexOf(n) + ' (' + n + ')';
    }
    function step(fn) { return function (ctx, cur) { fn(ctx.data); if (cur) render(ctx.data); }; }

    new CJ.Stepper(root, {
      reset: function (ctx) { reset(ctx); render(ctx.data); },
      interval: 2600,
      steps: [
        { caption: 'Before the walk: every stream is empty and <code>pending</code> is all zero. <code>src_pending</code> is fixed at graph creation and has the bit of every source node: here only <code>gen</code>, bit 0.',
          run: step(function () {}) },
        { caption: 'Seed: <code>pending[w] |= src_pending[w]</code>. Source nodes run on every walk, whether or not they will find work.',
          run: step(function (d) { d.pend[0] = 1; }) },
        { caption: 'Lowest set bit is 0: clear it and run <code>gen</code>. It takes room in classify\'s stream with <code>rte_node_next_stream_get()</code>, writes 32 fresh mbuf pointers there, and <code>rte_node_next_stream_put()</code> sets classify\'s bit.',
          predict: { question: 'Which bit does gen\'s stream_put set?', options: ['bit 1 (classify)', 'bit 3 (ip4)', 'none: gen is a source'], answer: 0,
            explain: 'Enqueueing to a node whose stream was empty marks it pending. classify is at depth 1, bit 1.' },
          run: step(function (d) { take(d, 'gen'); d.objs.classify = 32; d.pend[1] = 1; d.notes.gen = 'wrote 32 ptrs'; }) },
        { caption: 'Bit 1: <code>classify</code> looks at each packet and calls <code>rte_node_enqueue_x1()</code>: 24 plain packets to ip4 (edge 1), 8 tunnel packets to decap (edge 0). That is 32 pointer stores, and both bits 2 and 3 are now set.',
          predict: { question: 'Both decap (bit 2) and ip4 (bit 3) are pending, and ip4 received the first packet. Which runs next?', options: ['ip4, it was enqueued first', 'decap, its bit is lower'], answer: 1,
            explain: 'The walk always takes the lowest set bit. ip4 has depth 3 because the longest path to it runs through decap, so its bit is higher.' },
          run: step(function (d) { take(d, 'classify'); d.objs.classify = 0; d.objs.ip4 = 24; d.objs.decap = 8; d.pend[2] = 1; d.pend[3] = 1; d.copies += 32; d.notes.classify = '24 -> ip4, 8 -> decap'; }) },
        { caption: 'Bit 2: <code>decap</code> hands its whole stream on with <code>rte_node_next_stream_move()</code>. ip4 already holds 24 pointers, so the arrays cannot be swapped: the 8 pointers are copied behind them.',
          predict: { question: 'Does stream_move swap the arrays here, or copy?', options: ['swap: zero copies', 'copy: 8 pointers'], answer: 1,
            explain: 'A swap is only possible when the destination stream is empty (dst->idx == 0).' },
          run: step(function (d) { take(d, 'decap'); d.objs.decap = 0; d.objs.ip4 = 32; d.copies += 8; d.notes.decap = 'moved 8 (copy)'; }) },
        { caption: 'Bit 3: <code>ip4</code> runs <strong>once</strong> with all 32 packets (TTL-1, new checksum). Its <code>stream_move</code> to sink finds sink empty, so the two arrays are <strong>swapped</strong>: no pointer is copied.',
          run: step(function (d) { take(d, 'ip4'); d.objs.ip4 = 0; d.objs.sink = 32; d.pend[4] = 1; d.swaps++; d.notes.ip4 = '32 in, swap to sink'; }) },
        { caption: 'Bit 4: <code>sink</code> frees all 32 mbufs. The bitmap is empty, so <code>rte_graph_walk()</code> returns. Totals: 5 node visits, 40 pointer copies, 1 swap. The measured run did this 1000 times: every node shows 1000 calls.',
          run: step(function (d) { take(d, 'sink'); d.objs.sink = 0; d.freed = 32; d.notes.sink = 'freed 32'; d.ctz = 'pending == 0: walk ends'; }) }
      ]
    });
  })();

  /* ================================================================
   * 2. Old FIFO walk vs 26.11 bitmap walk (Animator)
   * ================================================================ */
  (function () {
    var root = $('w-sched');
    if (!root) return;
    var svg = root.querySelector('svg');
    var first = 'plain';
    var BW = 70, BH = 34;
    var REL = { gen: [0, 62], classify: [90, 62], decap: [186, 4], ip4: [186, 120], sink: [276, 120] };
    var panels = [];

    function mkPanel(ox, title, kind) {
      var P = { kind: kind, ox: ox, boxes: {}, badges: {} };
      S.text(svg, ox, 16, title, 'svg-label bold');
      var oy = 28;
      function R(n) { return [ox + REL[n][0], oy + REL[n][1]]; }
      var g = R('gen'), c = R('classify'), d = R('decap'), i4 = R('ip4'), sk = R('sink');
      S.arrow(svg, g[0] + BW, g[1] + BH / 2, c[0] - 3, c[1] + BH / 2, '');
      S.arrow(svg, c[0] + BW, c[1] + 8, d[0] - 3, d[1] + BH / 2, '');
      S.arrow(svg, c[0] + BW, c[1] + BH - 8, i4[0] - 3, i4[1] + BH / 2, '');
      S.arrow(svg, d[0] + BW / 2, d[1] + BH, i4[0] + BW / 2, i4[1] - 3, '');
      S.arrow(svg, i4[0] + BW, i4[1] + BH / 2, sk[0] - 3, sk[1] + BH / 2, '');
      NAMES.forEach(function (n) {
        var p = REL[n];
        var r = S.rect(svg, ox + p[0], oy + p[1], BW, BH, 'svg-box');
        S.text(svg, ox + p[0] + BW / 2, oy + p[1] + 13, n, 'svg-label small center');
        P.badges[n] = S.text(svg, ox + p[0] + BW / 2, oy + p[1] + 26, '', 'svg-label small center mono');
        P.boxes[n] = r;
      });
      P.qlabel = S.text(svg, ox, 214, kind === 'old' ? 'queue (FIFO, head first):' : 'pending bitmap (bit 0 .. 4):', 'svg-label small muted');
      P.slots = [];
      for (var i = 0; i < 5; i++) {
        var sx = ox + i * 62;
        var sr = S.rect(svg, sx, 222, 56, 24, 'svg-slot', { rx: 4 });
        var st = S.text(svg, sx + 28, 235, '', 'svg-label small center mono');
        P.slots.push({ r: sr, t: st });
      }
      P.status = S.text(svg, ox, 270, '', 'svg-label small');
      panels.push(P);
      return P;
    }
    mkPanel(8, 'up to 26.07: circular buffer', 'old');
    mkPanel(372, '26.11: pending bitmap', 'new');
    S.line(svg, 360, 8, 360, 276, 'svg-grid');

    function sim(P) {
      P.objs = { gen: 0, classify: 0, decap: 0, ip4: 0, sink: 0 };
      P.visits = { gen: 0, classify: 0, decap: 0, ip4: 0, sink: 0 };
      P.q = ['gen']; P.bits = [1, 0, 0, 0, 0];
      P.ip4b = []; P.total = 0; P.done = false; P.active = null;
    }
    function mark(P, n) {
      if (P.kind === 'old') P.q.push(n); else P.bits[NAMES.indexOf(n)] = 1;
    }
    function enq(P, n, k) { if (P.objs[n] === 0) mark(P, n); P.objs[n] += k; }
    function move(P, src, dst, k) {
      if (P.objs[dst] === 0) { mark(P, dst); P.objs[dst] = k; return 'swap'; }
      P.objs[dst] += k; return 'copy';
    }
    function stepOne(P) {
      var n;
      if (P.kind === 'old') { if (!P.q.length) { P.done = true; P.active = null; return; } n = P.q.shift(); }
      else {
        var b = P.bits.indexOf(1);
        if (b < 0) { P.done = true; P.active = null; return; }
        P.bits[b] = 0; n = NAMES[b];
      }
      var k = P.objs[n]; P.objs[n] = 0; P.visits[n]++; P.total++; P.active = n;
      var msg = n + ': ' + k + ' objs';
      if (n === 'gen') enq(P, 'classify', 32), msg = 'gen: 32 new packets -> classify';
      else if (n === 'classify') {
        if (first === 'plain') { enq(P, 'ip4', 24); enq(P, 'decap', 8); } else { enq(P, 'decap', 8); enq(P, 'ip4', 24); }
        msg = 'classify: first packet ' + first + ', 24 -> ip4, 8 -> decap';
      } else if (n === 'decap') msg = 'decap: stream_move 8 -> ip4 (' + move(P, 'decap', 'ip4', k) + ')';
      else if (n === 'ip4') { P.ip4b.push(k); msg = 'ip4: ' + k + ' packets, move -> sink (' + move(P, 'ip4', 'sink', k) + ')'; }
      else if (n === 'sink') msg = 'sink: free ' + k;
      P.msg = msg;
    }
    function draw() {
      panels.forEach(function (P) {
        NAMES.forEach(function (n) {
          var v = P.visits[n];
          P.badges[n].textContent = v ? 'visits ' + v : '';
          P.boxes[n].setAttribute('class', 'svg-box' + (v > 1 ? ' c4' : v === 1 ? ' c2' : ''));
          P.boxes[n].classList.toggle('svg-highlight', P.active === n);
        });
        for (var i = 0; i < 5; i++) {
          var s = P.slots[i];
          if (P.kind === 'old') { s.t.textContent = P.q[i] ? SHORT[P.q[i]] : ''; s.r.setAttribute('class', P.q[i] ? 'svg-slot full' : 'svg-slot'); }
          else { s.t.textContent = P.bits[i] ? '1 ' + SHORT[NAMES[i]] : '0'; s.r.setAttribute('class', P.bits[i] ? 'svg-slot full' : 'svg-slot'); }
        }
        P.status.textContent = P.done ? 'walk done: ' + P.total + ' visits' : (P.msg || 'ready');
      });
      setText('sc-old', panels[0].total); setText('sc-new', panels[1].total);
      setText('sc-oldip4', panels[0].ip4b.length ? panels[0].ip4b.join(' + ') : '-');
      setText('sc-newip4', panels[1].ip4b.length ? panels[1].ip4b.join(' + ') : '-');
    }
    var acc = 0, hold = 0;
    function resetAll() { panels.forEach(sim); panels.forEach(function (P) { P.msg = ''; }); acc = 0; hold = 0; draw(); }
    var anim = new CJ.Animator({
      root: root, autoplay: 'visible',
      onReset: resetAll,
      onFrame: function (dt) {
        if (panels[0].done && panels[1].done) {
          hold += dt;
          if (hold > 2.2) resetAll();
          return;
        }
        acc += dt;
        if (acc < 0.9) return;
        acc = 0;
        panels.forEach(function (P) { if (!P.done) stepOne(P); });
        draw();
      }
    });
    CJ.$$('#sc-first .btn').forEach(function (b) {
      b.addEventListener('click', function () {
        first = b.getAttribute('data-v');
        CJ.$$('#sc-first .btn').forEach(function (x) { x.setAttribute('aria-pressed', x === b ? 'true' : 'false'); });
        anim.reset();
      });
    });
  })();

  /* ================================================================
   * 3. eBPF stepper
   * ================================================================ */
  (function () {
    var root = $('w-bpf');
    if (!root) return;
    /* the 14 instructions of drop_2001 (bpf_filter.c), as rte_bpf_dump prints them */
    var PROG = [
      { t: 'mov r0, #0x1', v: 'r0 = 1' },
      { t: 'ldxh r2, [r1 + 12]', v: 'reads bytes 12..13', rd: [12, 2] },
      { t: 'jne r2, #0x8, L13', v: '' },
      { t: 'ldxb r2, [r1 + 23]', v: 'reads byte 23', rd: [23, 1] },
      { t: 'jne r2, #0x11, L13', v: '' },
      { t: 'ldxb r2, [r1 + 14]', v: 'r2 in 0..255', rd: [14, 1] },
      { t: 'add r1, #0xe', v: 'r1 = arg + 14' },
      { t: 'lsh r2, #0x2', v: 'r2 in 0..1020' },
      { t: 'and r2, #0x3c', v: 'r2 in 0..60' },
      { t: 'add r1, r2', v: 'r1 = arg + 14..74' },
      { t: 'ldxh r1, [r1 + 2]', v: 'reads up to byte 77', rd: 'dyn' },
      { t: 'jne r1, #0xd107, L13', v: '' },
      { t: 'mov r0, #0x0', v: 'r0 = 0' },
      { t: 'exit', v: 'return r0' }
    ];
    var promise = 128, pc = 0, regs, done, last, pkt, pktKind = 'd2001', lastRead = null;

    function csum(b, a, n) {
      var s = 0;
      for (var i = 0; i < n; i += 2) s += (b[a + i] << 8) | b[a + i + 1];
      while (s >> 16) s = (s & 0xffff) + (s >> 16);
      return (~s) & 0xffff;
    }
    function mkUdp(dport, opts) {
      var b = [2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2, 8, 0];
      var ihl = opts ? 7 : 5, ipl = ihl * 4, tot = ipl + 8 + 18;
      var ip = [0x40 | ihl, 0, tot >> 8, tot & 255, 0, 1, 0, 0, 64, 17, 0, 0, 10, 0, 0, 1, 198, 18, 0, 7];
      if (opts) for (var i = 0; i < 8; i++) ip.push(1);
      var c = csum(ip, 0, ip.length); ip[10] = c >> 8; ip[11] = c & 255;
      var udp = [1000 >> 8, 1000 & 255, dport >> 8, dport & 255, 0, 26, 0, 0];
      b = b.concat(ip, udp);
      while (b.length < 14 + tot) b.push(0);
      return { bytes: b, ipEnd: 14 + ipl, l4End: 14 + ipl + 8 };
    }
    function mkArp() {
      var b = [255, 255, 255, 255, 255, 255, 2, 0, 0, 0, 0, 2, 8, 6, 0, 1, 8, 0, 6, 4, 0, 1, 2, 0, 0, 0, 0, 2, 10, 28, 0, 1, 0, 0, 0, 0, 0, 0, 10, 28, 0, 2];
      while (b.length < 60) b.push(0);
      return { bytes: b, ipEnd: 0, l4End: 0 };
    }
    var PKTS = { d2001: function () { return mkUdp(2001); }, d3000: function () { return mkUdp(3000); },
      opts: function () { return mkUdp(2001, true); }, arp: mkArp };

    var codeEl = $('bpf-code'), regEl = $('bpf-regs'), byteEl = $('bpf-bytes'), resEl = $('bpf-res');
    var bStep = $('bpf-step'), bRun = $('bpf-run');
    function hex(v, w) { var s = v.toString(16); while (s.length < (w || 1)) s = '0' + s; return '0x' + s; }
    function rv(r) { return r.ptr ? 'arg + ' + r.off : (r.v == null ? '?' : hex(r.v) + ' (' + r.v + ')'); }
    function verifierNote(i) {
      if (i === 10) return promise >= 78 ? 'reads to byte 77: ok' : 'byte 77 > ' + (promise - 1) + ': REFUSED';
      return PROG[i].v;
    }
    function reset() {
      pkt = PKTS[pktKind]();
      regs = { r0: { v: null }, r1: { ptr: true, off: 0 }, r2: { v: null } };
      pc = 0; done = false; last = null; lastRead = null;
      render();
    }
    function rd(off, n) {
      var v = 0;
      for (var i = n - 1; i >= 0; i--) v = v * 256 + (off + i < pkt.bytes.length ? pkt.bytes[off + i] : 0);
      return v;
    }
    function exec() {
      if (done || promise < 78) return;
      var r = regs; last = null; lastRead = null;
      var jump = function (cond) { pc = cond ? 13 : pc + 1; };
      switch (pc) {
        case 0: r.r0 = { v: 1 }; last = 'r0'; pc++; break;
        case 1: lastRead = [12, 2]; r.r2 = { v: rd(12, 2) }; last = 'r2'; pc++; break;
        case 2: jump(r.r2.v !== 0x0008); break;
        case 3: lastRead = [23, 1]; r.r2 = { v: rd(23, 1) }; last = 'r2'; pc++; break;
        case 4: jump(r.r2.v !== 0x11); break;
        case 5: lastRead = [14, 1]; r.r2 = { v: rd(14, 1) }; last = 'r2'; pc++; break;
        case 6: r.r1 = { ptr: true, off: r.r1.off + 14 }; last = 'r1'; pc++; break;
        case 7: r.r2 = { v: (r.r2.v << 2) & 0xffffffff }; last = 'r2'; pc++; break;
        case 8: r.r2 = { v: r.r2.v & 0x3c }; last = 'r2'; pc++; break;
        case 9: r.r1 = { ptr: true, off: r.r1.off + r.r2.v }; last = 'r1'; pc++; break;
        case 10: lastRead = [r.r1.off + 2, 2]; r.r1 = { v: rd(r.r1.off + 2, 2) }; last = 'r1'; pc++; break;
        case 11: jump(r.r1.v !== 0xd107); break;
        case 12: r.r0 = { v: 0 }; last = 'r0'; pc++; break;
        case 13: done = true; break;
      }
      render();
    }
    function render() {
      codeEl.innerHTML = '';
      PROG.forEach(function (ins, i) {
        var d = document.createElement('div');
        d.textContent = ('L' + i + ':').padEnd(5) + ins.t.padEnd(22);
        var n = verifierNote(i);
        if (n) { var s = document.createElement('span'); s.className = 'vr'; s.textContent = '; ' + n; d.appendChild(s); }
        if (i === pc && !done && promise >= 78) d.className = 'pc';
        else if (i < pc && !done) d.className = 'done';
        codeEl.appendChild(d);
      });
      regEl.innerHTML = '';
      ['r0', 'r1', 'r2'].forEach(function (k) {
        var d = document.createElement('div');
        d.textContent = k + ' = ' + rv(regs[k]);
        if (last === k) d.className = 'chg';
        regEl.appendChild(d);
      });
      byteEl.innerHTML = '';
      for (var i = 0; i < 80; i++) {
        var s = document.createElement('span');
        var inPkt = i < pkt.bytes.length;
        s.textContent = inPkt ? ('0' + pkt.bytes[i].toString(16)).slice(-2) : '--';
        var cls = !inPkt ? '' : i < 14 ? 'eth' : i < pkt.ipEnd ? 'ip' : i < pkt.l4End ? 'l4' : '';
        if (lastRead && i >= lastRead[0] && i < lastRead[0] + lastRead[1]) cls += ' rd';
        s.className = cls;
        s.title = 'byte ' + i;
        byteEl.appendChild(s);
      }
      if (promise < 78) {
        resEl.className = 'bpf-res drop';
        resEl.textContent = 'rte_bpf_load_ex() fails: "memory boundary violation at pc: 10", rte_errno 22. The program never runs, for any packet.';
      } else if (done) {
        resEl.className = 'bpf-res ' + (regs.r0.v ? 'keep' : 'drop');
        resEl.textContent = 'exit: r0 = ' + regs.r0.v + (regs.r0.v ? '  -> keep' : '  -> drop');
      } else { resEl.className = 'bpf-res'; resEl.textContent = 'pc = ' + pc; }
      bStep.disabled = bRun.disabled = done || promise < 78;
    }
    bStep.addEventListener('click', exec);
    bRun.addEventListener('click', function () { var g = 0; while (!done && g++ < 40 && promise >= 78) exec(); });
    $('bpf-reset').addEventListener('click', reset);
    $('bpf-pkt').addEventListener('change', function (e) { pktKind = e.target.value; reset(); });
    CJ.$$('#bpf-promise .btn').forEach(function (b) {
      b.addEventListener('click', function () {
        promise = parseInt(b.getAttribute('data-v'), 10);
        CJ.$$('#bpf-promise .btn').forEach(function (x) { x.setAttribute('aria-pressed', x === b ? 'true' : 'false'); });
        reset();
      });
    });
    reset();
  })();
  /* ================================================================
   * 4. SWX packet threads: Gantt (Animator)
   * ================================================================ */
  (function () {
    var root = $('w-gantt');
    if (!root) return;
    var svg = root.querySelector('svg');
    var W1 = 3, ISS = 1, LAT = 8, W2 = 3, NP = 4, X0 = 150, SC = 9.4;
    var CLS = ['c1', 'c2', 'c3', 'c5'];
    /* segments: [start, end, packet, kind] kind: run | wait | stall */
    var seq = [], par = [], t = 0, p;
    for (p = 0; p < NP; p++) {
      seq.push([t, t + W1 + ISS, p, 'run']); t += W1 + ISS;
      seq.push([t, t + LAT, p, 'stall']); t += LAT;
      seq.push([t, t + W2, p, 'run']); t += W2;
    }
    var seqEnd = t;
    t = 0;
    var ready = [];
    for (p = 0; p < NP; p++) { par.push([t, t + W1 + ISS, p, 'run']); t += W1 + ISS; ready[p] = t + LAT; }
    for (p = 0; p < NP; p++) {
      if (t < ready[p]) { par.push([t, ready[p], p, 'stall']); t = ready[p]; }
      par.push([t, t + W2, p, 'run']); t += W2;
    }
    var parEnd = t;
    /* memory latency rows for the interleaved case */
    var lat = [];
    for (p = 0; p < NP; p++) lat.push([(W1 + ISS) * (p + 1), (W1 + ISS) * (p + 1) + LAT, p]);

    S.text(svg, 8, 40, 'one at a time', 'svg-label small bold');
    S.text(svg, 8, 54, 'core', 'svg-label small muted');
    S.text(svg, 8, 110, 'packet threads', 'svg-label small bold');
    S.text(svg, 8, 124, 'core', 'svg-label small muted');
    S.text(svg, 8, 156, 'lookups in flight', 'svg-label small muted');
    for (var u = 0; u <= 60; u += 10) {
      S.line(svg, X0 + u * SC, 22, X0 + u * SC, 190, 'svg-grid');
      S.text(svg, X0 + u * SC, 204, String(u), 'svg-label small center muted');
    }
    function bars(list, y, h) {
      return list.map(function (sg) {
        var r = S.rect(svg, X0 + sg[0] * SC, y, 0, h, sg[3] === 'stall' ? 'svg-slot' : 'svg-box ' + CLS[sg[2]], { rx: 2 });
        var tx = S.text(svg, X0 + (sg[0] + sg[1]) / 2 * SC, y + h / 2 + 1, sg[3] === 'stall' ? 'stall' : 'p' + sg[2], 'svg-label small center');
        tx.style.opacity = 0;
        return { sg: sg, r: r, t: tx };
      });
    }
    var A = bars(seq, 32, 26), B = bars(par, 102, 26);
    var L = lat.map(function (l, i) {
      var y = 140 + i * 11;
      var r = S.rect(svg, X0 + l[0] * SC, y, 0, 8, 'svg-fill-' + ['c1', 'c2', 'c3', 'c5'][l[2]], { rx: 2, opacity: 0.55 });
      return { sg: [l[0], l[1]], r: r };
    });
    var cursor = S.line(svg, X0, 22, X0, 190, 'svg-line', { 'stroke-dasharray': '3 3' });
    function show(T) {
      [A, B].forEach(function (list) {
        list.forEach(function (b) {
          var a = b.sg[0], e = Math.min(b.sg[1], T);
          b.r.setAttribute('width', Math.max(0, (e - a) * SC));
          b.t.style.opacity = T >= b.sg[1] ? 1 : 0;
        });
      });
      L.forEach(function (b) { b.r.setAttribute('width', Math.max(0, (Math.min(b.sg[1], T) - b.sg[0]) * SC)); });
      var c = X0 + Math.min(T, 62) * SC;
      cursor.setAttribute('x1', c); cursor.setAttribute('x2', c);
      setText('gt-seq', Math.min(Math.floor(T), seqEnd));
      setText('gt-int', Math.min(Math.floor(T), parEnd));
      var st = 0;
      seq.forEach(function (sg) { if (sg[3] === 'stall') st += Math.max(0, Math.min(sg[1], T) - sg[0]); });
      setText('gt-stall', T > 0 ? Math.round(100 * st / Math.min(T, seqEnd)) : 0);
      var a1 = $('gt-seq'), a2 = $('gt-int');
      if (a1) a1.insertAdjacentHTML('beforeend', '<span class="stat-unit">units</span>');
      if (a2) a2.insertAdjacentHTML('beforeend', '<span class="stat-unit">units</span>');
      var a3 = $('gt-stall'); if (a3) a3.insertAdjacentHTML('beforeend', '<span class="stat-unit">%</span>');
    }
    var T = 0;
    new CJ.Animator({
      root: root, autoplay: 'visible',
      onReset: function () { T = 0; show(0); },
      onFrame: function (dt) {
        T += dt * 8;
        if (T > 72) T = 0;
        show(T);
      }
    });
  })();
});
