/* Chapter 21 widgets: token bucket animation, srTCM stepper (predict, then
 * step), colour-share chart, rte_sched model, RED curve + EWMA.
 * Vanilla JS on CourseJS; works from file://. All colours come from CSS. */
(function () {
  'use strict';
  var CJ = window.CourseJS;
  var S = CJ.svg;
  var CLS = { G: 'qg', Y: 'qy', R: 'qr' };

  function txt(el, s) { if (el) el.textContent = s; }

  /* ================================================================
   * W1: token bucket droplets (srTCM / trTCM), live
   * ================================================================ */
  function bucketWidget() {
    var root = document.getElementById('w-bucket');
    if (!root) return;
    var svg = root.querySelector('svg');
    var $ = function (id) { return document.getElementById(id); };
    var mode = $('tb-mode');
    var P = {};
    var SLOW = 200;                      /* sim time = real time / 200 */
    var MX = 300, LANE_Y = 60, TRAVEL = 1.1;   /* seconds of real time to reach the meter */

    /* static picture */
    S.text(svg, 20, 24, 'offered stream', 'svg-label small muted');
    S.line(svg, 20, LANE_Y + 14, 620, LANE_Y + 14, 'svg-grid');
    var meter = S.rect(svg, MX - 6, LANE_Y - 26, 52, 52, 'svg-box c3');
    S.text(svg, MX + 20, LANE_Y - 36, 'meter', 'svg-label center small bold');
    S.text(svg, 470, 24, 'coloured output', 'svg-label small muted');
    S.text(svg, MX + 20, 118, 'red: dropped by a policer', 'svg-label center small muted');
    var tanks = {};
    function mkTank(key, x, cls) {
      var g = S.group(svg);
      var water = S.rect(g, x + 1, 270, 68, 0, cls, { rx: 0, opacity: 0.6 });
      var outline = S.rect(g, x, 140, 70, 130, 'tank', { rx: 0 });
      var name = S.text(g, x + 35, 284, key, 'svg-label center small bold');
      var lvl = S.text(g, x + 82, 168, '', 'svg-label small mono');
      var rate = S.text(g, x + 82, 150, '', 'svg-label small muted');
      tanks[key] = { g: g, x: x, water: water, outline: outline, name: name, lvl: lvl, rate: rate };
    }
    mkTank('C', 170, 'qg');
    mkTank('E', 360, 'qy');
    var drops = S.group(svg), pkts = S.group(svg);

    var st, live, lastColour;
    function reset() {
      st = { tc: P.cbs, te: P.e, t: 0, nextArr: 0, g: 0, y: 0, r: 0, accC: 0, accE: 0 };
      live = []; S.clear(pkts); S.clear(drops);
      lastColour = null;
      meter.setAttribute('class', 'svg-box c3');
      drawStatic(); drawLevels(); counters();
    }
    function read() {
      P.mode = mode.value;
      P.load = +$('tb-load').value; P.cir = +$('tb-cir').value * 1000;
      P.cbs = +$('tb-cbs').value; P.e = +$('tb-e').value;
      P.pir = Math.max(+$('tb-pir').value * 1000, P.cir);
      P.len = +$('tb-len').value;
      $('tb-pir-lab').style.display = P.mode === 'tr' ? '' : 'none';
      $('tb-e-lab').firstChild.nodeValue = P.mode === 'tr' ? 'PBS ' : 'EBS ';
    }
    function drawStatic() {
      var tr = P.mode === 'tr';
      var maxS = Math.max(P.cbs, P.e, 1);
      [['C', P.cbs], ['E', P.e]].forEach(function (a) {
        var t = tanks[a[0]], h = Math.max(2, 130 * a[1] / maxS);
        t.outline.setAttribute('y', 270 - h); t.outline.setAttribute('height', h);
        t.h = h; t.size = a[1];
      });
      txt(tanks.E.name, tr ? 'P' : 'E');
      tanks.E.water.setAttribute('class', tr ? 'svg-fill-c4' : 'qy');
      txt(tanks.C.rate, 'CIR ' + P.cir / 1000 + ' kB/s');
      txt(tanks.E.rate, tr ? 'PIR ' + P.pir / 1000 + ' kB/s' : 'overflow of C');
    }
    function drawLevels() {
      [['C', st.tc], ['E', st.te]].forEach(function (a) {
        var t = tanks[a[0]], h = t.size > 0 ? t.h * a[1] / t.size : 0;
        t.water.setAttribute('y', 270 - h); t.water.setAttribute('height', Math.max(0, h));
        txt(t.lvl, Math.round(a[1]) + ' B');
      });
    }
    function counters() {
      txt($('tb-g'), st.g); txt($('tb-y'), st.y); txt($('tb-r'), st.r);
      txt($('tb-t'), (st.t * 1000).toFixed(0));
    }
    /* advance buckets by dts simulated seconds */
    function refill(dts) {
      if (P.mode === 'sr') {
        st.tc += P.cir * dts;
        if (st.tc > P.cbs) { st.te = Math.min(P.e, st.te + st.tc - P.cbs); st.tc = P.cbs; }
      } else {
        st.tc = Math.min(P.cbs, st.tc + P.cir * dts);
        st.te = Math.min(P.e, st.te + P.pir * dts);
      }
    }
    function colour(L) {
      if (P.mode === 'sr') {
        if (st.tc >= L) { st.tc -= L; return 'G'; }
        if (st.te >= L) { st.te -= L; return 'Y'; }
        return 'R';
      }
      if (st.te < L) return 'R';
      if (st.tc < L) { st.te -= L; return 'Y'; }
      st.tc -= L; st.te -= L; return 'G';
    }
    function droplet(x) {
      var c = S.el('circle', { cx: x + 35 + (Math.random() * 30 - 15), cy: 96, r: 3, 'class': 'svg-fill-c1' }, drops);
      c._age = 0; c._y = 96;
    }
    var anim = new CJ.Animator({
      root: root, autoplay: 'visible', speeds: [0.5, 1, 2, 4],
      onReset: function () { read(); reset(); },
      onFrame: function (dt) {
        var dts = dt / SLOW;
        /* tokens: one droplet per 500 bytes */
        st.accC += P.cir * dts / 500;
        st.accE += (P.mode === 'tr' ? P.pir : 0) * dts / 500;
        while (st.accC >= 1) { st.accC -= 1; droplet(tanks.C.x); }
        while (st.accE >= 1) { st.accE -= 1; droplet(tanks.E.x); }
        /* arrivals (spawned TRAVEL real seconds before they reach the meter) */
        var gap = P.len / (P.load * P.cir);
        st.t += dts;
        while (st.nextArr <= st.t) {
          var w = 8 + 14 * P.len / 1500;
          var p = S.rect(pkts, 20, LANE_Y - 8, w, 16, 'svg-packet', { rx: 3 });
          p._x = 20 - (st.t - st.nextArr) * SLOW * (MX - 20) / TRAVEL; p._c = null; p._fall = 0;
          live.push(p);
          st.nextArr += gap;
        }
        refill(dts);
        var v = (MX - 20) / TRAVEL;
        for (var i = live.length - 1; i >= 0; i--) {
          var q = live[i];
          q._x += v * dt;
          if (!q._c && q._x >= MX) {
            q._c = colour(P.len);
            st[q._c.toLowerCase()]++;
            q.setAttribute('class', CLS[q._c]);
            meter.setAttribute('class', 'svg-box ' + CLS[q._c]);
            lastColour = q._c;
          }
          if (q._c === 'R') { q._fall += 90 * dt; }
          q.setAttribute('x', q._c === 'R' ? MX + 8 : q._x);
          q.setAttribute('y', LANE_Y - 8 + q._fall);
          if (q._x > 630 || q._fall > 40) { q.remove(); live.splice(i, 1); }
          else if (q._c === 'R') q.setAttribute('opacity', 1 - q._fall / 45);
        }
        Array.prototype.slice.call(drops.childNodes).forEach(function (c) {
          c._y += 120 * dt;
          c.setAttribute('cy', c._y);
          if (c._y > 138) c.remove();
        });
        drawLevels(); counters();
      }
    });
    ['tb-load', 'tb-cir', 'tb-cbs', 'tb-e', 'tb-pir', 'tb-len'].forEach(function (id) {
      var fmt = {
        'tb-load': function (v) { return v.toFixed(2) + 'x CIR'; },
        'tb-cir': function (v) { return v + ' kB/s'; }, 'tb-pir': function (v) { return v + ' kB/s'; },
        'tb-cbs': function (v) { return v + ' B'; }, 'tb-e': function (v) { return v + ' B'; },
        'tb-len': function (v) { return v + ' B'; }
      }[id];
      CJ.bindRange($(id), $(id + '-o'), fmt);
      $(id).addEventListener('change', function () { read(); reset(); });
    });
    mode.addEventListener('change', function () { read(); reset(); });
    root._anim = anim;
  }

  /* ================================================================
   * W2: srTCM step by step with the real numbers of meter_demo part [1]
   * ================================================================ */
  var SR = [ /* [colour, C, E] after packets 1..24 (expected_output.txt lines 9-32) */
    ['G', 13500, 30000], ['G', 12750, 30000], ['G', 12000, 30000], ['G', 11250, 30000],
    ['G', 10500, 30000], ['G', 9750, 30000], ['G', 9000, 30000], ['G', 8250, 30000],
    ['G', 7500, 30000], ['G', 6750, 30000], ['G', 6000, 30000], ['G', 5250, 30000],
    ['G', 4500, 30000], ['G', 3750, 30000], ['G', 3000, 30000], ['G', 2250, 30000],
    ['G', 1500, 30000], ['G', 750, 30000], ['G', 0, 30000], ['Y', 750, 28500],
    ['G', 0, 28500], ['Y', 750, 27000], ['G', 0, 27000], ['Y', 750, 25500]];

  function meterStepper() {
    var root = document.getElementById('w-meter-step');
    if (!root) return;
    var svg = root.querySelector('svg');
    var BX = [40, 130], BW = 60, BY = 30, BH = 130;
    var bars = [], lv = [];
    ['C (max 15000)', 'E (max 30000)'].forEach(function (n, k) {
      S.rect(svg, BX[k], BY, BW, BH, 'tank', { rx: 0 });
      bars.push(S.rect(svg, BX[k] + 1, BY + BH, BW - 2, 0, k ? 'qy' : 'qg', { rx: 0, opacity: 0.6 }));
      S.text(svg, BX[k] + BW / 2, BY + BH + 16, n, 'svg-label center small');
      lv.push(S.text(svg, BX[k] + BW / 2, BY - 10, '', 'svg-label center small mono'));
    });
    S.text(svg, 240, 30, 'packets 1..24 (1500 B every 0.75 ms = 2x CIR)', 'svg-label small muted');
    var cells = [];
    for (var i = 0; i < 24; i++) {
      var x = 240 + (i % 12) * 32, y = 46 + Math.floor(i / 12) * 44;
      cells.push(S.rect(svg, x, y, 26, 26, 'svg-slot', { rx: 4 }));
      S.text(svg, x + 13, y + 36, String(i + 1), 'svg-label center small muted');
    }
    var note = S.text(svg, 240, 160, '', 'svg-label small');
    var note2 = S.text(svg, 240, 178, '', 'svg-label small');

    function show(n, extra) {
      var c = n ? SR[n - 1][1] : 15000, e = n ? SR[n - 1][2] : 30000;
      if (extra === 'steady') { c = 0; e = 0; }
      var hc = BH * c / 15000, he = BH * e / 30000;
      bars[0].setAttribute('y', BY + BH - hc); bars[0].setAttribute('height', hc);
      bars[1].setAttribute('y', BY + BH - he); bars[1].setAttribute('height', he);
      txt(lv[0], c + ' B'); txt(lv[1], e + ' B');
      cells.forEach(function (r, k) {
        r.setAttribute('class', k < n ? CLS[SR[k][0]] : 'svg-slot');
        r.classList.toggle('svg-highlight', k === n - 1);
      });
    }
    var steps = [
      { caption: '<code>rte_meter_srtcm_config()</code> fills both buckets: C = CBS = 15000, E = EBS = 30000.',
        run: function (ctx, cur) { if (cur) { show(0); txt(note, 'no packet yet'); txt(note2, ''); } } },
      { caption: 'Packet 1 at t = 0.75 ms: the meter earned 750 bytes, but C is already full (the extra spills into E, also full). C &ge; 1500, so <span class="chip g">G</span> and C loses 1500: 13500.',
        run: function (ctx, cur) { if (cur) { show(1); txt(note, 'per packet: +750 earned, -1500 spent'); txt(note2, 'C falls by 750 per packet'); } } },
      { caption: 'Packet 10: still green, C = 6750. Every packet costs a net 750 bytes of C.',
        run: function (ctx, cur) { if (cur) { show(10); txt(note, '13500 - 9 x 750 = 6750'); txt(note2, ''); } } },
      { caption: 'Packet 18: C = 750.',
        run: function (ctx, cur) { if (cur) { show(18); txt(note, 'C = 750, E untouched = 30000'); txt(note2, ''); } } },
      { caption: 'Packet 19: C had 750 and earned 750 = 1500, just enough: <span class="chip g">G</span>, C = 0.',
        predict: { question: 'Packet 19 arrives. C holds 750 bytes and the meter adds 750 for the last 0.75 ms. What colour?', options: ['Green', 'Yellow', 'Red'], answer: 0,
          explain: 'The check adds the earned tokens first, then compares: 750 + 750 = 1500 &ge; 1500, so green, and C drops to 0.' },
        run: function (ctx, cur) { if (cur) { show(19); txt(note, 'C = 0: the committed bucket is empty'); txt(note2, ''); } } },
      { caption: 'Packet 20: C = 0 + 750 = 750 &lt; 1500, so the meter tries E: 30000 &ge; 1500, <span class="chip y">Y</span>, E = 28500. C keeps its 750.',
        predict: { question: 'Packet 20: C has 0 and earns 750. E holds 30000. What colour?', options: ['Green', 'Yellow', 'Red'], answer: 1,
          explain: 'C (750) cannot hold a 1500-byte packet, E can: yellow. Only E is charged; C keeps its 750.' },
        run: function (ctx, cur) { if (cur) { show(20); txt(note, 'yellow is paid from E'); txt(note2, ''); } } },
      { caption: 'Packet 21: C = 750 + 750 = 1500: <span class="chip g">G</span> again. From now on the meter alternates green and yellow.',
        run: function (ctx, cur) { if (cur) { show(21); txt(note, 'G, Y, G, Y ... each yellow costs E 1500'); txt(note2, ''); } } },
      { caption: 'Packet 24: E = 25500. Exactly what part [1] of the output shows, line by line.',
        run: function (ctx, cur) { if (cur) { show(24); txt(note, 'E falls by 1500 every 2 packets'); txt(note2, 'and nothing refills it: C never overflows now'); } } },
      { caption: 'After 20 yellow packets (30000 / 1500) E is empty, at packet 58. From then on: G, R, G, R. Part [2] of the output: 76 G, 20 Y, 37 R in the first 100 ms, then 66 G, 0 Y, 67 R in every window.',
        predict: { question: 'E refills only with tokens that overflow from C. Under this steady 2x overload, what does the second packet of each pair become in the long run?', options: ['Yellow', 'Red', 'Green'], answer: 1,
          explain: 'C never reaches CBS again, so nothing spills into E. Once E is drained, every packet that does not fit C is red: srTCM shows no yellow in steady state.' },
        run: function (ctx, cur) { if (cur) { show(24, 'steady'); txt(note, 'steady state: C and E both near 0'); txt(note2, '66 G / 0 Y / 67 R per 100 ms window'); } } }
    ];
    new CJ.Stepper(root, { steps: steps, interval: 2600 });
  }

  /* ================================================================
   * Colour shares chart (meter_demo part [3], lines 49-55)
   * ================================================================ */
  var SHARES = {
    loads: ['0.5', '0.9', '1', '1.25', '1.5', '2', '3'],
    sr: [[100, 0, 0], [100, 0, 0], [100, 0, 0], [80, 0, 20], [67, 0, 33], [50, 0, 50], [33, 0, 67]],
    tr: [[100, 0, 0], [100, 0, 0], [100, 0, 0], [80, 20, 0], [67, 33, 0], [50, 25, 25], [33, 17, 50]],
    r4: [[100, 0, 0], [100, 0, 0], [100, 0, 0], [80, 20, 0], [67, 33, 0], [50, 25, 25], [33, 17, 50]]
  };
  function sharesChart() {
    var fig = document.getElementById('f-shares');
    if (!fig) return;
    var svg = fig.querySelector('svg');
    var names = [['sr', 'srTCM'], ['tr', 'trTCM (RFC 2698)'], ['r4', 'RFC 4115']];
    var Y0 = 30, H = 160, BW = 22, GAP = 5;
    names.forEach(function (n, gi) {
      var gx = 40 + gi * 205;
      S.text(svg, gx + 95, 16, n[1], 'svg-label center small bold');
      SHARES[n[0]].forEach(function (row, i) {
        var x = gx + i * (BW + GAP), y = Y0;
        ['qg', 'qy', 'qr'].forEach(function (c, k) {
          var h = H * row[k] / 100;
          if (h <= 0) return;
          var r = S.rect(svg, x, y, BW, h, c, { rx: 0 });
          S.el('title', { text: n[1] + ' at ' + SHARES.loads[i] + 'x CIR: green ' + row[0] + '%, yellow ' + row[1] + '%, red ' + row[2] + '%' }, r);
          y += h;
        });
        S.text(svg, x + BW / 2, Y0 + H + 14, SHARES.loads[i], 'svg-label center small');
      });
    });
    S.text(svg, 320, Y0 + H + 34, 'offered load (x CIR)', 'svg-label center small muted');
    S.line(svg, 34, Y0, 34, Y0 + H, 'axis');
    S.text(svg, 30, Y0 + 4, '100%', 'svg-label small', { 'text-anchor': 'end' });
    S.text(svg, 30, Y0 + H, '0', 'svg-label small', { 'text-anchor': 'end' });
    [['qg', 'green'], ['qy', 'yellow'], ['qr', 'red']].forEach(function (l, k) {
      S.rect(svg, 440 + k * 64, 228, 12, 12, l[0], { rx: 2 });
      S.text(svg, 456 + k * 64, 238, l[1], 'svg-label small');
    });
  }

  /* ================================================================
   * W3: simplified rte_sched model
   * ================================================================ */
  function schedWidget() {
    var root = document.getElementById('w-sched');
    if (!root) return;
    var svg = root.querySelector('svg');
    var $ = function (id) { return document.getElementById(id); };
    var NP = 4, QMAX = 8, PKT = 1000, FR = 1024 /* pkt + 24 B frame overhead */, PORT = 1000000, SLOW = 20, TCP = 0.04, TB = 3000;
    var cfg = {}, st;
    var ui = [];
    var PX = 14, PW = 150;
    for (var p = 0; p < NP; p++) {
      var x = PX + p * (PW + 6), u = { q: [], qf: [] };
      S.rect(svg, x, 10, PW, 210, 'svg-box c5', { rx: 6 });
      u.title = S.text(svg, x + PW / 2, 26, 'pipe ' + p, 'svg-label center small bold');
      for (var q = 0; q < 5; q++) {
        var qx = x + 10 + q * 27;
        u.q.push(S.rect(svg, qx, 50, 20, 120, 'svg-slot', { rx: 2 }));
        u.qf.push(S.rect(svg, qx + 1, 170, 18, 0, q ? 'svg-fill-c2' : 'svg-fill-c3', { rx: 0 }));
        S.text(svg, qx + 10, 182, q ? 'BE' + (q - 1) : 'TC0', 'svg-label center small');
      }
      S.text(svg, x + 10, 44, 'strict', 'svg-label small muted');
      S.text(svg, x + 50, 44, 'WRR', 'svg-label small muted');
      S.rect(svg, x + 10, 194, PW - 20, 7, 'svg-slot', { rx: 2 });
      u.tok = S.rect(svg, x + 10, 194, 0, 7, 'svg-fill-c1', { rx: 2 });
      S.rect(svg, x + 10, 206, PW - 20, 5, 'svg-slot', { rx: 2 });
      u.cred = S.rect(svg, x + 10, 206, 0, 5, 'svg-fill-c3', { rx: 2 });
      /* tick on the credit bar: the cost of one frame (1024 B) */
      u.tick = S.rect(svg, x + 10, 203, 2, 11, 'svg-fill-c4');
      ui.push(u);
    }
    S.text(svg, 14, 236, 'blue bar: pipe token bucket (3000 B)   orange bar: TC0 credits this 40 ms period (tick = one 1024 B frame)', 'svg-label small muted');
    var port = S.rect(svg, 260, 258, 120, 40, 'svg-box c4');
    S.text(svg, 320, 270, 'port 1 MB/s', 'svg-label center small bold');
    var portTxt = S.text(svg, 320, 288, '', 'svg-label center small mono');
    var sent = S.group(svg);
    S.text(svg, 400, 282, '1000 B + 24 B overhead per frame', 'svg-label small muted');

    function read() {
      cfg.cap = +$('sc-tc0').value / 100;
      cfg.w = $('sc-wrr').value.split(',').map(Number);
      cfg.p0 = +$('sc-p0').value * 1000;
      cfg.light = $('sc-load').value === 'light';
    }
    function rate(p) { return p === 0 ? cfg.p0 : 400000; }
    function reset() {
      st = { t: 0, slot: 0, rr: 0, period: 0, link: 0, pipes: [] };
      for (var p = 0; p < NP; p++) {
        st.pipes.push({ tok: TB, cred: 0, credBE: 0, q: [0, 0, 0, 0, 0], acc: [0, 0, 0, 0, 0], vt: [0, 0, 0, 0], bytes: 0, tc0: 0, be: 0, drop: 0 });
      }
      newPeriod();
      S.clear(sent);
      draw();
    }
    function newPeriod() {
      /* like rte_sched: TC credits are RESET to tc_rate x tc_period each
       * period, never accumulated. TC0 gets cap x pipe rate, BE the pipe rate. */
      st.pipes.forEach(function (pp, p) { pp.cred = cfg.cap * rate(p) * TCP; pp.credBE = rate(p) * TCP; });
    }
    function step1ms() {
      var dts = 0.001;
      st.t += dts;
      if (Math.floor(st.t / TCP) !== st.period) { st.period = Math.floor(st.t / TCP); newPeriod(); }
      st.pipes.forEach(function (pp, p) {
        pp.tok = Math.min(TB, pp.tok + rate(p) * dts);
        var off = [cfg.light ? 20000 : 1000000, 150000, 150000, 150000, 150000];
        for (var q = 0; q < 5; q++) {
          pp.acc[q] += off[q] * dts / PKT;
          while (pp.acc[q] >= 1) { pp.acc[q] -= 1; if (pp.q[q] < QMAX) pp.q[q]++; else pp.drop++; }
        }
      });
      /* the link drains PORT bytes/s; a frame leaves when a whole one fits */
      st.link = Math.min(st.link + PORT * dts, 2 * FR);
      if (st.link < FR) { st.last = null; return; }
      /* one port slot: visit pipes round robin, like grinders */
      for (var k = 0; k < NP; k++) {
        var p = (st.rr + k) % NP, pp = st.pipes[p];
        if (pp.tok < FR) continue;
        var pick = -1;
        if (pp.q[0] > 0 && pp.cred >= FR) pick = 0;
        else if (pp.credBE >= FR) {
          var best = -1;
          for (var b = 0; b < 4; b++) if (pp.q[b + 1] > 0 && (best < 0 || pp.vt[b] < pp.vt[best])) best = b;
          if (best >= 0) { pick = best + 1; pp.vt[best] += 1 / cfg.w[best]; }
        }
        if (pick < 0) continue;
        pp.q[pick]--; pp.tok -= FR; pp.bytes += PKT; st.link -= FR;
        if (pick === 0) { pp.cred -= FR; pp.tc0 += PKT; } else { pp.credBE -= FR; pp.be += PKT; }
        st.rr = (p + 1) % NP;
        st.last = { p: p, q: pick };
        return;
      }
      st.last = null;
    }
    function draw() {
      st.pipes.forEach(function (pp, p) {
        var u = ui[p];
        for (var q = 0; q < 5; q++) {
          var h = 118 * pp.q[q] / QMAX;
          u.qf[q].setAttribute('y', 169 - h); u.qf[q].setAttribute('height', h);
          u.q[q].classList.toggle('svg-highlight', !!(st.last && st.last.p === p && st.last.q === q));
        }
        u.tok.setAttribute('width', (PW - 20) * pp.tok / TB);
        var cmax = Math.max(1, cfg.cap * rate(p) * TCP);
        u.cred.setAttribute('width', (PW - 20) * Math.max(0, pp.cred) / cmax);
        u.tick.setAttribute('x', u.cred.getAttribute('x') * 1 + Math.min(PW - 22, (PW - 20) * FR / cmax));
        txt(u.title, 'pipe ' + p + ' (' + rate(p) / 1000 + ' kB/s)');

      });
      txt(portTxt, st.last ? 'pipe ' + st.last.p + ' ' + (st.last.q ? 'BE' + (st.last.q - 1) : 'TC0') : 'idle');
      port.setAttribute('class', 'svg-box ' + (st.last ? 'c4' : 'ghost'));
      stats();
    }
    var statRow = $('sc-stats');
    function stats() {
      var t = Math.max(st.t, 1e-9), h = '', tc0 = 0, be = 0;
      st.pipes.forEach(function (pp, p) {
        tc0 += pp.tc0; be += pp.be;
        h += '<div class="stat"><div class="stat-label">pipe ' + p + '</div><div class="stat-value">' +
          Math.round(pp.bytes / t / 1000) + '</div><div class="stat-unit">kB/s</div></div>';
      });
      h += '<div class="stat"><div class="stat-label">TC0 / BE</div><div class="stat-value">' + Math.round(tc0 / t / 1000) +
        ' / ' + Math.round(be / t / 1000) + '</div><div class="stat-unit">kB/s</div></div>';
      var starved = [];
      st.pipes.forEach(function (pp, p) { if (cfg.cap * rate(p) * TCP < FR) starved.push(p); });
      h += '<div class="stat"><div class="stat-label">TC0 starved</div><div class="stat-value">' +
        (starved.length ? 'pipe ' + starved.join(', ') : 'none') + '</div><div class="stat-unit">credits/period &lt; 1024 B</div></div>';
      var b1 = st.pipes[1];
      h += '<div class="stat"><div class="stat-label">sim time</div><div class="stat-value" id="sc-time">' + t.toFixed(2) +
        '</div><div class="stat-unit">s</div></div>';
      statRow.innerHTML = h;
      void b1;
    }
    var acc = 0;
    var anim = new CJ.Animator({
      root: root, autoplay: 'visible', speeds: [1, 2, 4, 8],
      onReset: function () { read(); reset(); acc = 0; },
      onFrame: function (dt) {
        acc += dt / SLOW;
        var n = 0;
        while (acc >= 0.001 && n < 400) { acc -= 0.001; step1ms(); n++; }
        draw();
      }
    });
    CJ.bindRange($('sc-tc0'), $('sc-tc0-o'), function (v) { return v + '%'; });
    ['sc-tc0', 'sc-wrr', 'sc-p0', 'sc-load'].forEach(function (id) {
      $(id).addEventListener('change', function () { read(); reset(); });
    });
    root._anim = anim;
  }

  /* ================================================================
   * W5: RED curve + EWMA trace
   * ================================================================ */
  var RED_MEAS = [[0, 0], [8, 0], [16, 0], [24, 0], [32, 0], [40, 0.0084], [48, 0.0165], [56, 0.0250],
    [64, 0.0326], [72, 0.0407], [80, 0.0489], [88, 0.0560], [96, 0.0643], [104, 0.0723], [112, 0.0800],
    [120, 0.0878]];
  var EWMA_MEAS = { /* part [2], lines 161-185: arrival -> [wq9, wq2] */
    9: [[10, 1.9], [50, 9.3], [100, 17.8], [150, 25.4], [200, 32.4], [250, 38.7], [300, 44.4], [350, 41.2],
      [400, 38.3], [450, 35.6], [500, 33.2], [550, 31.1], [600, 29.1], [650, 27.3], [700, 25.7], [750, 24.3],
      [800, 22.9], [850, 21.7], [900, 20.6], [950, 28.0], [1000, 34.7], [1050, 40.8], [1100, 46.3], [1150, 51.3], [1200, 55.9]],
    2: [[10, 94.4], [50, 100], [300, 100], [350, 10], [900, 10], [950, 100], [1200, 100]]
  };
  function redWidget() {
    var root = document.getElementById('w-red');
    if (!root) return;
    var svg = root.querySelector('svg');
    var $ = function (id) { return document.getElementById(id); };
    var A = { x: 60, y: 20, w: 550, h: 160 }, B = { x: 60, y: 240, w: 515, h: 140 };
    var QMAX = 160, gTop = S.group(svg), gBot = S.group(svg), sel = {};
    function render() {
      var mn = +$('rd-min').value, mx = +$('rd-max').value, inv = +$('rd-maxp').value, wq = +$('rd-wq').value;
      if (mx <= mn) { mx = mn + 4; $('rd-max').value = mx; txt($('rd-max-o'), mx); }
      var maxp = 1 / inv, ytop = Math.min(1, Math.max(0.12, maxp * 1.3));
      S.clear(gTop); S.clear(gBot);
      function X(q) { return A.x + A.w * q / QMAX; }
      function Y(p) { return A.y + A.h - A.h * Math.min(p, ytop) / ytop; }
      /* axes and grid */
      for (var q = 0; q <= QMAX; q += 20) {
        S.line(gTop, X(q), A.y, X(q), A.y + A.h, 'grid-line');
        S.text(gTop, X(q), A.y + A.h + 14, String(q), 'svg-label center small');
      }
      [0, ytop / 2, ytop].forEach(function (p) {
        S.text(gTop, A.x - 6, Y(p) + 4, p.toFixed(p < 0.1 ? 3 : 2), 'svg-label small', { 'text-anchor': 'end' });
      });
      S.line(gTop, A.x, A.y + A.h, A.x + A.w, A.y + A.h, 'axis');
      S.line(gTop, A.x, A.y, A.x, A.y + A.h, 'axis');
      S.text(gTop, A.x + A.w / 2, A.y + A.h + 30, 'average queue length (packets)', 'svg-label center small muted');
      S.text(gTop, A.x + 6, A.y + 10, 'drop probability', 'svg-label small muted');
      /* forced-drop band */
      if (mx < QMAX) {
        S.rect(gTop, X(mx), A.y, X(QMAX) - X(mx), A.h, 'qr', { rx: 0, opacity: 0.15 });
        S.text(gTop, (X(mx) + X(QMAX)) / 2, A.y + 24, 'p = 1 (forced)', 'svg-label center small');
      }
      var d = 'M' + X(0) + ',' + Y(0) + ' L' + X(mn) + ',' + Y(0) + ' L' + X(Math.min(mx, QMAX)) + ',' + Y(maxp * (Math.min(mx, QMAX) - mn) / (mx - mn));
      if (mx < QMAX) d += ' L' + X(mx) + ',' + Y(ytop) + ' L' + X(QMAX) + ',' + Y(ytop);
      S.path(gTop, d, 'curve svg-stroke-c1');
      var match = mn === 32 && mx === 128 && inv === 10;
      if (match) RED_MEAS.forEach(function (m) {
        S.el('circle', { cx: X(m[0]), cy: Y(m[1]), r: 4, 'class': 'measured' }, gTop);
      });
      /* bottom: EWMA trace */
      function BX(i) { return B.x + B.w * i / 1200; }
      function BY(v) { return B.y + B.h - B.h * v / 120; }
      [0, 300, 600, 900, 1200].forEach(function (i) {
        S.line(gBot, BX(i), B.y, BX(i), B.y + B.h, 'grid-line');
        S.text(gBot, BX(i), B.y + B.h + 14, String(i), 'svg-label center small');
      });
      [0, 50, 100].forEach(function (v) { S.text(gBot, B.x - 6, BY(v) + 4, String(v), 'svg-label small', { 'text-anchor': 'end' }); });
      S.line(gBot, B.x, B.y + B.h, B.x + B.w, B.y + B.h, 'axis');
      S.line(gBot, B.x, B.y, B.x, B.y + B.h, 'axis');
      S.text(gBot, B.x + B.w / 2, B.y + B.h + 30, 'arrival number', 'svg-label center small muted');
      [[mn, 'min_th'], [mx, 'max_th']].forEach(function (t) {
        if (t[0] <= 120) {
          S.line(gBot, B.x, BY(t[0]), B.x + B.w, BY(t[0]), 'svg-line', { 'stroke-dasharray': '4 4' });
          S.text(gBot, B.x + B.w + 4, BY(t[0]) + 4, t[1], 'svg-label small muted');
        }
      });
      var dq = 'M' + BX(0) + ',' + BY(0), da = dq, avg = 0, wqv = Math.pow(2, -wq), at300 = 0, reach = null;
      for (var i = 1; i <= 1200; i++) {
        var qq = i <= 300 ? 100 : (i > 900 ? 100 : 10);
        avg += (qq - avg) * wqv;
        dq += ' L' + BX(i) + ',' + BY(qq);
        da += ' L' + BX(i) + ',' + BY(avg);
        if (i === 300) at300 = avg;
        if (reach === null && avg >= mn) reach = i;
      }
      S.path(gBot, dq, 'curve svg-stroke-c7', { 'stroke-width': 1.5 });
      S.path(gBot, da, 'curve svg-stroke-c1');
      S.text(gBot, B.x + 6, B.y + 10, 'grey: instantaneous queue  blue: EWMA average (wq = 2^-' + wq + ')', 'svg-label small muted');
      if (EWMA_MEAS[wq]) EWMA_MEAS[wq].forEach(function (m) {
        S.el('circle', { cx: BX(m[0]), cy: BY(m[1]), r: 3.5, 'class': 'measured' }, gBot);
      });
      var p80 = 80 < mn ? 0 : 80 >= mx ? 1 : maxp * (80 - mn) / (mx - mn);
      $('rd-stats').innerHTML =
        '<div class="stat"><div class="stat-label">p at avg 80</div><div class="stat-value">' + p80.toFixed(4) + '</div></div>' +
        '<div class="stat"><div class="stat-label">avg after 300 x 100</div><div class="stat-value">' + at300.toFixed(1) + '</div></div>' +
        '<div class="stat"><div class="stat-label">arrivals to reach min_th</div><div class="stat-value">' + (reach === null ? 'never' : reach) + '</div></div>' +
        '<div class="stat"><div class="stat-label">measured dots</div><div class="stat-value">' + ((match ? 1 : 0) + (EWMA_MEAS[wq] ? 1 : 0)) + ' / 2</div></div>';
    }
    CJ.bindRange($('rd-min'), $('rd-min-o'), null, render);
    CJ.bindRange($('rd-max'), $('rd-max-o'), null, render);
    CJ.bindRange($('rd-maxp'), $('rd-maxp-o'), function (v) { return '1/' + v; }, render);
    CJ.bindRange($('rd-wq'), $('rd-wq-o'), null, render);
    void sel;
  }

  CJ.ready(function () {
    [bucketWidget, meterStepper, sharesChart, schedWidget, redWidget].forEach(function (f) {
      try { f(); } catch (e) { console.error('ch21 widget', f.name, e); }
    });
  });
})();
