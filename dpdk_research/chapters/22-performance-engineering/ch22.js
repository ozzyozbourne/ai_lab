/* Chapter 22 widgets and charts. Vanilla JS on CourseJS, works from file://.
 * Colours come only from CSS classes / variables, so light and dark work.
 *
 *  W1 cycle-budget bar      (interactive: drag or click cost tokens)
 *  W2 prefetch pipeline     (interactive: distance / latency sliders)
 *  W3 latency histogram     (interactive: noisy toggle, rate, mean vs pXX)
 *  W4 Rx interrupt stepper  (predict, then step; re-poll on/off)
 *  Charts from the captured numbers in DATA (code/expected_output.txt).
 */
(function () {
  'use strict';
  var CJ = window.CourseJS;
  var S = CJ.svg;
  var DATA = window.CH22_DATA || {};
  function $(id) { return document.getElementById(id); }
  function txt(el, s) { if (el) el.textContent = s; }
  function fmt(v, d) { return CJ.fmt(v, d == null ? 1 : d); }

  /* ------------------------------------------------------------------
   * Generic line chart: series [{name, cls, pts:[{x,y,lo,hi}]}]
   * opts {logx, xlab, ylab, ymin, ymax, xticks, yticks, w, h}
   * ------------------------------------------------------------------ */
  function lineChart(svg, series, o) {
    S.clear(svg);
    var W = o.w || 640, H = o.h || 280, L = 56, R = 16, T = 18, B = 44;
    svg.setAttribute('viewBox', '0 0 ' + W + ' ' + H);
    var xs = [], ys = [];
    series.forEach(function (s) { s.pts.forEach(function (p) { xs.push(p.x); ys.push(p.hi != null ? p.hi : p.y); ys.push(p.lo != null ? p.lo : p.y); }); });
    var x0 = o.xmin != null ? o.xmin : Math.min.apply(null, xs), x1 = o.xmax != null ? o.xmax : Math.max.apply(null, xs);
    var y0 = o.ymin != null ? o.ymin : 0, y1 = o.ymax != null ? o.ymax : Math.max.apply(null, ys) * 1.08;
    function fx(x) {
      if (o.logx) return L + (Math.log(x) - Math.log(x0)) / (Math.log(x1) - Math.log(x0)) * (W - L - R);
      return L + (x - x0) / (x1 - x0) * (W - L - R);
    }
    function fy(y) {
      if (o.logy) return H - B - (Math.log(y) - Math.log(y0)) / (Math.log(y1) - Math.log(y0)) * (H - T - B);
      return H - B - (y - y0) / (y1 - y0) * (H - T - B);
    }
    (o.yticks || []).forEach(function (t) {
      S.line(svg, L, fy(t), W - R, fy(t), 'svg-grid');
      S.text(svg, L - 6, fy(t) + 4, String(t), 'svg-label small muted', { 'text-anchor': 'end' });
    });
    (o.xticks || []).forEach(function (t) {
      var lab = typeof t === 'object' ? t.l : String(t), v = typeof t === 'object' ? t.v : t;
      S.line(svg, fx(v), H - B, fx(v), H - B + 4, 'svg-line');
      S.text(svg, fx(v), H - B + 16, lab, 'svg-label small muted', { 'text-anchor': 'middle' });
    });
    S.line(svg, L, H - B, W - R, H - B, 'svg-line');
    S.line(svg, L, T, L, H - B, 'svg-line');
    S.text(svg, (L + W - R) / 2, H - 8, o.xlab || '', 'svg-label small', { 'text-anchor': 'middle' });
    S.text(svg, 14, (T + H - B) / 2, o.ylab || '', 'svg-label small', { 'text-anchor': 'middle', transform: 'rotate(-90 14 ' + (T + H - B) / 2 + ')' });
    series.forEach(function (s, si) {
      var d = '';
      s.pts.forEach(function (p, i) {
        d += (i ? ' L' : 'M') + fx(p.x).toFixed(1) + ',' + fy(p.y).toFixed(1);
        if (p.lo != null && p.hi != null && p.hi > p.lo) {
          S.line(svg, fx(p.x), fy(p.lo), fx(p.x), fy(p.hi), 'ch22-err ' + s.cls);
          S.line(svg, fx(p.x) - 3, fy(p.lo), fx(p.x) + 3, fy(p.lo), 'ch22-err ' + s.cls);
          S.line(svg, fx(p.x) - 3, fy(p.hi), fx(p.x) + 3, fy(p.hi), 'ch22-err ' + s.cls);
        }
      });
      S.path(svg, d, 'ch22-series ' + s.cls, { fill: 'none' });
      s.pts.forEach(function (p) {
        var c = S.el('circle', { cx: fx(p.x), cy: fy(p.y), r: 3.4, 'class': 'ch22-dot ' + s.cls }, svg);
        S.el('title', { text: s.name + ': x=' + p.x + ', y=' + p.y + (p.lo != null ? ' (min ' + p.lo + ', max ' + p.hi + ')' : '') }, c);
      });
      var ly = T + 6 + si * 16;
      S.line(svg, W - R - 210, ly, W - R - 190, ly, 'ch22-series ' + s.cls);
      S.text(svg, W - R - 184, ly + 4, s.name, 'svg-label small');
    });
    return { fx: fx, fy: fy };
  }

  function charts() {
    var b = $('chart-burst');
    if (b && DATA.burst) {
      lineChart(b, [
        { name: 'testpmd io, 2 net_null ports (ch22)', cls: 's1',
          pts: DATA.burst.map(function (r) { return { x: r[0], y: r[1], lo: r[2], hi: r[3] }; }) },
        { name: 'burst_sweep.c, 1 net_null port (ch8)', cls: 's2',
          pts: DATA.burst_ch8.map(function (r) { return { x: r[0], y: r[1] }; }) }
      ], { logx: true, xlab: 'burst size (packets per rte_eth_rx_burst call, log scale)', ylab: 'cycles per packet (median of 5)',
           xticks: [1, 2, 4, 8, 16, 32, 64, 128], yticks: [0, 20, 40, 60, 80, 100, 120], ymax: 132 });
    }
    var l = $('chart-ladder');
    if (l && DATA.ladder) {
      lineChart(l, [{ name: 'random dependent load (median of 5)', cls: 's1',
        pts: DATA.ladder.map(function (r) { return { x: r[0], y: r[1], lo: r[2], hi: r[3] }; }) }],
        { logx: true, logy: true, ymin: 1, ymax: 300, xlab: 'working-set size (log scale)', ylab: 'ns per load (log scale)',
          xticks: [{ v: 32, l: '32K' }, { v: 128, l: '128K' }, { v: 512, l: '512K' }, { v: 2048, l: '2M' }, { v: 8192, l: '8M' },
                   { v: 32768, l: '32M' }, { v: 131072, l: '128M' }, { v: 262144, l: '256M' }],
          yticks: [1, 2, 5, 10, 20, 50, 100, 200] });
    }
    var p = $('chart-prefetch');
    if (p && DATA.pf4k) {
      function pts(a) { return a.map(function (r) { return { x: r[0] + 1, y: r[1], lo: r[2], hi: r[3] }; }); }
      /* y-domain must include the max of every error bar (d=0 on 4 KB pages
       * reaches ~72), or the bar is drawn above the plot and clipped */
      var pfMax = 0;
      DATA.pf4k.concat(DATA.pfhuge || []).forEach(function (r) { pfMax = Math.max(pfMax, r[3] != null ? r[3] : r[1]); });
      var pfTop = Math.max(52, Math.ceil(pfMax * 1.06 / 10) * 10), pfTicks = [];
      for (var tk = 0; tk <= pfTop; tk += 10) pfTicks.push(tk);
      lineChart(p, [
        { name: '4 KB pages (--no-huge)', cls: 's1', pts: pts(DATA.pf4k) },
        { name: '2 MB hugepages (-m 128)', cls: 's2', pts: pts(DATA.pfhuge) }
      ], { logx: true, xlab: 'prefetch distance (log scale, plotted at d+1; 0 = no prefetch)', ylab: 'cycles per element',
           xticks: [{ v: 1, l: '0' }, { v: 2, l: '1' }, { v: 5, l: '4' }, { v: 17, l: '16' }, { v: 65, l: '64' },
                    { v: 257, l: '256' }, { v: 1025, l: '1K' }, { v: 4097, l: '4K' }, { v: 16385, l: '16K' }, { v: 65537, l: '64K' }],
           yticks: pfTicks, ymax: pfTop });
    }
  }

  /* ------------------------------------------------------------------
   * W1: cycle budget. Budget = clock / packet rate. Tokens are costs
   * measured on this VM (see the table under the widget).
   * ------------------------------------------------------------------ */
  function budgetWidget() {
    var root = $('w-budget');
    if (!root) return;
    var svg = root.querySelector('svg');
    var TOK = DATA.tokens || [];
    var rateSel = $('bud-rate'), clk = $('bud-clk'), clkOut = $('bud-clk-out'), sizeSel = $('bud-size');
    var pal = $('bud-palette');
    var used = [];                         /* indices into TOK */
    var BH = 46;

    TOK.forEach(function (t, i) {
      var b = document.createElement('button');
      b.type = 'button'; b.className = 'btn small ch22-token tk-' + t.c;
      b.draggable = true;
      b.textContent = '+ ' + t.n + ' (' + t.cyc + ')';
      b.title = t.src;
      b.addEventListener('click', function () { used.push(i); draw(); });
      b.addEventListener('dragstart', function (e) { e.dataTransfer.setData('text/plain', String(i)); });
      pal.appendChild(b);
    });
    svg.addEventListener('dragover', function (e) { e.preventDefault(); });
    svg.addEventListener('drop', function (e) {
      e.preventDefault();
      var i = parseInt(e.dataTransfer.getData('text/plain'), 10);
      if (!isNaN(i)) { used.push(i); draw(); }
    });
    $('bud-clear').addEventListener('click', function () { used = []; draw(); });
    $('bud-preset').addEventListener('click', function () {
      /* a minimal forwarder: rx+tx in bursts of 32, one header read (L1 after
       * prefetch), one L2-resident lookup */
      used = [0, 1, 2, 5]; draw();
    });
    CJ.bindRange(clk, clkOut, function (v) { return (+v).toFixed(1) + ' GHz'; }, draw);
    rateSel.addEventListener('change', draw);
    sizeSel.addEventListener('change', draw);

    /* split text into lines of at most n characters, at spaces */
    function wrap(str, n) {
      var out = [], line = '';
      str.split(' ').forEach(function (w) {
        if (line && (line + ' ' + w).length > n) { out.push(line); line = w; }
        else line = line ? line + ' ' + w : w;
      });
      if (line) out.push(line);
      return out;
    }

    function draw() {
      S.clear(svg);
      /* below ~600 px a 640-wide viewBox shrinks text to 5-6 px: use a
       * 360-wide picture with wrapped text instead (like the prefetch and
       * Rx-interrupt widgets) */
      var narrow = root.clientWidth > 0 && root.clientWidth < 600;
      var W = narrow ? 360 : 640, X0 = narrow ? 12 : 20, X1 = W - X0;
      var wrapN = narrow ? 54 : 200;
      var gbps = +rateSel.value, size = +sizeSel.value, ghz = +clk.value;
      var pps = gbps * 1e9 / ((size + 20) * 8);          /* +20: preamble, SFD, IFG */
      var budget = ghz * 1e9 / pps;
      var total = 0;
      used.forEach(function (i) { total += TOK[i].cyc; });
      var scaleMax = Math.max(budget, total) * 1.05;
      function sx(c) { return X0 + c / scaleMax * (X1 - X0); }
      var y = 22;
      if (narrow) {
        S.text(svg, X0, y, 'budget per packet on one core: ' + fmt(budget, 0) + ' cycles', 'svg-label bold');
        y += 17;
        S.text(svg, X0, y, '(' + fmt(pps / 1e6, 2) + ' Mpps at ' + gbps + ' Gb/s, ' + size + ' B frames)', 'svg-label small');
      } else {
        S.text(svg, X0, y, 'budget per packet on one core: ' + fmt(budget, 0) + ' cycles  (' +
          fmt(pps / 1e6, 2) + ' Mpps at ' + gbps + ' Gb/s, ' + size + ' B frames)', 'svg-label bold');
      }
      y += 22;
      S.text(svg, X0, y, narrow ? 'click cost tokens below to add them' : 'drop cost tokens here (or click them)', 'svg-label small muted');
      var BY = y + 26;
      S.rect(svg, X0, BY, sx(budget) - X0, BH, 'svg-box c2', { rx: 4 });
      if (total > budget) S.rect(svg, sx(budget), BY, sx(total) - sx(budget), BH, 'svg-box c4 dashed', { rx: 4 });
      var x = X0;
      used.forEach(function (i, k) {
        var t = TOK[i], w = Math.max(sx(t.cyc) - X0, 2);
        var g = S.group(svg, 'ch22-seg');
        var r = S.rect(g, x, BY + 6, w, BH - 12, 'svg-box ' + t.c, { rx: 3 });
        var lab = t.short || t.n;
        if (w > lab.length * 6.2 + 6) S.text(g, x + w / 2, BY + BH / 2, lab, 'svg-label small center');
        S.el('title', { text: t.n + ': ' + t.cyc + ' cycles (click to remove)' }, g);
        g.style.cursor = 'pointer';
        g.addEventListener('click', function () { used.splice(k, 1); draw(); });
        x += w;
        void r;
      });
      S.line(svg, sx(budget), BY - 10, sx(budget), BY + BH + 10, 'svg-line', { 'stroke-width': 2 });
      S.text(svg, Math.min(sx(budget), X1 - 22), BY + BH + 24, 'budget', 'svg-label small center');
      var left = budget - total;
      var msg = used.length === 0 ? ['Add the costs of one packet’s work.'] :
        left >= 0 ? ['Used ' + fmt(total, 0) + ' of ' + fmt(budget, 0) + ' cycles: ' + fmt(left, 0) + ' to spare (' + fmt(100 * total / budget, 0) + '%).'] :
        ['Over budget by ' + fmt(-left, 0) + ' cycles: one core reaches only ' + fmt(ghz * 1e3 / total, 1) + ' Mpps.',
         'You need ' + Math.ceil(total / budget) + ' cores (if the work spreads perfectly), or less work per packet.'];
      var lines = [];
      msg.forEach(function (m) { lines = lines.concat(wrap(m, wrapN)); });
      var my = BY + BH + 44;
      lines.forEach(function (l, k) {
        S.text(svg, X0, my + k * 16, l, 'svg-label small ' + (left < 0 ? 'ch22-bad' : ''));
      });
      /* height: enough for the longest (over-budget) message, so the
       * widget does not jump when tokens are added */
      var maxLines = narrow ? 4 : 2;
      svg.setAttribute('viewBox', '0 0 ' + W + ' ' + (my + Math.max(maxLines, lines.length) * 16 - 4));
      txt($('bud-cores'), used.length ? Math.max(1, Math.ceil(total / budget)) : '-');
      txt($('bud-budget'), fmt(budget, 0));
      txt($('bud-used'), fmt(total, 0));
    }
    if (window.matchMedia) {
      var mq = window.matchMedia('(max-width: 640px)');
      if (mq.addEventListener) mq.addEventListener('change', draw); else if (mq.addListener) mq.addListener(draw);
    }
    draw();
  }

  /* ------------------------------------------------------------------
   * W2: prefetch pipeline. In-order model of the prefetch_lab loop:
   * packet i waits for its line, computes C cycles, and at the start of
   * its iteration issues the prefetch for packet i+d. At most M misses
   * can be in flight (line-fill buffers). A line prefetched more than K
   * iterations early has a growing chance to be evicted again.
   * ------------------------------------------------------------------ */
  function simulate(d, Lat, C, K, M, N) {
    var issue = new Array(N), ready = new Array(N), out = [], res = [];
    function load(j, t) {
      out = out.filter(function (x) { return x > t; });
      if (out.length >= M) { out.sort(function (a, b) { return a - b; }); t = out.shift(); }
      issue[j] = t; ready[j] = t + Lat; out.push(t + Lat);
    }
    var t = 0, i;
    if (d > 0) for (i = 0; i < Math.min(d, N); i++) load(i, 0);
    for (i = 0; i < N; i++) {
      var t0 = t;
      if (d > 0 && i + d < N) load(i + d, t);
      var r, evicted = false, demand = false;
      if (d === 0) { r = t + Lat; demand = true; }
      else {
        var p = CJ.clamp((d - K) / (2 * K), 0, 1);       /* eviction odds */
        if (((i * 37) % 100) / 100 < p) { evicted = true; r = t + Lat; }
        else r = ready[i];
      }
      var start = Math.max(t, r);
      t = start + C;
      res.push({ i: i, t0: t0, issue: d === 0 || evicted ? t0 : issue[i], ready: r, start: start, end: t, demand: demand, evicted: evicted });
    }
    return { rows: res, cpp: (res[N - 1].end - res[Math.floor(N / 2)].end) / (N - 1 - Math.floor(N / 2)) };
  }

  function prefetchWidget() {
    var root = $('w-prefetch');
    if (!root) return;
    var svg = root.querySelector('svg.pf-time'), curve = root.querySelector('svg.pf-curve');
    var dIn = $('pf-d'), latIn = $('pf-lat');
    var C = 12, K = 24, M = 10, NV = 14;
    function draw() {
      var d = +dIn.value, Lat = +latIn.value;
      txt($('pf-d-out'), d === 0 ? '0 (off)' : String(d));
      txt($('pf-lat-out'), Lat + ' cyc');
      var sim = simulate(d, Lat, C, K, M, 400);
      var rows = sim.rows.slice(0, NV);
      S.clear(svg);
      /* below ~600 px a 640-wide viewBox shrinks text to 5-6 px: draw a
       * narrower picture instead so labels keep a readable size */
      var narrow = root.clientWidth > 0 && root.clientWidth < 600;
      var W = narrow ? 360 : 640, L = narrow ? 46 : 64, R = 10, T = 22, RH = 17;
      var legendRows = narrow ? 2 : 1;
      svg.setAttribute('viewBox', '0 0 ' + W + ' ' + (T + NV * RH + 10 + legendRows * 16 + 6));
      var tmax = Math.max(rows[NV - 1].end, 10);
      function fx(t) { return L + t / tmax * (W - L - R); }
      S.text(svg, 8, 14, 'time → (first ' + NV + ' packets)', 'svg-label small muted');
      rows.forEach(function (r, k) {
        var y = T + k * RH;
        S.text(svg, 8, y + 11, 'pkt ' + r.i, 'svg-label small mono');
        /* memory transfer in flight */
        S.rect(svg, fx(r.issue), y + 3, Math.max(fx(r.ready) - fx(r.issue), 1), 5, r.evicted ? 'ch22-mem-ev' : 'ch22-mem', { rx: 1 });
        if (r.start > r.t0 + 0.01) S.rect(svg, fx(r.t0), y + 9, fx(r.start) - fx(r.t0), 7, 'ch22-stall', { rx: 1 });
        S.rect(svg, fx(r.start), y + 9, Math.max(fx(r.end) - fx(r.start), 1), 7, 'ch22-work', { rx: 1 });
      });
      var ly = T + NV * RH + 10;
      /* legend: place each entry after the measured width of the previous
       * label (estimate when the SVG is not laid out yet), wrap in narrow mode */
      var lx = 8, lrow = 0;
      [['ch22-mem', 'line travelling from memory'], ['ch22-stall', 'core stalled'], ['ch22-work', 'compute'], ['ch22-mem-ev', 'evicted: fetched again']]
        .forEach(function (e) {
          var est = e[1].length * 6.4;
          if (lx > 8 && lx + 18 + est > W - 4) { lx = 8; lrow++; }
          var y = ly + lrow * 16;
          S.rect(svg, lx, y, 14, 8, e[0], { rx: 1 });
          var tEl = S.text(svg, lx + 18, y + 8, e[1], 'svg-label small');
          var wTxt = 0;
          try { wTxt = tEl.getComputedTextLength(); } catch (err) { wTxt = 0; }
          lx += 18 + Math.max(wTxt, est) + 18;
        });
      txt($('pf-cpp'), fmt(sim.cpp, 1));
      txt($('pf-gain'), fmt(simulate(0, Lat, C, K, M, 400).cpp / sim.cpp, 2) + 'x');
      var st = 0, n = 0; sim.rows.forEach(function (r) { st += r.start - r.t0; n++; });
      txt($('pf-stall'), fmt(100 * st / sim.rows[n - 1].end, 0) + '%');
      /* curve: cycles per packet for every distance, current one marked */
      var pts = [];
      for (var dd = 0; dd <= 64; dd++) pts.push({ x: dd, y: simulate(dd, Lat, C, K, M, 400).cpp });
      var ch = lineChart(curve, [{ name: 'model: cycles/packet', cls: 's1', pts: pts }],
        { w: narrow ? 360 : 640, h: 170, xmin: 0, xmax: 64, ymin: 0, ymax: Lat + C + 10, xlab: 'prefetch distance d', ylab: 'cyc/pkt',
          xticks: narrow ? [0, 8, 16, 32, 48, 64] : [0, 4, 8, 16, 24, 32, 48, 64], yticks: [0, Math.round((Lat + C) / 2), Lat + C] });
      S.el('circle', { cx: ch.fx(d), cy: ch.fy(sim.cpp), r: 7, 'class': 'ch22-mark' }, curve);
    }
    dIn.addEventListener('input', draw);
    latIn.addEventListener('input', draw);
    if (window.matchMedia) {
      var mq = window.matchMedia('(max-width: 640px)');
      if (mq.addEventListener) mq.addEventListener('change', draw); else if (mq.addListener) mq.addListener(draw);
    }
    draw();
  }

  /* ------------------------------------------------------------------
   * W3: latency histogram explorer, data from latency_hist --hist.
   * ------------------------------------------------------------------ */
  function histWidget() {
    var root = $('w-hist');
    if (!root || !DATA.lat) return;
    var svg = root.querySelector('svg');
    var noisy = $('lh-noisy'), rate = $('lh-rate'), showMean = $('lh-mean');
    function draw() {
      var key = rate.value + (noisy.checked ? '_noisy' : '_quiet');
      var h = DATA.lat[key];
      S.clear(svg);
      if (!h) { S.text(svg, 20, 40, 'no data captured for this case', 'svg-label'); return; }
      var W = 640, H = 270, L = 56, R = 14, T = 26, B = 48;
      var lo = 0.05, hi = 20000;
      function fx(us) { return L + (Math.log(us) - Math.log(lo)) / (Math.log(hi) - Math.log(lo)) * (W - L - R); }
      var maxc = 1; h.b.forEach(function (r) { maxc = Math.max(maxc, r[2]); });
      function fy(c) { return H - B - (c <= 0 ? 0 : Math.log10(c + 1) / Math.log10(maxc + 1)) * (H - T - B); }
      [0.1, 1, 10, 100, 1000, 10000].forEach(function (t) {
        S.line(svg, fx(t), T, fx(t), H - B, 'svg-grid');
        S.text(svg, fx(t), H - B + 15, t >= 1000 ? (t / 1000) + ' ms' : t + ' µs', 'svg-label small muted', { 'text-anchor': 'middle' });
      });
      S.line(svg, L, H - B, W - R, H - B, 'svg-line');
      S.text(svg, (L + W - R) / 2, H - 10, 'latency from intended send time (log scale)', 'svg-label small', { 'text-anchor': 'middle' });
      S.text(svg, 14, (T + H - B) / 2, 'packets (log)', 'svg-label small', { 'text-anchor': 'middle', transform: 'rotate(-90 14 ' + (T + H - B) / 2 + ')' });
      h.b.forEach(function (r) {
        var x0 = fx(Math.max(r[0], lo)), x1 = fx(r[1]);
        var rr = S.rect(svg, x0 + 1, fy(r[2]), Math.max(x1 - x0 - 2, 1), H - B - fy(r[2]), noisy.checked ? 'svg-box c4' : 'svg-box c1', { rx: 1 });
        S.el('title', { text: '[' + r[0] + ', ' + r[1] + ') µs: ' + CJ.fmt(r[2]) + ' packets' }, rr);
      });
      var marks = [['p50', h.p50], ['p99', h.p99], ['p99.9', h.p999], ['max', h.max]];
      if (showMean.checked) marks.push(['mean', h.mean]);
      marks.forEach(function (m, k) {
        var x = fx(Math.max(m[1], lo));
        S.line(svg, x, T - 8, x, H - B, m[0] === 'mean' ? 'ch22-mean' : 'ch22-pct');
        S.text(svg, x + 3, T - 10 + (k % 2) * 11 + (m[0] === 'mean' ? 22 : 0), m[0], 'svg-label small bold' + (m[0] === 'mean' ? ' ch22-bad' : ''));
      });
      txt($('lh-p50'), fmt(h.p50, 2)); txt($('lh-p99'), fmt(h.p99, 2));
      txt($('lh-p999'), fmt(h.p999, 1)); txt($('lh-max'), fmt(h.max, 1));
      txt($('lh-mean-v'), fmt(h.mean, 2)); txt($('lh-drops'), CJ.fmt(h.drops));
    }
    [noisy, rate, showMean].forEach(function (e) { e.addEventListener('change', draw); });
    draw();
  }

  /* ------------------------------------------------------------------
   * W4: Rx interrupt step-through (predict, then step).
   * ------------------------------------------------------------------ */
  function rxIntrWidget() {
    var root = $('w-rxintr');
    if (!root) return;
    var svg = root.querySelector('svg');
    var repollBox = $('ri-repoll');
    var THR = 3;
    var ring, core, intr, cnt, irqLine, note, slots = [], pkts, codeLines = [];
    var CODE = ['n = rx_burst()', 'if n == 0: empty++', 'if empty >= N:', '  intr_enable()', '  n = rx_burst() # re-poll',
                '  epoll_wait()', '  intr_disable()'];

    /* Two layouts: side by side (640 x 150) on wide screens; stacked
     * (ring, then lcore, then loop code, 340 x 348) below ~600 px, where a
     * 640-wide viewBox would shrink the labels to 5-6 px. */
    var narrow = false, note2 = null;
    function isNarrow() { return root.clientWidth > 0 && root.clientWidth < 600; }
    function build() {
      S.clear(svg);
      slots = []; codeLines = [];
      narrow = isNarrow();
      svg.setAttribute('viewBox', narrow ? '0 0 340 348' : '0 0 640 150');
      S.text(svg, 20, 20, 'NIC Rx ring', 'svg-label small bold');
      for (var i = 0; i < 6; i++) slots.push(S.rect(svg, 20 + i * 34, 30, 30, 30, 'svg-slot', { rx: 3 }));
      pkts = S.group(svg);
      S.text(svg, 20, 84, 'queue interrupt', 'svg-label small');
      intr = S.rect(svg, 130, 72, 94, 20, 'svg-box c7', { rx: 10 });
      intr.lab = S.text(svg, 177, 82, 'disabled', 'svg-label small center');
      var cx = narrow ? 20 : 300, cy = narrow ? 120 : 30, codeX = narrow ? 20 : 456, codeY = narrow ? 196 : 20;
      irqLine = S.path(svg, narrow ? 'M224,82 C262,82 262,150 222,150' : 'M224,82 C270,82 280,60 300,60',
        'svg-arrow c4 dashed svg-hidden');
      S.text(svg, cx, cy - 10, 'lcore', 'svg-label small bold');
      core = S.rect(svg, cx, cy, 200, 60, 'svg-box c1');
      if (!narrow) core.setAttribute('width', 140);
      var ccx = cx + (narrow ? 100 : 70);
      core.lab = S.text(svg, ccx, cy + 22, 'POLLING', 'svg-label center bold');
      cnt = S.text(svg, ccx, cy + 44, 'empty polls: 0 / ' + THR, 'svg-label small center mono');
      S.text(svg, codeX, codeY, 'loop', 'svg-label small bold');
      CODE.forEach(function (c, k) {
        /* SVG <text> collapses leading spaces: indent nested lines with x */
        var ind = c.length - c.replace(/^ +/, '').length;
        codeLines.push(S.text(svg, codeX + ind * 7, codeY + 18 + k * 15, c.replace(/^ +/, ''),
                              'svg-label small mono ch22-code'));
      });
      note = S.text(svg, 20, narrow ? 322 : 136, '', 'svg-label small');
      note2 = narrow ? S.text(svg, 20, 338, '', 'svg-label small') : null;
    }
    /* the note is one line when wide, wrapped into two when narrow */
    function setNote(s) {
      if (!narrow || s.length <= 52) { note.textContent = s; if (note2) note2.textContent = ''; return; }
      var cut = s.lastIndexOf(' ', 52);
      if (cut < 1) cut = 52;
      note.textContent = s.slice(0, cut);
      note2.textContent = s.slice(cut + 1);
    }
    build();

    function setRing(ctx) {
      S.clear(pkts);
      ctx.data.ring.forEach(function (p, k) { S.packet(pkts, 35 + k * 34, 45, 24, 18, p.late ? 'c4' : '', p.id); });
    }
    function hl(k) { codeLines.forEach(function (c, i) { c.classList.toggle('ch22-code-on', i === k); }); }
    function state(ctx) {
      var d = ctx.data;
      core.lab.textContent = d.core;
      core.setAttribute('class', 'svg-box ' + (d.core === 'SLEEPING' ? 'c7' : d.core === 'PROCESSING' ? 'c3' : 'c1'));
      cnt.textContent = 'empty polls: ' + d.empty + ' / ' + THR;
      intr.lab.textContent = d.intr ? 'armed' : 'disabled';
      intr.setAttribute('class', 'svg-box ' + (d.intr ? 'c4' : 'c7'));
      irqLine.setAttribute('class', 'svg-arrow c4 dashed' + (d.irq ? '' : ' svg-hidden'));
      setNote(d.note || '');
      setRing(ctx);
      hl(d.line);
    }
    function rp() { return repollBox.checked; }

    var steps = [
      { caption: 'The lcore polls its queue in a loop. The ring is empty, the queue interrupt is disabled (it is only armed right before sleeping).',
        run: function (c) { c.data.line = 0; } },
      { caption: 'Poll 1 returns 0 packets: empty-poll counter 1.', run: function (c) { c.data.empty = 1; c.data.line = 1; } },
      { caption: 'Polls 2 and 3 are empty too: the counter reaches the threshold N. Polling an idle queue burns 100% of a CPU, so the loop decides to sleep.',
        run: function (c) { c.data.empty = 3; c.data.line = 2; } },
      { caption: 'Packet P lands in the ring right now: after the last poll, before the interrupt is armed. The NIC raises nothing, because the queue interrupt is still disabled.',
        run: function (c) { c.data.ring = [{ id: 'P', late: true }]; c.data.note = 'P arrived inside the race window'; } },
      { caption: 'rte_eth_dev_rx_intr_enable(): the interrupt is armed. On a NIC that fires only for NEW descriptors, P does not trigger it.',
        run: function (c) { c.data.intr = true; c.data.line = 3; c.data.note = 'armed, but P is already in the ring'; },
        predict: { question: 'The core is about to sleep in rte_epoll_wait(). With the re-poll (box ticked) and without it, when is P processed?',
          options: ['Immediately in both cases', 'With re-poll: now. Without: only when a later packet or the epoll timeout wakes the core', 'Never: P is dropped'],
          answer: 1, explain: 'The re-poll after arming catches anything that arrived in the window. Without it the core sleeps although work is waiting; P is not lost (it sits in the ring) but its latency grows by up to the timeout. Ring overflow, and drops, follow if traffic keeps arriving and no interrupt fires.' } },
      { caption: '', run: function (c, cur) {
          if (rp()) { c.data.line = 4; c.data.core = 'PROCESSING'; c.data.ring = []; c.data.intr = false; c.data.empty = 0;
            c.data.note = 'Re-poll returned P: disarm, process P, keep polling. No sleep happened.'; }
          else { c.data.line = 5; c.data.core = 'SLEEPING'; c.data.note = 'Sleeping in rte_epoll_wait() while P waits in the ring.'; }
        } },
      { caption: '', run: function (c) {
          if (rp()) { c.data.line = 0; c.data.core = 'POLLING'; c.data.note = 'Back to normal polling; the next idle period starts a new countdown.'; }
          else { c.data.ring = [{ id: 'P', late: true }, { id: 'Q' }]; c.data.irq = true; c.data.core = 'SLEEPING';
            c.data.note = 'Q arrives: a NEW descriptor, so the armed interrupt fires (or the timeout expires).'; }
        } },
      { caption: '', run: function (c) {
          if (rp()) { c.data.note = 'P cost one extra rx_burst() call. l3fwd-power skips the re-poll; its 10 ms timeout bounds the stall.'; }
          else { c.data.line = 6; c.data.core = 'PROCESSING'; c.data.intr = false; c.data.irq = false; c.data.ring = []; c.data.empty = 0;
            c.data.note = 'Woken up: disarm, poll, process P and Q. P waited for Q (or for the timeout).'; }
        } }
    ];
    var stepper = new CJ.Stepper(root, {
      reset: function (c) { c.data = { ring: [], core: 'POLLING', intr: false, irq: false, empty: 0, line: 0, note: '' }; },
      steps: steps,
      interval: 2600,
      onStep: function (i, c) {
        state(c);
        var extra = '';
        if (i === 5) extra = rp() ? 're-poll ON: the extra rx_burst() after arming finds P.' : 're-poll OFF: the core goes to sleep with P in the ring.';
        if (i === 6) extra = rp() ? 'P was handled within the poll loop.' : 'Only a new event wakes the core.';
        if (i === 7) extra = rp() ? 'Compare: untick the box and step again.' : 'On net_tap the kernel remembers the edge, so you will not see this delay there (section 11 counters).';
        if (extra) stepper.caption.innerHTML += ' ' + extra;
      }
    });
    repollBox.addEventListener('change', function () { stepper.go(stepper.index); });
    function relayout() {
      if (isNarrow() === narrow) return;
      build();
      if (stepper.index >= 0) stepper.go(stepper.index);
    }
    if (window.matchMedia) {
      var mq = window.matchMedia('(max-width: 640px)');
      if (mq.addEventListener) mq.addEventListener('change', relayout); else if (mq.addListener) mq.addListener(relayout);
    }
    window.addEventListener('resize', relayout);
  }

  CJ.ready(function () {
    charts();
    budgetWidget();
    prefetchWidget();
    histWidget();
    rxIntrWidget();
    CJ.onThemeChange && CJ.onThemeChange(function () { /* everything is CSS-driven */ });
  });
})();
