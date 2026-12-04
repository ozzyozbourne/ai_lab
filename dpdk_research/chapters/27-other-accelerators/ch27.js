/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 27 widgets. Needs ../../assets/course.js (CourseJS) and
 * window.CH27_DATA (measured numbers parsed from code/expected_output.txt
 * by build_page.py).
 */
CourseJS.ready(function () {
  'use strict';
  var CJ = CourseJS, S = CJ.svg, D = window.CH27_DATA || {};

  function $(id) { return document.getElementById(id); }
  function setText(id, v) { var e = $(id); if (e) e.firstChild ? (e.firstChild.nodeValue = v) : (e.textContent = v); }
  /* glide an SVG group (made by S.packet) towards x,y over ms */
  function glide(el, x, y, ms) {
    if (el._tw) el._tw.stop = true;
    var x0 = el._x == null ? x : el._x, y0 = el._y == null ? y : el._y;
    if (!ms || (x0 === x && y0 === y) || CJ.reducedMotion()) { S.moveTo(el, x, y); return; }
    var tw = { stop: false }, t0 = null;
    el._tw = tw;
    function f(ts) {
      if (tw.stop) return;
      if (t0 === null) t0 = ts;
      var k = Math.min(1, (ts - t0) / ms), e = CJ.ease.inOut(k);
      S.moveTo(el, x0 + (x - x0) * e, y0 + (y - y0) * e);
      if (k < 1) requestAnimationFrame(f);
    }
    requestAnimationFrame(f);
  }

  /* ================================================================
   * 1. Order-ticket async model (Animator), relabelled per class
   * ================================================================ */
  (function () {
    var root = $('w-ticket');
    if (!root) return;
    var svg = root.querySelector('svg');
    var LBL = {
      crypto: { op: 'crypto op', eng: 'crypto engine', enq: 'rte_cryptodev_enqueue_burst()', deq: 'rte_cryptodev_dequeue_burst()', sess: 'session' },
      comp: { op: 'comp op', eng: 'DEFLATE engine', enq: 'rte_compressdev_enqueue_burst()', deq: 'rte_compressdev_dequeue_burst()', sess: 'private_xform / stream' },
      dma: { op: 'copy job', eng: 'DMA engine', enq: 'rte_dma_copy() + rte_dma_submit()', deq: 'rte_dma_completed()', sess: 'none (ring_idx)' },
      bb: { op: 'LDPC op', eng: 'FEC engine', enq: 'rte_bbdev_enqueue_ldpc_dec_ops()', deq: 'rte_bbdev_dequeue_ldpc_dec_ops()', sess: 'queue op_type' },
      ml: { op: 'ML op', eng: 'inference engine', enq: 'rte_ml_enqueue_burst()', deq: 'rte_ml_dequeue_burst()', sess: 'loaded model' },
      regex: { op: 'regex op', eng: 'regex engine', enq: 'rte_regexdev_enqueue_burst()', deq: 'rte_regexdev_dequeue_burst()', sess: 'rule database' }
    };
    var SLOT = 36;
    function reqX(i) { return 474 - i * SLOT; }        /* slot 0 = oldest, nearest the engine */
    function cplX(i) { return 214 + i * SLOT; }        /* slot 0 = oldest, nearest the app */
    var REQY = 84, CPLY = 200, APPX = 80, APPY = 150, ENGX = 620, ENGY = 142;

    /* static picture */
    var app = S.box(svg, 20, 100, 120, 92, 'app lcore', 'c1');
    app.label.setAttribute('y', 118);
    var busyBar = S.rect(svg, 26, 178, 0, 8, 'svg-fill-c4', { rx: 2 });
    S.box(svg, 540, 50, 160, 190, '', 'c4');
    var engT = S.text(svg, 620, 72, 'DEFLATE engine', 'svg-label center bold');
    var engSub = S.text(svg, 620, 226, '', 'svg-label center small muted');
    var enqT = S.text(svg, 196, 58, '', 'svg-label small');
    var deqT = S.text(svg, 196, 238, '', 'svg-label small');
    var opT = S.text(svg, 12, 22, '', 'svg-label small muted');
    var slotG = S.group(svg);
    S.arrow(svg, 140, 122, 186, REQY, 'c1');
    S.arrow(svg, 496, REQY, 536, REQY + 24, 'c5');
    S.arrow(svg, 536, CPLY - 20, 500, CPLY, 'c2');
    S.arrow(svg, 194, CPLY, 142, 176, 'c2');
    var tokG = S.group(svg);

    var st;
    function cls() { return $('tk-class').value; }
    function mode() { return $('tk-mode').value; }
    function rate() { return parseFloat($('tk-rate').value); }
    function ring() { return parseInt($('tk-ring').value, 10); }
    function svc() { return parseFloat($('tk-svc').value); }

    function drawSlots() {
      S.clear(slotG);
      for (var i = 0; i < ring(); i++) {
        S.rect(slotG, reqX(i) - SLOT / 2 + 2, REQY - 15, SLOT - 4, 30, 'svg-slot', { rx: 3 });
        S.rect(slotG, cplX(i) - SLOT / 2 + 2, CPLY - 15, SLOT - 4, 30, 'svg-slot', { rx: 3 });
      }
    }
    function relabel() {
      var L = LBL[cls()];
      engT.textContent = L.eng;
      enqT.textContent = 'request ring  \u2190  ' + L.enq;
      deqT.textContent = 'completion ring  \u2192  ' + L.deq;
      opT.textContent = 'token = one ' + L.op + ';  session-like object: ' + L.sess;
      setText('tk-l-enq', 'enqueued');
      engSub.textContent = mode() === 'sw' ? 'SW PMD: runs on app core' : 'hardware: runs on its own';
    }
    function token() {
      var p = S.packet(tokG, APPX, APPY, 28, 18, 'c3', '');
      p._x = APPX; p._y = APPY;
      return p;
    }
    function target(p, x, y) { p._tx = x; p._ty = y; }
    function reset() {
      S.clear(tokG);
      st = { req: [], cpl: [], inEng: null, engLeft: 0, prodT: 0, pollT: 0, busy: 0, busyLeft: 0, t: 0,
             enq: 0, ref: 0, deq: 0, gone: [] };
      drawSlots(); relabel(); stats();
    }
    function stats() {
      setText('tk-enq', CJ.fmt(st.enq));
      setText('tk-ref', CJ.fmt(st.ref));
      /* in flight = handed to the device and not finished: request ring + engine.
       * In SW mode the job being worked on sits on the app core, not the device. */
      setText('tk-fly', CJ.fmt(st.req.length + (st.inEng && mode() !== 'sw' ? 1 : 0)));
      setText('tk-wait', CJ.fmt(st.cpl.length));
      setText('tk-deq', CJ.fmt(st.deq));
      setText('tk-busy', st.t > 0 ? Math.round(100 * st.busy / st.t) : 0);
      busyBar.setAttribute('width', st.busyLeft > 0 ? 108 * Math.min(1, st.busyLeft / svc()) : 0);
    }
    function layout() {
      st.req.forEach(function (p, i) { target(p, reqX(i), REQY); });
      st.cpl.forEach(function (p, i) { target(p, cplX(i), CPLY); });
      if (st.inEng) { if (mode() === 'sw') target(st.inEng, APPX + 30, APPY + 4); else target(st.inEng, ENGX, ENGY); }
    }
    function frame(dt) {
      if (!st) return;
      st.t += dt;
      var sw = mode() === 'sw';
      /* the app produces one job every 1/rate s, unless it is busy inside a SW enqueue */
      if (st.busyLeft > 0) {
        st.busyLeft -= dt; st.busy += dt;
        if (st.busyLeft <= 0 && st.inEng) {      /* SW: work finished inside enqueue */
          st.cpl.push(st.inEng); st.inEng = null; st.busyLeft = 0;
        }
      } else {
        st.prodT += dt;
        if (st.prodT >= 1 / rate()) {
          st.prodT = 0;
          var p = token();
          if (sw) {
            if (st.cpl.length < ring()) {
              st.inEng = p; st.busyLeft = svc(); st.enq++;
            } else { st.ref++; p.body.classList.add('dropped'); st.gone.push({ p: p, t: 0.6 }); }
          } else if (st.req.length < ring()) {
            st.req.push(p); st.enq++;
          } else {
            st.ref++; p.body.classList.add('dropped'); target(p, APPX + 70, APPY - 50); st.gone.push({ p: p, t: 0.6 });
          }
        }
      }
      /* HW engine: one job at a time */
      if (!sw) {
        if (st.inEng) {
          st.engLeft -= dt;
          if (st.engLeft <= 0 && st.cpl.length < ring()) { st.cpl.push(st.inEng); st.inEng = null; }
        }
        if (!st.inEng && st.req.length) { st.inEng = st.req.shift(); st.engLeft = svc(); }
      }
      /* the app polls the completion ring every 0.7 s, burst of 4 */
      st.pollT += dt;
      if (st.pollT >= 0.7) {
        st.pollT = 0;
        var n = Math.min(4, st.cpl.length);
        for (var k = 0; k < n; k++) {
          var q = st.cpl.shift(); st.deq++;
          target(q, APPX, APPY + 10); st.gone.push({ p: q, t: 0.45 });
        }
      }
      layout();
      /* move tokens */
      CJ.$$('g', tokG).forEach(function (p) {
        if (p._tx == null) return;
        var dx = p._tx - p._x, dy = p._ty - p._y, d = Math.hypot(dx, dy), step = 420 * dt;
        if (d <= step) S.moveTo(p, p._tx, p._ty); else S.moveTo(p, p._x + dx / d * step, p._y + dy / d * step);
      });
      st.gone = st.gone.filter(function (g) {
        g.t -= dt;
        g.p.setAttribute('opacity', Math.max(0, g.t / 0.6));
        if (g.t <= 0) { g.p.remove(); return false; }
        return true;
      });
      stats();
    }
    var anim = new CJ.Animator({ root: root, autoplay: 'visible', onReset: reset, onFrame: frame });
    CJ.bindRange('#tk-rate', '#tk-rate-o', function (v) { return v + '/s'; });
    CJ.bindRange('#tk-ring', '#tk-ring-o', function (v) { return v; }, function () { if (st) anim.reset(); });
    CJ.bindRange('#tk-svc', '#tk-svc-o', function (v) { return v.toFixed(1) + ' s'; });
    $('tk-class').addEventListener('change', relabel);
    $('tk-mode').addEventListener('change', function () { anim.reset(); });
  })();

  /* ================================================================
   * 2. Device class explorer
   * ================================================================ */
  (function () {
    var box = $('cls-buttons'), det = $('cls-detail');
    if (!box) return;
    var C = D.census || {};
    var rows = [
      ['ethdev', 'packets', 'mbuf (burst of pointers)', 'none (port config)', 'rte_eth_tx_burst', 'rte_eth_rx_burst', 'net_null, net_ring, net_tap, ... (ch9)', 'ch8, ch12'],
      ['cryptodev', 'cipher / auth / AEAD / asym', 'struct rte_crypto_op', 'symmetric or asymmetric session', 'rte_cryptodev_enqueue_burst', 'rte_cryptodev_dequeue_burst', 'crypto_null, crypto_openssl, crypto_scheduler', 'ch26'],
      ['compressdev', 'DEFLATE / LZ4 / LZS', 'struct rte_comp_op', 'private_xform (stateless) or stream (stateful)', 'rte_compressdev_enqueue_burst', 'rte_compressdev_dequeue_burst', 'compress_zlib', 'section 2, comp_roundtrip.c'],
      ['dmadev', 'copy / fill / scatter-gather', 'descriptor, identified by ring_idx (or struct rte_dma_op)', 'none; per-vchan direction and ports', 'rte_dma_copy + rte_dma_submit', 'rte_dma_completed[_status]', 'dma_skeleton', 'section 3, dma_copy.c'],
      ['eventdev', 'scheduling', 'struct rte_event', 'queue and port config', 'rte_event_enqueue_burst', 'rte_event_dequeue_burst', 'event_sw, event_skeleton', 'ch25, section 4'],
      ['bbdev', 'turbo / LDPC enc and dec, FFT, MLD-TS', 'rte_bbdev_enc_op, _dec_op, _fft_op, ...', 'queue op_type (one per queue)', 'rte_bbdev_enqueue_*_ops', 'rte_bbdev_dequeue_*_ops', 'baseband_null (loopback)', 'section 5, bbdev_null.c'],
      ['gpudev', 'GPU memory and CPU-GPU work lists', 'communication list items, flags', 'none', 'rte_gpu_comm_populate_list_pkts', '(GPU kernel updates status)', 'none here (gpu/cuda needs CUDA)', 'section 6'],
      ['mldev', 'neural-network inference', 'struct rte_ml_op', 'loaded and started model', 'rte_ml_enqueue_burst', 'rte_ml_dequeue_burst', 'none here (ml/cnxk is Marvell HW)', 'section 6, ml_quantize.c'],
      ['regexdev', 'multi-pattern regex matching', 'struct rte_regex_op', 'compiled rule database', 'rte_regexdev_enqueue_burst', 'rte_regexdev_dequeue_burst', 'none here (regex/mlx5, regex/cn9k)', 'section 6'],
      ['rawdev', 'anything else', 'driver-defined buffers', 'driver-defined config and attributes', 'rte_rawdev_enqueue_buffers', 'rte_rawdev_dequeue_buffers', 'rawdev_skeleton (self-test)', 'section 7']
    ];
    var btns = [];
    function show(i) {
      var r = rows[i];
      btns.forEach(function (b, k) { b.setAttribute('aria-pressed', k === i ? 'true' : 'false'); });
      var n = C[r[0]];
      det.innerHTML = '<dl>' +
        '<dt>unit of work</dt><dd>' + r[1] + '</dd>' +
        '<dt>op object</dt><dd><code>' + r[2] + '</code></dd>' +
        '<dt>session-like object</dt><dd>' + r[3] + '</dd>' +
        '<dt>submit</dt><dd><code>' + r[4] + '</code></dd>' +
        '<dt>collect</dt><dd><code>' + r[5] + '</code></dd>' +
        '<dt>software driver in this build</dt><dd>' + r[6] + '</dd>' +
        '<dt>count measured by census</dt><dd><strong>' + (n == null ? '?' : n) + '</strong>' + (n === 0 ? ' (no driver: guard per-device calls)' : '') + '</dd>' +
        '<dt>where in the course</dt><dd>' + r[7] + '</dd></dl>';
    }
    rows.forEach(function (r, i) {
      var b = document.createElement('button');
      b.type = 'button'; b.className = 'btn small';
      b.innerHTML = '<strong>' + r[0] + '</strong><small>count ' + (C[r[0]] == null ? '?' : C[r[0]]) + '</small>';
      b.addEventListener('click', function () { show(i); });
      box.appendChild(b); btns.push(b);
    });
    show(2);
  })();

  /* ================================================================
   * 3. Charts from measured data: DEFLATE levels, copy benchmark
   * ================================================================ */
  (function () {
    var svg = $('levels-svg'), L = D.levels;
    if (!svg || !L || !L.length) return;
    var x0 = 60, x1 = 660, y0 = 190, y1 = 20, n = L.length, bw = (x1 - x0) / n;
    var maxT = Math.max.apply(null, L.map(function (r) { return r[4]; }));
    var maxP = 25;
    S.line(svg, x0, y0, x1, y0, 'svg-line');
    S.line(svg, x0, y0, x0, y1, 'svg-line');
    S.line(svg, x1, y0, x1, y1, 'svg-line');
    [0, 5, 10, 15, 20, 25].forEach(function (p) {
      var y = y0 - (y0 - y1) * p / maxP;
      S.line(svg, x0, y, x1, y, 'svg-grid');
      S.text(svg, x0 - 6, y + 4, p + '%', 'svg-label small', { 'text-anchor': 'end' });
    });
    var tmax = Math.ceil(maxT / 100) * 100;
    for (var t = 0; t <= tmax; t += tmax / 4) {
      S.text(svg, x1 + 6, y0 - (y0 - y1) * t / tmax + 4, Math.round(t) + ' us', 'svg-label small');
    }
    var pts = [];
    L.forEach(function (r, i) {
      var pct = 100 * r[1] / 16384, h = (y0 - y1) * pct / maxP, x = x0 + i * bw + bw * 0.2;
      S.rect(svg, x, y0 - h, bw * 0.6, h, 'svg-box c2', { rx: 2 });
      S.text(svg, x + bw * 0.3, y0 - 8, pct.toFixed(1) + '%', 'svg-label small', { 'text-anchor': 'middle' });
      S.text(svg, x + bw * 0.3, y0 + 16, 'L' + r[0], 'svg-label small', { 'text-anchor': 'middle' });
      var cx = x + bw * 0.3, ty = function (v) { return y0 - (y0 - y1) * v / tmax; };
      S.line(svg, cx, ty(r[3]), cx, ty(r[4]), 'svg-stroke-c3', { 'stroke-width': 1.5 });
      S.el('circle', { cx: cx, cy: ty(r[2]), r: 4, 'class': 'svg-fill-c3' }, svg);
      pts.push(cx + ',' + ty(r[2]));
    });
    S.path(svg, 'M' + pts.join(' L'), 'svg-stroke-c3', { fill: 'none', 'stroke-width': 1.5, 'stroke-dasharray': '4 3' });
    S.text(svg, x0, 227, 'bars: compressed size (% of input, left axis)   dots: median time per op (right axis)', 'svg-label small muted');
  })();

  (function () {
    var svg = $('bench-svg'), B = D.bench;
    if (!svg || !B || !B.length) return;
    var x0 = 70, x1 = 700, y0 = 190, y1 = 16;
    var lo = 0.1, hi = 1000;  /* M ops/s, log scale */
    function y(v) { return y0 - (y0 - y1) * (Math.log10(Math.max(v, lo)) - Math.log10(lo)) / (Math.log10(hi) - Math.log10(lo)); }
    [0.1, 1, 10, 100, 1000].forEach(function (v) {
      S.line(svg, x0, y(v), x1, y(v), 'svg-grid');
      S.text(svg, x0 - 6, y(v) + 4, (v < 1 ? v : v) + 'M', 'svg-label small', { 'text-anchor': 'end' });
    });
    S.line(svg, x0, y0, x1, y0, 'svg-line');
    var gw = (x1 - x0) / B.length, names = ['dmadev (skeleton)', 'rte_memcpy', 'memcpy'], cl = ['c4', 'c1', 'c6'];
    B.forEach(function (r, i) {
      for (var m = 0; m < 3; m++) {
        var med = r[1 + m * 3], mn = r[2 + m * 3], mx = r[3 + m * 3];
        var x = x0 + i * gw + gw * 0.15 + m * gw * 0.24, w = gw * 0.2;
        S.rect(svg, x, y(med), w, y0 - y(med), 'svg-box ' + cl[m], { rx: 2 });
        S.line(svg, x + w / 2, y(mn), x + w / 2, y(mx), 'svg-line', { 'stroke-width': 1.5 });
      }
      S.text(svg, x0 + i * gw + gw / 2, y0 + 16, r[0] + ' B', 'svg-label small', { 'text-anchor': 'middle' });
    });
    names.forEach(function (n, m) {
      S.rect(svg, x0 + m * 170, 214, 12, 12, 'svg-box ' + cl[m], { rx: 2 });
      S.text(svg, x0 + m * 170 + 18, 224, n, 'svg-label small');
    });
  })();

  /* ================================================================
   * 4. DEFLATE stream animation (measured chunk sizes)
   * ================================================================ */
  (function () {
    var root = $('w-deflate');
    if (!root) return;
    var svg = root.querySelector('svg');
    var IND = D.indep && D.indep.length === 4 ? D.indep : [853, 852, 852, 863];
    var CON = D.cont && D.cont.length === 4 ? D.cont : [857, 704, 701, 699];
    var mode = 'indep';
    var X0 = 40, X1 = 680, W = X1 - X0, CH = 4096, TOT = 16384;
    function xOf(b) { return X0 + W * b / TOT; }
    S.text(svg, X0, 20, 'input: 16384 B of log text, 4 chunks of 4096 B', 'svg-label small bold');
    var hist = S.rect(svg, X0, 30, 0, 44, 'svg-box c5', { rx: 2, opacity: 0.55 });
    for (var c = 0; c < 4; c++) {
      S.rect(svg, xOf(c * CH), 34, W / 4 - 2, 36, 'svg-box c7', { rx: 3, fill: 'none' });
      S.text(svg, xOf(c * CH + CH / 2), 52, 'chunk ' + c, 'svg-label small center');
    }
    var arcG = S.group(svg);
    var cur = S.line(svg, X0, 26, X0, 78, 'svg-stroke-c3', { 'stroke-width': 3 });
    S.text(svg, X0, 126, 'output (bytes produced per op)', 'svg-label small bold');
    var outG = S.group(svg);
    var legend = S.text(svg, X0, 240, '', 'svg-label small muted');
    var OX = X0, OW = W, OSCALE = OW / 3600;   /* 3600 B fills the bar */
    var st;
    function sizes() { return mode === 'indep' ? IND : CON; }
    function reset() {
      st = { pos: 0, arcT: 0, done: [] };
      S.clear(arcG); S.clear(outG);
      legend.textContent = mode === 'indep'
        ? 'each op: FLUSH_FINAL on a fresh private_xform state -> history restarts at every chunk boundary'
        : 'zlib quirk, breaks the stateless contract: ops 0-2 FLUSH_SYNC keep the 32 KB window; op 3 FINAL';
      draw();
    }
    function histStart(p) { return mode === 'indep' ? Math.floor(p / CH) * CH : Math.max(0, p - 32768); }
    function draw() {
      var p = Math.round(st.pos), hs = histStart(p);
      hist.setAttribute('x', xOf(hs)); hist.setAttribute('width', Math.max(0, xOf(p) - xOf(hs)));
      cur.setAttribute('x1', xOf(p)); cur.setAttribute('x2', xOf(p));
      var chunk = Math.min(3, Math.floor(p / CH)), within = p - chunk * CH, sz = sizes();
      var prod = 0;
      for (var k = 0; k < chunk; k++) prod += sz[k];
      prod += Math.round(sz[chunk] * within / CH);
      if (p >= TOT) prod = sz[0] + sz[1] + sz[2] + sz[3];
      S.clear(outG);
      var ox = OX;
      for (k = 0; k <= Math.min(3, chunk); k++) {
        var b = k < chunk || p >= TOT ? sz[k] : Math.round(sz[k] * within / CH);
        if (b <= 0) continue;
        S.rect(outG, ox, 136, b * OSCALE, 34, 'svg-box ' + (k % 2 ? 'c2' : 'c3'), { rx: 2 });
        if (b * OSCALE > 40) S.text(outG, ox + b * OSCALE / 2, 153, String(b), 'svg-label small center');
        ox += b * OSCALE;
        if (k < chunk || p >= TOT) {
          /* block boundary that ends this op's output: BFINAL=1 block, or the
           * empty stored block (00 00 FF FF) that a SYNC flush appends */
          var fin = mode === 'indep' || k === 3;
          S.rect(outG, ox - 1, 132, 2, 42, fin ? 'svg-fill-c4' : 'svg-fill-c5', { rx: 0 });
          S.text(outG, ox - 2, 184, fin ? 'BFINAL=1' : 'SYNC: 00 00 FF FF', 'svg-label small', { 'text-anchor': 'end', style: 'font-size:10px' });
        }
      }
      var other = mode === 'indep' ? CON : IND, tot = sz[0] + sz[1] + sz[2] + sz[3], otot = other[0] + other[1] + other[2] + other[3];
      S.rect(outG, OX + otot * OSCALE, 132, 2, 42, 'svg-fill-c7', { rx: 0 });
      S.text(outG, Math.min(OX + otot * OSCALE + 4, X1 - 150), 202, (mode === 'indep' ? 'one-stream total ' : 'independent total ') + otot + ' B', 'svg-label small muted');
      if (p >= TOT) S.text(outG, OX, 220, 'final: ' + tot + ' B for 16384 B (' + (100 * tot / TOT).toFixed(1) + '%)', 'svg-label small bold');
      setText('df-cons', CJ.fmt(Math.min(p, TOT)));
      setText('df-prod', CJ.fmt(prod));
      setText('df-hist', CJ.fmt(p - hs));
      setText('df-ratio', p > 0 ? (100 * prod / Math.min(p, TOT)).toFixed(1) + '%' : '-');
    }
    function frame(dt) {
      if (!st) return;
      if (st.pos < TOT) st.pos = Math.min(TOT, st.pos + dt * 2600);
      else { st.hold = (st.hold || 0) + dt; if (st.hold > 2.5) { reset(); return; } }
      /* back-reference arcs: from the cursor to a random earlier spot within history */
      st.arcT += dt;
      if (st.arcT > 0.12 && st.pos < TOT) {
        st.arcT = 0;
        var hs = histStart(st.pos), span = st.pos - hs;
        if (span > 200) {
          var from = st.pos, to = from - (60 + Math.random() * Math.min(span - 60, 9000));
          /* drawn BELOW the chunk bar so the input label stays readable */
          var a = S.curve(arcG, xOf(from), 74, xOf(to), 74, -24, 'c5');
          a.setAttribute('opacity', 0.9);
          a._life = 1.2;
        }
      }
      CJ.$$('path', arcG).forEach(function (a) {
        a._life -= dt;
        a.setAttribute('opacity', Math.max(0, a._life / 1.2));
        if (a._life <= 0) a.remove();
      });
      draw();
    }
    var anim = new CJ.Animator({ root: root, autoplay: 'visible', onReset: reset, onFrame: frame });
    CJ.$$('#df-mode .btn').forEach(function (b) {
      b.addEventListener('click', function () {
        mode = b.getAttribute('data-m');
        CJ.$$('#df-mode .btn').forEach(function (x) { x.setAttribute('aria-pressed', x === b ? 'true' : 'false'); });
        anim.reset(); anim.play();
      });
    });
  })();

  /* ================================================================
   * 5. DMA model shared by the free-play widget and the stepper
   * ================================================================ */
  function DmaModel(nbDesc, lanes) {
    this.nb = nbDesc; this.cap = nbDesc - 1; this.lanes = lanes;
    this.next = 0; this.jobs = []; this.submitted = 0; this.completed = 0; this.lastIdx = null; this.seq = 0;
  }
  DmaModel.prototype.live = function () { return this.jobs.filter(function (j) { return j.state !== 'gone'; }); };
  DmaModel.prototype.capacity = function () { return this.cap - this.live().length; };
  DmaModel.prototype.copy = function (fence, submit) {
    if (this.capacity() <= 0) return -28;
    var idx = this.next;
    this.next = (this.next + 1) & 0xffff;
    this.jobs.push({ idx: idx, fence: !!fence, state: 'pending', left: 2, id: this.seq++ });
    this.submitted++;                 /* the skeleton counts here, at enqueue */
    if (submit) this.submit();
    return idx;
  };
  DmaModel.prototype.submit = function () {
    this.jobs.forEach(function (j) { if (j.state === 'pending') j.state = 'running'; });
  };
  DmaModel.prototype.tick = function () {
    var self = this, busy = this.jobs.filter(function (j) { return j.state === 'active'; });
    busy.forEach(function (j) { j.left--; if (j.left <= 0) { j.state = 'done'; self.completed++; } });
    busy = this.jobs.filter(function (j) { return j.state === 'active'; });
    /* start jobs strictly in ring order; a FENCE job waits for every earlier job */
    for (var i = 0; i < this.jobs.length && busy.length < this.lanes; i++) {
      var j = this.jobs[i];
      if (j.state !== 'running') continue;
      if (j.fence) {
        var earlier = this.jobs.slice(0, i).some(function (e) { return e.state !== 'done' && e.state !== 'gone'; });
        if (earlier) { j.blocked = true; break; }
      }
      j.blocked = false; j.state = 'active'; busy.push(j);
    }
    return busy.length;
  };
  DmaModel.prototype.busy = function () {
    return this.jobs.some(function (j) { return j.state === 'running' || j.state === 'active'; });
  };
  DmaModel.prototype.completedCall = function (nb) {
    var n = 0, last = null;
    for (var i = 0; i < this.jobs.length && n < nb; i++) {
      var j = this.jobs[i];
      if (j.state === 'gone') continue;
      if (j.state !== 'done') break;    /* reported in order: stop at the first unfinished */
      j.state = 'gone'; n++; last = j.idx;
    }
    if (n) this.lastIdx = last;
    this.jobs = this.jobs.filter(function (j) { return j.state !== 'gone'; });
    return { n: n, last: last };
  };
  DmaModel.prototype.status = function () {
    /* skeleton: ACTIVE while submitted_count != completed_count */
    return this.submitted !== this.completed ? 'ACTIVE' : 'IDLE';
  };

  /* renderer: four rows (empty, pending, running+lanes, completed) */
  function DmaView(svg, model) {
    this.svg = svg; this.m = model; this.tok = {};
    S.clear(svg);
    var rows = [['empty ring (free descriptors)', 30], ['pending: written, no doorbell yet', 88], ['running: doorbell rung', 146], ['completed: waiting for rte_dma_completed()', 204]];
    var self = this;
    rows.forEach(function (r, i) {
      S.text(svg, 10, r[1] - 16, r[0], 'svg-label small bold');
      S.rect(svg, 10, r[1] - 10, i === 2 ? 470 : 700, 34, 'svg-box ' + ['c7', 'c5', 'c4', 'c2'][i], { rx: 4, opacity: 0.6 });
    });
    S.text(svg, 500, 130, 'engine lanes', 'svg-label small bold');
    this.laneBox = [];
    for (var l = 0; l < model.lanes; l++) {
      this.laneBox.push(S.rect(svg, 500 + l * 105, 136, 95, 34, 'svg-box c4', { rx: 4 }));
    }
    this.emptyG = S.group(svg);
    this.tokG = S.group(svg);
    this.info = S.text(svg, 10, 246, '', 'svg-label small svg-mono');
    this.render(0);
  }
  DmaView.prototype.render = function (ms) {
    var m = this.m, self = this, seen = {};
    S.clear(this.emptyG);
    var free = m.capacity();
    for (var i = 0; i < m.cap; i++) {
      S.rect(this.emptyG, 24 + i * 40, 24, 32, 22, i < free ? 'svg-slot' : 'svg-slot', { rx: 3, opacity: i < free ? 1 : 0.25 });
    }
    var counts = { pending: 0, running: 0, done: 0 }, lane = 0;
    m.jobs.forEach(function (j) {
      var x, y;
      if (j.state === 'pending') { x = 40 + counts.pending++ * 46; y = 95; }
      else if (j.state === 'running') { x = 40 + counts.running++ * 46; y = 153; }
      else if (j.state === 'active') { x = 547 + (lane++) * 105; y = 153; }
      else if (j.state === 'done') { x = 40 + counts.done++ * 46; y = 211; }
      else return;
      seen[j.id] = true;
      var t = self.tok[j.id];
      if (!t) {
        t = S.packet(self.tokG, 40, 35, 40, 20, j.fence ? 'c5' : 'c3', (j.fence ? 'F' : '#') + j.idx);
        self.tok[j.id] = t;
      }
      t.body.classList.toggle('dropped', !!j.blocked);
      glide(t, x, y, ms);
    });
    Object.keys(this.tok).forEach(function (id) {
      if (!seen[id]) {
        var t = self.tok[id]; delete self.tok[id];
        glide(t, 690, 246, ms);
        setTimeout(function () { t.remove(); }, ms ? ms + 30 : 0);
      }
    });
    this.info.textContent = 'next ring_idx=' + m.next + '   last_idx=' + (m.lastIdx == null ? '-' : m.lastIdx) +
      '   burst_capacity=' + m.capacity() + '   submitted=' + m.submitted + ' completed=' + m.completed;
  };

  /* free-play widget */
  (function () {
    var root = $('w-dma');
    if (!root) return;
    var svg = root.querySelector('svg'), log = $('dm-log'), m, v, autoT = null;
    function out(s, cls) {
      var line = document.createElement('div');
      line.innerHTML = cls ? '<span class="' + cls + '">' + s + '</span>' : s;
      log.appendChild(line); log.scrollTop = log.scrollHeight;
    }
    function upd() {
      v.render(350);
      setText('dm-next', m.next); setText('dm-cap', m.capacity());
      setText('dm-sub', m.submitted); setText('dm-comp', m.completed); setText('dm-vs', m.status());
    }
    function reset() {
      m = new DmaModel(8, 2); v = new DmaView(svg, m); log.innerHTML = '';
      out('model ring: nb_desc=8, 7 usable descriptors (scaled down: the real skeleton requires nb_desc 32..8192; dma_copy.c uses 64)'); upd();
    }
    function copy(f, sub) {
      var r = m.copy(f, sub);
      var name = 'rte_dma_copy(' + (f ? 'FENCE' : sub ? 'SUBMIT' : '0') + ')';
      if (r < 0) out(name + ' -> ' + r + ' (-ENOSPC): ring full, harvest completions first', 'bad');
      else out(name + ' -> ring_idx ' + r + (sub ? ', doorbell rung' : ''));
      upd();
    }
    $('dm-copy').addEventListener('click', function () { copy(false, false); });
    $('dm-fence').addEventListener('click', function () { copy(true, false); });
    $('dm-copysub').addEventListener('click', function () { copy(false, true); });
    $('dm-submit').addEventListener('click', function () { m.submit(); out('rte_dma_submit(): doorbell, pending -> running'); upd(); });
    $('dm-step').addEventListener('click', function () { m.tick(); upd(); });
    $('dm-cpl').addEventListener('click', function () {
      var r = m.completedCall(4);
      out('rte_dma_completed(nb=4) -> ' + r.n + (r.n ? ', last_idx=' + r.last : '') + ', has_error=0', r.n ? 'good' : null);
      upd();
    });
    $('dm-auto').addEventListener('change', function (e) {
      if (autoT) { clearInterval(autoT); autoT = null; }
      if (e.target.checked) autoT = setInterval(function () { if (m.busy()) { m.tick(); upd(); } }, 700);
    });
    $('dm-reset').addEventListener('click', reset);
    reset();
  })();

  /* predict-then-step widget */
  (function () {
    var root = $('w-dmastep');
    if (!root) return;
    function drainEngine(m) { for (var k = 0; k < 40 && m.busy(); k++) m.tick(); }
    new CJ.Stepper(root, {
      reset: function (ctx) { ctx.data.m = new DmaModel(8, 2); ctx.data.v = new DmaView(ctx.svg, ctx.data.m); },
      steps: [
        { caption: 'Model with <code>nb_desc = 8</code> (scaled down for the picture: the real skeleton rejects anything below its <code>min_desc</code> of 32 with <code>-EINVAL</code>). The empty ring starts with 7 descriptors (an <code>rte_ring</code> of size 8 holds 7).' },
        { caption: 'Three <code>rte_dma_copy(..., flags = 0)</code> calls return ring_idx 0, 1, 2. The descriptors are written but sit in <em>pending</em>. The skeleton already counts them in <code>stats.submitted</code>.',
          run: function (c) { c.data.m.copy(); c.data.m.copy(); c.data.m.copy(); c.data.v.render(0); } },
        { caption: 'We waited. <code>rte_dma_completed()</code> returns <strong>0</strong>: nobody told the engine. (dma_copy.c part B: 0 after 2 ms.)',
          predict: { question: 'After a 2 ms wait, what does <code>rte_dma_completed(dev, 0, 8, ...)</code> return?', options: ['3', '0', '-EAGAIN'], answer: 1,
            explain: 'Enqueue only writes descriptors. Without the doorbell the engine never looks at them.' },
          run: function (c) { c.data.m.completedCall(8); c.data.v.render(0); } },
        { caption: '<code>rte_dma_submit()</code> rings the doorbell: all pending descriptors move to <em>running</em>, and the engine starts two of them (two lanes).',
          run: function (c) { c.data.m.submit(); c.data.m.tick(); c.data.v.render(0); } },
        { caption: 'The engine finishes all three. They wait on the completed ring; the application has not looked yet.',
          run: function (c) { drainEngine(c.data.m); c.data.v.render(0); } },
        { caption: '<code>rte_dma_completed(nb = 8)</code> returns <strong>3</strong> with <code>last_idx = 2</code>: a count plus the ring_idx of the last job, not a list of jobs.',
          predict: { question: 'What do <code>rte_dma_completed(nb = 8)</code> and <code>last_idx</code> report?', options: ['3, last_idx = 2', '3, last_idx = 3', '1, last_idx = 0'], answer: 0,
            explain: 'Completions come back in order; last_idx is the index of the last one reported. Your job table maps indices back to work.' },
          run: function (c) { c.data.m.completedCall(8); c.data.v.render(0); } },
        { caption: 'Enqueue without submitting until it fails: 7 accepted (ring_idx 3 to 9), the 8th returns <code>-ENOSPC</code> and <code>burst_capacity</code> is 0. (dma_copy.c part E: 63 for nb_desc 64.)',
          predict: { question: 'With nothing outstanding, how many copies fit before <code>-ENOSPC</code>?', options: ['8', '7', '4'], answer: 1,
            explain: 'nb_desc - 1. One ring slot is kept empty to tell a full ring from an empty one.' },
          run: function (c) { for (var k = 0; k < 8; k++) c.data.m.copy(); c.data.v.render(0); } },
        { caption: 'Submit, let the engine run, harvest: 7 completions, <code>last_idx = 9</code>. Only now is the ring empty again.',
          run: function (c) { c.data.m.submit(); drainEngine(c.data.m); c.data.m.completedCall(8); c.data.v.render(0); } },
        { caption: 'ring_idx is a <code>uint16_t</code>. After 65535 the next job gets <strong>0</strong>. Compare indices with wrap-around arithmetic, as with any 16-bit sequence number.',
          predict: { question: 'The last job got ring_idx 65535. What does the next <code>rte_dma_copy()</code> return?', options: ['65536', '0', '-ERANGE'], answer: 1,
            explain: 'The index is 16 bits and wraps. dma_copy.c\'s dump showed next_ring_idx 36954 after 102400 jobs: 102400 + 90 mod 65536.' },
          run: function (c) { c.data.m.next = 65535; c.data.m.copy(); c.data.m.copy(); c.data.v.render(0); } }
      ]
    });
  })();
});
