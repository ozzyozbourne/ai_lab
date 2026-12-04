/* Chapter 23 widgets: RX ring stepper, RX ring under load, TX ring stepper,
 * doorbell ordering, SIMD lanes, Rx path selection, probe anatomy,
 * eth_dev_ops map, NIC feature filter. Plain JS, no libraries, file:// safe. */
CourseJS.ready(function () {
  'use strict';
  var S = CourseJS.svg;
  var NS = 'http://www.w3.org/2000/svg';
  function $(id) { return document.getElementById(id); }
  function mod(a, n) { return ((a % n) + n) % n; }
  function inRange(i, a, b, n) { /* i in [a, b) on a ring of n */
    return mod(i - a, n) < mod(b - a, n);
  }
  function clear(el) { while (el.firstChild) el.removeChild(el.firstChild); }

  /* ------------------------------------------------------------------
   * Shared RX ring model and circular renderer
   * ------------------------------------------------------------------ */
  function RxRing(n) {
    this.n = n; this.head = 0; this.tail = n - 1; this.rx = 0; this.hold = 0;
    this.db = 0; this.miss = 0; this.got = 0; this.flash = {}; this.dropFlash = 0;
  }
  RxRing.prototype.state = function (i) {
    if (inRange(i, this.rx, this.head, this.n)) return 'done';
    if (inRange(i, this.head, this.tail, this.n)) return 'avail';
    return i === this.tail ? 'gap' : 'held';
  };
  RxRing.prototype.doneCount = function () { return mod(this.head - this.rx, this.n); };
  RxRing.prototype.nicRecv = function (k) {
    for (var j = 0; j < k; j++) {
      if (this.head === this.tail) { this.miss++; this.dropFlash = 1; continue; }
      this.flash[this.head] = 1;
      this.head = mod(this.head + 1, this.n);
    }
  };
  RxRing.prototype.harvest = function (k) {
    var m = Math.min(k, this.doneCount());
    for (var j = 0; j < m; j++) { this.flash[mod(this.rx + j, this.n)] = 1; }
    this.rx = mod(this.rx + m, this.n); this.hold += m; this.got += m;
    return m;
  };
  RxRing.prototype.doorbell = function () {
    this.tail = mod(this.rx - 1, this.n); this.hold = 0; this.db++;
  };

  function RingView(svg, n, cx, cy, r, opts) {
    opts = opts || {};
    this.svg = svg; this.n = n; this.cx = cx; this.cy = cy; this.r = r;
    this.slots = []; this.labels = [];
    var sr = Math.min(22, Math.PI * r / n * 0.78);
    this.sr = sr;
    var g = S.group(svg);
    for (var i = 0; i < n; i++) {
      var a = this.ang(i);
      var x = cx + r * Math.cos(a), y = cy + r * Math.sin(a);
      var c = S.el('circle', { cx: x, cy: y, r: sr, 'class': 'slot-avail' }, g);
      this.slots.push(c);
      if (opts.numbers) {
        var t = S.text(g, x, y + 1, String(i), 'svg-label center small');
        this.labels.push(t);
      }
    }
    this.ptrs = {};
    var self = this;
    [['head', 'ptr-nic', 'txt-nic', 'head', r + sr + 16],
     ['tail', 'ptr-tail', 'txt-tail', 'tail', r + sr + 34],
     ['rx', 'ptr-sw', 'txt-sw', 'rx_tail', r - sr - 16]].forEach(function (p) {
      var gp = S.group(svg, 'svg-fade');
      var tri = S.el('path', { d: 'M0,-6 L6,6 L-6,6 Z', 'class': p[1] }, gp);
      var tx = S.text(gp, 0, 0, p[3], 'svg-label small center ' + p[2]);
      self.ptrs[p[0]] = { g: gp, tri: tri, txt: tx, rad: p[4] };
    });
  }
  RingView.prototype.ang = function (i) { return -Math.PI / 2 + 2 * Math.PI * i / this.n; };
  RingView.prototype.setPtr = function (name, idx) {
    var p = this.ptrs[name], a = this.ang(idx);
    var x = this.cx + p.rad * Math.cos(a), y = this.cy + p.rad * Math.sin(a);
    var deg = a * 180 / Math.PI + (name === 'rx' ? -90 : 90);
    p.tri.setAttribute('transform', 'translate(' + x + ',' + y + ') rotate(' + deg + ')');
    var lx = this.cx + (p.rad + (name === 'rx' ? -14 : 14)) * Math.cos(a);
    var ly = this.cy + (p.rad + (name === 'rx' ? -14 : 14)) * Math.sin(a);
    p.txt.setAttribute('x', lx); p.txt.setAttribute('y', ly);
  };
  RingView.prototype.render = function (ring) {
    for (var i = 0; i < this.n; i++) {
      var st = ring.state(i);
      var cls = 'slot-' + st + (ring.flash[i] ? ' slot-flash' : '');
      this.slots[i].setAttribute('class', cls);
      if (this.labels[i]) this.labels[i].setAttribute('class', 'svg-label center small' + (st === 'done' ? ' bold' : ''));
    }
    this.setPtr('head', ring.head); this.setPtr('tail', ring.tail); this.setPtr('rx', ring.rx);
  };

  /* ------------------------------------------------------------------
   * Widget 1: RX ring stepper (predict, then step)
   * ------------------------------------------------------------------ */
  (function () {
    var root = $('w-rxstep'); if (!root) return;
    var svg = root.querySelector('svg');
    var view = new RingView(svg, 12, 175, 150, 92, { numbers: true });
    /* right-hand panel */
    var mp = S.box(svg, 370, 22, 250, 50, '', 'c2');
    var app = S.box(svg, 370, 84, 250, 50, '', 'c1');
    var regs = S.box(svg, 370, 146, 250, 70, '', 'c5');
    var t1 = S.text(svg, 382, 172, '', 'svg-label mono small');
    var t2 = S.text(svg, 382, 192, '', 'svg-label mono small');
    var miss = S.box(svg, 370, 228, 250, 44, '', 'c4');
    S.text(svg, 175, 150, 'ring', 'svg-label center muted small');
    function render(ctx) {
      var R = ctx.data.R;
      view.render(R);
      mp.label.textContent = 'mempool: ' + (20 - R.got) + ' free mbufs';
      app.label.textContent = 'application received: ' + R.got;
      regs.label.textContent = '';
      t1.textContent = 'nb_hold=' + R.hold + '  rx_free_thresh=3';
      t2.textContent = 'tail register=' + R.tail + '  doorbells=' + R.db;
      miss.label.textContent = 'imissed (NIC drops): ' + R.miss;
    }
    regs.label.setAttribute('y', 160);
    new CourseJS.Stepper(root, {
      interval: 2600,
      reset: function (ctx) { ctx.data.R = new RxRing(12); },
      onStep: function (i, ctx) { render(ctx); },
      steps: [
        { caption: '<code>dev_start</code>: every descriptor gets an empty mbuf, then the driver writes <b>tail = 11</b>. The NIC owns 0..10; slot 11 is the one-slot gap.' },
        { caption: 'Five packets arrive. The NIC DMAs them into the buffers of 0..4 and sets DD on each. Its head moves to 5.',
          run: function (ctx, cur) { ctx.data.R.flash = {}; ctx.data.R.nicRecv(5); if (!cur) ctx.data.R.flash = {}; } },
        { caption: '<code>rx_burst(4)</code>: DD on 0..3. For each, the driver takes a fresh mbuf from the mempool, swaps it into <code>sw_ring</code>, writes its address into the descriptor and clears DD. <code>nb_hold</code> = 4.',
          run: function (ctx, cur) { var R = ctx.data.R; R.flash = {}; R.harvest(4); if (!cur) R.flash = {}; } },
        { caption: 'Doorbell: <b>tail = rx_tail - 1 = 3</b>. The NIC may use 5..11 and 0..2 again; slot 3 is the new gap.',
          predict: { question: 'nb_hold = 4 and rx_free_thresh = 3. Does this burst end with a tail write?', options: ['Yes: 4 > 3, so the driver rings the doorbell', 'No: the tail moves only when nb_hold reaches the ring size'], answer: 0, explain: 'The rule is <code>if (nb_hold &gt; rx_free_thresh)</code> (ice_rxtx.c). 4 &gt; 3.' },
          run: function (ctx) { ctx.data.R.flash = {}; ctx.data.R.doorbell(); } },
        { caption: 'Six more packets: 5..10 get DD. head = 11.',
          run: function (ctx, cur) { var R = ctx.data.R; R.flash = {}; R.nicRecv(6); if (!cur) R.flash = {}; } },
        { caption: '<code>rx_burst(4)</code> takes 4..7 (rx_tail becomes 8), nb_hold = 4 &gt; 3, so the driver writes <b>tail = 7</b>.',
          predict: { question: 'After harvesting 4..7, rx_tail = 8. Which value does the driver write into the tail register?', options: ['7', '8', '11'], answer: 0, explain: 'tail = rx_tail - 1. Descriptor 7 stays with the driver as the gap, so head == tail can only mean "no buffers".' },
          run: function (ctx, cur) { var R = ctx.data.R; R.flash = {}; R.harvest(4); R.doorbell(); if (!cur) R.flash = {}; } },
        { caption: 'Eight packets fit (11, 0..6); the ninth finds head == tail and is dropped by the NIC: <b>imissed = 1</b>. The driver never sees it.',
          predict: { question: 'Nine packets arrive at once. The NIC owns 11 and 0..6 (8 descriptors). How many are dropped?', options: ['0', '1', '3'], answer: 1, explain: 'Only descriptors in [head, tail) can take a packet: 8 of them.' },
          run: function (ctx, cur) { var R = ctx.data.R; R.flash = {}; R.nicRecv(9); if (!cur) R.flash = {}; } },
        { caption: '<code>rx_burst(4)</code> takes 8..11, nb_hold = 4, doorbell: tail = 11. Descriptors 0..6 still wait with DD set.',
          run: function (ctx, cur) { var R = ctx.data.R; R.flash = {}; R.harvest(4); R.doorbell(); if (!cur) R.flash = {}; } },
        { caption: '<code>rte_eth_rx_queue_count()</code> would return 7 now (DD on 0..6), and <code>rte_eth_rx_descriptor_status(port, q, 7)</code> would say AVAIL. The only cure for imissed is to poll more often or harvest more per poll.' }
      ]
    });
  })();

  /* ------------------------------------------------------------------
   * Widget 2: RX ring under load (continuous animation)
   * ------------------------------------------------------------------ */
  (function () {
    var root = $('w-rxlive'); if (!root) return;
    var svg = root.querySelector('svg');
    var N = 32;
    var view = new RingView(svg, N, 330, 145, 100, {});
    var wire = S.box(svg, 14, 110, 110, 70, 'wire', 'c4');
    wire.label.setAttribute('y', 132);
    var arrTxt = S.text(svg, 69, 156, '', 'svg-label center small');
    var dropTxt = S.text(svg, 69, 200, 'drop!', 'svg-label center bold');
    dropTxt.style.fill = 'var(--c4)';
    S.arrow(svg, 126, 145, 210, 145, 'c4');
    var mpBox = S.box(svg, 480, 40, 150, 56, '', 'c2');
    var appBox = S.box(svg, 480, 116, 150, 56, '', 'c1');
    var holdBox = S.box(svg, 480, 192, 150, 56, '', 'c5');
    var ids = ['arr', 'poll', 'burst', 'th'];
    var fmt = { arr: function (v) { return v + '/s'; }, poll: function (v) { return v + '/s'; }, burst: String, th: String };
    ids.forEach(function (k) { CourseJS.bindRange('#lv-' + k, '#lv-' + k + '-o', fmt[k]); });
    var R, accA, accP, tFlash, phase;
    function val(k) { return parseFloat($('lv-' + k).value); }
    function stats() {
      $('lv-rx').textContent = CourseJS.fmt(R.got);
      $('lv-miss').textContent = CourseJS.fmt(R.miss);
      $('lv-db').textContent = CourseJS.fmt(R.db);
      $('lv-ppd').textContent = R.db ? CourseJS.fmt(R.got / R.db, 1) : '-';
      $('lv-qc').textContent = R.doneCount();
      mpBox.label.textContent = 'tail register = ' + R.tail;
      appBox.label.textContent = 'app got ' + R.got;
      holdBox.label.textContent = 'nb_hold ' + R.hold;
    }
    var anim = new CourseJS.Animator({
      root: root, autoplay: 'visible',
      onReset: function () {
        R = new RxRing(N); accA = 0; accP = 0; tFlash = 0; phase = 0;
        view.render(R); stats(); dropTxt.style.opacity = 0;
      },
      onFrame: function (dt) {
        var arr = val('arr'), polls = val('poll'), burst = val('burst'), th = val('th');
        var vec = $('lv-vec').checked, bursty = $('lv-bursty').checked;
        phase += dt;
        var rate = arr;
        if (bursty) { var p = phase % 3; rate = p < 1 ? arr * 3 : 0; }
        accA += dt * rate; accP += dt * polls;
        while (accA >= 1) { accA -= 1; R.nicRecv(1); }
        while (accP >= 1) {
          accP -= 1;
          var want = burst;
          if (vec) {
            want = Math.max(4, Math.floor(burst / 4) * 4);
            var avail = Math.floor(R.doneCount() / 4) * 4;
            want = Math.min(want, avail);
          }
          R.harvest(want);
          if (vec) { if (R.hold >= 8) R.doorbell(); }
          else if (R.hold > th) R.doorbell();
        }
        tFlash += dt;
        if (tFlash > 0.25) { tFlash = 0; R.flash = {}; }
        dropTxt.style.opacity = R.dropFlash ? 1 : Math.max(0, parseFloat(dropTxt.style.opacity || 0) - dt * 2);
        R.dropFlash = 0;
        arrTxt.textContent = (bursty ? 'trains, avg ' : '') + arr + ' pkt/s';
        view.render(R); stats();
      }
    });
    ['lv-vec', 'lv-bursty'].forEach(function (id) { $(id).addEventListener('change', function () { anim.reset(); }); });
    ['lv-th', 'lv-burst'].forEach(function (id) { $(id).addEventListener('change', function () { anim.reset(); }); });
  })();

  /* ------------------------------------------------------------------
   * Widget 3: TX ring stepper
   * ------------------------------------------------------------------ */
  (function () {
    var root = $('w-txstep'); if (!root) return;
    var svg = root.querySelector('svg');
    var N = 16, RS = 4, FREE = 4, W = 36, X0 = 32, Y = 70;
    var slots = [], rsm = [], idx = [];
    for (var i = 0; i < N; i++) {
      slots.push(S.rect(svg, X0 + i * W, Y, W - 4, 40, 'slot-free'));
      rsm.push(S.text(svg, X0 + i * W + (W - 4) / 2, Y - 10, '', 'rsmark center'));
      rsm[i].setAttribute('text-anchor', 'middle');
      idx.push(S.text(svg, X0 + i * W + (W - 4) / 2, Y + 54, String(i), 'svg-label center small'));
    }
    function mkPtr(cls, txtCls, label) {
      var g = S.group(svg, 'svg-fade');
      S.el('path', { d: 'M0,-7 L6,5 L-6,5 Z', 'class': cls }, g);
      S.text(g, 10, 4, label, 'svg-label small bold ' + txtCls);
      return g;
    }
    var pTail = mkPtr('ptr-tail', 'txt-tail', 'tx_tail');
    var pNic = mkPtr('ptr-nic', 'txt-nic', 'NIC done up to');
    var pClean = mkPtr('ptr-sw', 'txt-sw', 'next to clean');
    function place(p, i, yoff) {
      var x = X0 + i * W + (W - 4) / 2;
      p.setAttribute('transform', 'translate(' + x + ',' + (Y + 72 + yoff) + ')');
    }
    var info = S.text(svg, 20, 214, '', 'svg-label mono small');
    var info2 = S.text(svg, 20, 30, '', 'svg-label small bold');
    function M() { return { posted: [], rs: [], dd: [], tail: 0, nic: 0, clean: 0, free: N - 1, freed: 0, unsent: 0, ret: null }; }
    function post(m, k) {
      var n = Math.min(k, m.free);
      for (var j = 0; j < n; j++) {
        var i = m.tail; m.posted[i] = 1; m.dd[i] = 0; m.rs[i] = ((i + 1) % RS) === 0;
        m.tail = (i + 1) % N;
      }
      m.free -= n; m.unsent = k - n; m.ret = n; return n;
    }
    function nicSend(m, upto) {
      while (m.nic !== upto) { if (m.rs[m.nic]) m.dd[m.nic] = 1; m.nic = (m.nic + 1) % N; }
    }
    function cleanup(m) {
      while (N - 1 - m.free >= RS) {
        var r = (m.clean + RS - 1) % N;
        if (!m.dd[r]) break;
        for (var j = 0; j < RS; j++) { var i = (m.clean + j) % N; m.posted[i] = 0; m.dd[i] = 0; m.rs[i] = false; }
        m.clean = (m.clean + RS) % N; m.free += RS; m.freed += RS;
      }
    }
    function render(m) {
      for (var i = 0; i < N; i++) {
        var cls = !m.posted[i] ? 'slot-free' : (m.dd[i] ? 'slot-txdone' : 'slot-full');
        slots[i].setAttribute('class', cls);
        rsm[i].textContent = m.posted[i] && m.rs[i] ? 'RS' : '';
      }
      place(pTail, m.tail, 0); place(pNic, m.nic, 22); place(pClean, m.clean, 44);
      info.textContent = 'nb_free=' + m.free + '   tx_free_thresh=' + FREE + '   mbufs freed so far=' + m.freed;
      info2.textContent = m.ret !== null ? 'last tx_burst returned ' + m.ret + (m.unsent ? ' (' + m.unsent + ' not accepted: still the app\'s)' : '') : '';
    }
    svg.setAttribute('viewBox', '0 0 640 226');
    new CourseJS.Stepper(root, {
      interval: 2600,
      reset: function (ctx) { ctx.data.m = M(); },
      onStep: function (i, ctx) { render(ctx.data.m); },
      steps: [
        { caption: 'Empty ring: 15 free descriptors (one gap), tx_tail = 0, nothing to clean.' },
        { caption: '<code>tx_burst(6)</code>: descriptors 0..5 get mbufs. RS is set on 3, the last of the first group of 4. Doorbell: tail = 6.',
          run: function (ctx) { post(ctx.data.m, 6); } },
        { caption: 'The NIC sends 0..5 and writes DD back <b>only on 3</b>. 4 and 5 are on the wire but unreported.',
          predict: { question: 'The NIC has sent descriptors 0..5. On which does it write DD back?', options: ['All six', 'Only 3', '3 and 5'], answer: 1, explain: 'Only descriptors with RS get a write-back. 5 is not an RS descriptor (RS is on every 4th: 3, 7, 11, 15).' },
          run: function (ctx) { nicSend(ctx.data.m, 6); } },
        { caption: '<code>tx_burst(7)</code>: 6..12 are posted, RS on 7 and 11. nb_free = 2. The NIC has not finished them yet.',
          run: function (ctx) { post(ctx.data.m, 7); } },
        { caption: 'Next <code>tx_burst</code> starts with nb_free = 2 &lt; 4, so it cleans: DD on 3 frees 0..3 in one go. 4..7 must wait for DD on 7.',
          predict: { question: 'nb_free = 2 &lt; tx_free_thresh = 4. What does the cleanup free?', options: ['0..3, the completed RS group', '0..5, everything already sent', 'Nothing'], answer: 0, explain: 'Cleanup works in whole RS groups and needs DD on the group\'s RS descriptor. Only 3 has DD.' },
          run: function (ctx) { cleanup(ctx.data.m); } },
        { caption: 'The app asked for 8, but only 6 descriptors were free: 13, 14, 15, 0, 1, 2. <code>tx_burst</code> returns 6.',
          predict: { question: 'The app passes 8 packets; 6 descriptors are free. What happens to the other 2?', options: ['tx_burst returns 6; the app still owns 2 mbufs', 'The PMD queues 2 internally and returns 8', 'Nothing is sent; it returns 0'], answer: 0, explain: 'A PMD never keeps packets it did not accept. Retry them, buffer them, or free them, or they leak (ch8).' },
          run: function (ctx) { post(ctx.data.m, 8); } },
        { caption: 'The ring is full. Once the NIC writes DD on 7, 11 and 15, the next burst (or <code>rte_eth_tx_done_cleanup()</code>) frees 4..15 in three groups.',
          run: function (ctx, cur) { if (cur) { nicSend(ctx.data.m, ctx.data.m.tail); } } },
        { caption: 'After cleanup: 12 more mbufs freed, nb_free = 12. Descriptors 0..2 stay attached until a later RS descriptor completes.',
          run: function (ctx) { var m = ctx.data.m; nicSend(m, m.tail); cleanup(m); } }
      ]
    });
  })();

  /* ------------------------------------------------------------------
   * Widget 4: doorbell ordering
   * ------------------------------------------------------------------ */
  (function () {
    var root = $('w-doorbell'); if (!root) return;
    var STORES = [
      { k: 'addr', code: 'txd->buf_addr = 0x7f3a2000', v: '0x7f3a2000', old: '0x7f1c8800 (stale)' },
      { k: 'len', code: 'txd->len = 60', v: '60', old: '0' },
      { k: 'cmd', code: 'txd->cmd = EOP | RS', v: 'EOP|RS', old: '0' },
      { k: 'tail', code: 'TAIL register = 5 (doorbell)', v: '5', old: '4' }
    ];
    var order = [0, 1, 2, 3], visible = 0, predicted = null;
    var list = $('db-list'), bar = $('db-bar'), svg = $('db-svg');
    var msg = null;
    function barrierOk() { return order[3] === 3; }
    function move(pos, d) {
      var np = pos + d; if (np < 0 || np > 3) return;
      var a = order[pos], b = order[np];
      if (bar.checked && (a === 3 || b === 3)) { msg = 'With rte_io_wmb() the tail store cannot become visible before the descriptor stores.'; draw(); return; }
      order[pos] = b; order[np] = a; msg = null; restart();
    }
    function drawList() {
      clear(list);
      order.forEach(function (si, pos) {
        var li = document.createElement('li');
        if (si === 3 && bar.checked) li.className = 'locked';
        if (pos < visible) li.className += ' vis';
        li.innerHTML = '<span class="n">' + (pos + 1) + '.</span><span class="grow">' + STORES[si].code + '</span>';
        var up = document.createElement('button'); up.className = 'btn small'; up.type = 'button'; up.textContent = '▲'; up.title = 'make visible earlier';
        var dn = document.createElement('button'); dn.className = 'btn small'; dn.type = 'button'; dn.textContent = '▼'; dn.title = 'make visible later';
        up.disabled = pos === 0; dn.disabled = pos === 3;
        up.addEventListener('click', function () { move(pos, -1); });
        dn.addEventListener('click', function () { move(pos, 1); });
        li.appendChild(up); li.appendChild(dn);
        list.appendChild(li);
      });
      if (bar.checked) {
        var li2 = document.createElement('li'); li2.className = 'locked';
        li2.innerHTML = '<span class="n"></span><span class="grow small">rte_io_wmb() sits before store 4: it may not pass stores 1-3</span>';
        list.insertBefore(li2, list.children[3]);
      }
    }
    function drawSvg() {
      clear(svg);
      var shown = {}; for (var p = 0; p < visible; p++) shown[order[p]] = 1;
      S.rect(svg, 6, 10, 200, 128, 'svg-box c2');
      S.text(svg, 16, 30, 'descriptor 4 (RAM)', 'svg-label bold small');
      ['addr', 'len', 'cmd'].forEach(function (k, i) {
        var y = 54 + i * 28;
        S.text(svg, 16, y, k + ':', 'svg-label mono small');
        var t = S.text(svg, 60, y, shown[i] ? STORES[i].v : STORES[i].old, 'svg-label mono small' + (shown[i] ? ' bold' : ' muted'));
      });
      S.rect(svg, 230, 10, 124, 62, 'svg-box c4');
      S.text(svg, 292, 32, 'NIC BAR', 'svg-label center bold small');
      S.text(svg, 292, 54, 'TAIL = ' + (shown[3] ? '5' : '4'), 'svg-label center mono small' + (shown[3] ? ' bold' : ''));
      if (shown[3]) {
        S.arrow(svg, 290, 74, 200, 100, 'c4');
        S.text(svg, 230, 104, 'NIC DMA-reads desc 4', 'svg-label small');
        /* the NIC fetches the descriptor as soon as the tail moves: snapshot at that moment */
        var snap = {}, tp = order.indexOf(3);
        for (var q = 0; q < tp; q++) snap[order[q]] = 1;
        var fetched = [0, 1, 2].map(function (i) { return snap[i] ? STORES[i].v : STORES[i].old; });
        var whole = snap[0] && snap[1] && snap[2];
        S.rect(svg, 6, 150, 348, 74, 'svg-box ' + (whole ? 'c2' : 'c4'));
        S.text(svg, 16, 170, 'NIC fetched (when TAIL moved): addr=' + fetched[0], 'svg-label mono small').style.fontSize = '10.5px';
        S.text(svg, 16, 192, 'len=' + fetched[1] + '  cmd=' + fetched[2], 'svg-label mono small');
        S.text(svg, 16, 214, whole ? 'complete: the right 60 bytes go out' : 'torn: stale buffer / length 0 / no EOP', 'svg-label small bold');
      } else {
        S.text(svg, 16, 172, 'The NIC does nothing until the tail changes.', 'svg-label small muted');
      }
    }
    function verdict() {
      var v = $('db-verdict');
      if (visible < 4) { v.innerHTML = ''; return; }
      var ok = barrierOk();
      v.innerHTML = '<p class="db-verdict ' + (ok ? 'ok' : 'bad') + '">' + (ok
        ? 'Correct order: descriptor fields first, doorbell last. That is what rte_io_wmb() (or rte_write32()) guarantees on every architecture.'
        : 'Torn descriptor. On x86 this order cannot happen (stores become visible in program order); on Arm or POWER without rte_io_wmb() it can.') +
        (predicted !== null ? ' Your prediction was ' + (predicted === ok ? 'right.' : 'wrong.') : '') + '</p>';
    }
    function askPredict() {
      var box = $('db-predict'); clear(box);
      var q = document.createElement('span'); q.className = 'small';
      q.innerHTML = '<b>Predict:</b> the next store is the tail write and the NIC will fetch at once. Will it see a complete descriptor?';
      box.appendChild(q);
      [['complete', true], ['torn', false]].forEach(function (o) {
        var b = document.createElement('button'); b.type = 'button'; b.className = 'btn small'; b.textContent = o[0];
        b.addEventListener('click', function () { predicted = o[1]; clear(box); visible++; draw(); });
        box.appendChild(b);
      });
    }
    function draw() {
      drawList(); drawSvg(); verdict();
      $('db-count').textContent = visible + ' / 4 stores visible' + (msg ? ' — ' + msg : '');
      $('db-step').disabled = visible >= 4;
    }
    function restart() { visible = 0; predicted = null; clear($('db-predict')); draw(); }
    $('db-step').addEventListener('click', function () {
      if (visible >= 4) return;
      if (order[visible] === 3 && predicted === null) { askPredict(); return; }
      visible++; draw();
    });
    $('db-step0').addEventListener('click', restart);
    $('db-reset').addEventListener('click', function () { order = [0, 1, 2, 3]; msg = null; restart(); });
    $('db-shuffle').addEventListener('click', function () {
      var a = bar.checked ? [0, 1, 2] : [0, 1, 2, 3];
      for (var i = a.length - 1; i > 0; i--) { var j = Math.floor(Math.random() * (i + 1)); var t = a[i]; a[i] = a[j]; a[j] = t; }
      order = bar.checked ? a.concat([3]) : a; msg = null; restart();
    });
    bar.addEventListener('change', function () {
      if (bar.checked && order[3] !== 3) { order = order.filter(function (x) { return x !== 3; }).concat([3]); }
      msg = null; restart();
    });
    order = [0, 3, 1, 2];   /* start with a broken order to make the point */
    restart();
  })();

  /* ------------------------------------------------------------------
   * Widget 5: SIMD lanes animation
   * ------------------------------------------------------------------ */
  (function () {
    var root = $('w-lanes'); if (!root) return;
    var svg = root.querySelector('svg');
    var FIELDS = [['ptyp', 'c4'], ['len', 'c3'], ['vlan', 'c5'], ['rss', 'c1']];
    var MBUF = [2, 1, 3, 0];   /* mbuf order after the shuffle: len, vlan, rss, ptype index (ol_flags are NOT made here) */
    var MB_LABEL = ['ptype', 'len', 'vlan', 'hash'];
    var bw = 30, bh = 20;
    S.text(svg, 10, 18, '4 RX descriptors (DMA memory)', 'svg-label small bold');
    S.text(svg, 10, 120, 'one 512-bit register, 4 lanes', 'svg-label small bold');
    S.text(svg, 10, 222, '4 mbufs (rx_descriptor_fields1)', 'svg-label small bold');
    var regRect = S.rect(svg, 18, 128, 604, 40, 'svg-box c7 dashed');
    var blocks = [];
    var ddDone = [1, 1, 1, 0];
    for (var d = 0; d < 4; d++) {
      var lx = 30 + d * 150;
      S.rect(svg, lx - 6, 26, 4 * bw + 12, bh + 12, 'svg-box ghost');
      S.rect(svg, lx - 6, 228, 4 * bw + 12, bh + 12, 'svg-box ghost');
      S.text(svg, lx + 2 * bw, 276, 'mbuf ' + d, 'svg-label center small muted');
      for (var f = 0; f < 4; f++) {
        var g = S.group(svg);
        var r = S.rect(g, 0, 0, bw - 2, bh, 'svg-box ' + FIELDS[f][1]);
        var t = S.text(g, (bw - 2) / 2, bh / 2 + 1, FIELDS[f][0], 'svg-label center small');
        t.style.fontSize = '9px';
        blocks.push({ g: g, d: d, f: f, t: t, r: r });
      }
    }
    var cap = $('lanes-cap');
    var mask = S.text(svg, 320, 196, '', 'svg-label center mono small bold');
    function pos(b, stage) {
      var lx = 30 + b.d * 150;
      if (stage === 0) return [lx + b.f * bw, 32];
      if (stage === 1) return [lx + b.f * bw, 138];
      var k = MBUF.indexOf(b.f);
      if (stage === 2) return [lx + k * bw, 138];
      return [lx + k * bw, 234];
    }
    var CAPS = ['0. the NIC has written 4 descriptors (16 B each); 3 of them have DD set',
      '1. load: one 512-bit (or two 256-bit) unaligned loads pull all 4 descriptors into the lanes',
      '2. shuffle: one _mm*_shuffle_epi8 with a constant mask moves len, vlan, rss and the ptype index to their rx_descriptor_fields1 offsets (rss becomes hash; a ptype table lookup gives packet_type)',
      '3. separately, the status/error bits go through lookup-table shuffles to become ol_flags, which are blended into the 8-byte rearm data (ci_rxq_mbuf_initializer) and stored with it; then store the fields block. DD mask 1110, count trailing ones = 3 packets, the 4th waits'];
    new CourseJS.Animator({
      root: root, autoplay: 'visible',
      onReset: function () { },
      onFrame: function (dt, t) {
        var cyc = t % 6, st = Math.min(3, Math.floor(cyc / 1.4)), fr = Math.min(1, (cyc - st * 1.4) / 0.9);
        var e = CourseJS.ease.inOut(fr);
        blocks.forEach(function (b) {
          var a = pos(b, Math.max(0, st - 1 + (st === 0 ? 1 : 0)));
          var z = pos(b, st);
          if (st === 0) { a = pos(b, 0); z = pos(b, 0); }
          var x = a[0] + (z[0] - a[0]) * e, y = a[1] + (z[1] - a[1]) * e;
          b.g.setAttribute('transform', 'translate(' + x + ',' + y + ')');
          b.g.style.opacity = (st === 3 && !ddDone[b.d]) ? 0.25 : 1;
          b.t.textContent = st >= 2 ? MB_LABEL[b.f] : FIELDS[b.f][0];
        });
        regRect.setAttribute('class', 'svg-box ' + (st === 1 || st === 2 ? 'c5' : 'c7') + ' dashed');
        mask.textContent = st === 3 ? 'DD bits: 1 1 1 0  ->  3 packets' : '';
        cap.textContent = CAPS[st];
      }
    });
  })();

  /* ------------------------------------------------------------------
   * Widget 6: Rx path selection
   * ------------------------------------------------------------------ */
  (function () {
    var root = $('w-path'); if (!root) return;
    var SC = ['cksum', 'vlan', 'rss', 'ts', 'scat'], VEC = ['scat'], VOFF = ['scat', 'cksum', 'vlan', 'rss'];
    var P = [
      { n: 'Scalar', off: SC, simd: 0, sc: false, bulk: false },
      { n: 'Scalar Scattered', off: SC, simd: 0, sc: true, bulk: false },
      { n: 'Scalar Bulk Alloc', off: SC, simd: 0, sc: false, bulk: true },
      { n: 'Vector AVX2', off: VEC, simd: 256, sc: false, bulk: true },
      { n: 'Vector AVX2 Scattered', off: VEC, simd: 256, sc: true, bulk: true },
      { n: 'Offload Vector AVX2', off: VOFF, simd: 256, sc: false, bulk: true },
      { n: 'Offload Vector AVX2 Scattered', off: VOFF, simd: 256, sc: true, bulk: true },
      { n: 'Vector AVX512', off: VEC, simd: 512, sc: false, bulk: true },
      { n: 'Vector AVX512 Scattered', off: VEC, simd: 512, sc: true, bulk: true },
      { n: 'Offload Vector AVX512', off: VOFF, simd: 512, sc: false, bulk: true },
      { n: 'Offload Vector AVX512 Scattered', off: VOFF, simd: 512, sc: true, bulk: true }
    ];
    var NAMES = { cksum: 'CHECKSUM', vlan: 'VLAN_STRIP', rss: 'RSS_HASH', ts: 'TIMESTAMP', scat: 'SCATTER' };
    function ch(id) { return $(id).checked; }
    function update() {
      var req = [];
      ['cksum', 'vlan', 'rss', 'ts', 'scat'].forEach(function (k) { if (ch('ps-' + k)) req.push(k); });
      var scat = ch('ps-scat'), ptp = ch('ps-ptp');
      var maxs = parseInt($('ps-simd').value, 10), cpu = ch('ps-avx512') ? 512 : 256;
      var nb = parseInt($('ps-ring').value, 10), th = parseInt($('ps-th').value, 10);
      var pow2 = (nb & (nb - 1)) === 0;
      var bulk = th >= 32 && th < nb && nb % th === 0;
      var vecOk = pow2 && th >= 32 && nb % th === 0;
      var simd = (ptp || !bulk || !vecOk) ? 0 : Math.min(maxs, cpu);
      if (simd < 256) simd = 0;   /* x86 ice: vector paths start at AVX2 in this table */
      var chosen = -1, chosenP = null, why = [];
      P.forEach(function (p, i) {
        var w = '';
        if (p.sc !== scat) w = scat ? 'not a scattered path' : 'scattered path not needed';
        else if (p.bulk && !bulk) w = 'bulk alloc not allowed (thresh/ring rule)';
        else if (req.some(function (k) { return p.off.indexOf(k) < 0; }))
          w = 'cannot do ' + req.filter(function (k) { return p.off.indexOf(k) < 0; }).map(function (k) { return NAMES[k]; }).join(', ');
        else if (p.simd > simd) w = 'needs ' + p.simd + '-bit SIMD, allowed ' + (simd || 'none');
        else if (chosenP) {
          if (p.simd < chosenP.simd) w = 'narrower than ' + chosenP.n;
          else if (p.simd === chosenP.simd && p.off.length > chosenP.off.length) w = 'more offloads than ' + chosenP.n + ' at same width';
          else if (!p.bulk && bulk && chosenP.bulk) w = 'no bulk alloc, ' + chosenP.n + ' has it';
        }
        if (!w) { chosen = i; chosenP = p; }
        why[i] = w;
      });
      if (chosen < 0) chosen = 0;
      var notes = [];
      if (!pow2) notes.push('ring not a power of 2');
      if (th < 32) notes.push('rx_free_thresh &lt; 32');
      if (nb % th) notes.push('nb_desc % rx_free_thresh != 0');
      if (ptp) notes.push('PTP disables vector paths');
      if (maxs < 512 && cpu === 512) notes.push('AVX-512 capped by the EAL (default 256)');
      $('ps-out').innerHTML = 'rte_eth_rx_burst_mode_get() &rarr; <b>"' + P[chosen].n + '"</b>' +
        (notes.length ? '<br><span class="small muted">' + notes.join('; ') + '</span>' : '');
      var h = '<thead><tr><th>path (info string)</th><th>SIMD</th><th>verdict</th></tr></thead><tbody>';
      P.forEach(function (p, i) {
        h += '<tr' + (i === chosen ? ' class="chosen"' : '') + '><td>' + p.n + '</td><td>' + (p.simd || '-') +
          '</td><td class="why">' + (i === chosen ? 'selected' : (why[i] || 'eligible, but a better one exists')) + '</td></tr>';
      });
      $('ps-tbl').innerHTML = h + '</tbody>';
    }
    CourseJS.$$('input, select', root).forEach(function (el) { el.addEventListener('change', update); });
    update();
  })();

  /* ------------------------------------------------------------------
   * Widget 7: probe anatomy stepper
   * ------------------------------------------------------------------ */
  (function () {
    var root = $('w-probe'); if (!root) return;
    var svg = root.querySelector('svg');
    var cols = [['before main()', 'c7'], ['EAL / vdev bus', 'c6'], ['net_toy PMD', 'c1'], ['ethdev', 'c5']];
    var boxes = [];
    cols.forEach(function (c, i) {
      var x = 10 + i * 158;
      boxes.push(S.box(svg, x, 8, 146, 30, c[0], c[1]));
    });
    var ROWS = [
      [0, 'RTE_PMD_REGISTER_VDEV: constructor', 'rte_vdev_register(&toy_drv)'],
      [1, 'rte_eal_init(): parse --vdev', 'devargs "net_toy0,pattern=0xab"'],
      [1, 'vdev bus probe: name prefix match', 'calls toy_probe(vdev)'],
      [2, 'rte_kvargs_parse(args, keys)', 'unknown key -> -EINVAL'],
      [3, 'rte_eth_vdev_allocate()', 'port id, shared data, dev_private'],
      [2, 'fill data, dev_ops, burst fns', 'rx_queue_count, desc_status ...'],
      [3, 'rte_eth_dev_probing_finish()', 'RTE_ETH_EVENT_NEW, ATTACHED'],
      [3, 'later: rte_eth_dev_start()', 'fp_ops[port] <- burst fns']
    ];
    var rowEls = ROWS.map(function (r, i) {
      var y = 48 + i * 25;
      var g = S.group(svg, 'svg-fade');
      var rect = S.rect(g, 10, y, 620, 22, 'svg-box ' + cols[r[0]][1]);
      rect.setAttribute('rx', 4);
      S.text(g, 20, y + 15, (i + 1) + '. ' + r[1] + '  —  ' + r[2], 'svg-label small mono');
      return g;
    });
    svg.setAttribute('viewBox', '0 0 640 250');
    new CourseJS.Stepper(root, {
      interval: 2200,
      reset: function (ctx) { ctx.data.k = 0; },
      onStep: function (i, ctx) {
        rowEls.forEach(function (g, j) {
          g.style.opacity = j < ctx.data.k ? 1 : 0.12;
          g.querySelector('rect').classList.toggle('svg-highlight', j === ctx.data.k - 1);
        });
      },
      steps: [
        { caption: 'Before anything runs, the PMD is just code linked into the binary.' },
        { caption: 'A constructor (RTE_INIT) generated by <code>RTE_PMD_REGISTER_VDEV(net_toy, toy_drv)</code> runs before <code>main()</code> and adds the driver to the vdev bus list.', run: function (c) { c.data.k = 1; } },
        { caption: '<code>rte_eal_init()</code> parses <code>--vdev=net_toy0,pattern=0xab</code> into a devargs entry for the vdev bus.', run: function (c) { c.data.k = 2; } },
        { caption: 'The bus scan finds the device and matches its name against registered drivers by prefix (net_toy0 starts with net_toy), then calls the probe.', run: function (c) { c.data.k = 3; },
          predict: { question: 'Which driver would --vdev=net_toy7 match?', options: ['net_toy (prefix match)', 'none: names must match exactly', 'whichever registered last'], answer: 0, explain: 'vdev matches by driver name (or alias) prefix, so any suffix such as 0 or 7 works and becomes part of the port name.' } },
        { caption: 'The probe validates its devargs against its key list. A typo like <code>colour=red</code> fails the probe here (section 10 shows the output).', run: function (c) { c.data.k = 4; } },
        { caption: '<code>rte_eth_vdev_allocate(vdev, sizeof(priv))</code>: a free port id, the shared <code>rte_eth_dev_data</code>, a zeroed private area on the device\'s NUMA node.', run: function (c) { c.data.k = 5; } },
        { caption: 'The PMD fills MAC, link, flags, <code>dev_ops</code>, and the fast-path pointers in <code>rte_eth_dev</code>.', run: function (c) { c.data.k = 6; } },
        { caption: '<code>rte_eth_dev_probing_finish()</code> runs the NEW event callbacks and marks the port ATTACHED: now RTE_ETH_FOREACH_DEV sees it.', run: function (c) { c.data.k = 7; },
          predict: { question: 'Right after probing_finish, an app calls rte_eth_rx_burst() on the port. What happens?', options: ['It receives packets', 'It hits the dummy function and returns 0', 'Segmentation fault'], answer: 1, explain: 'rte_eth_fp_ops[port] still holds the dummies; the real burst functions are copied at rte_eth_dev_start().' } },
        { caption: 'Only <code>rte_eth_dev_start()</code> copies the burst functions and queue arrays into <code>rte_eth_fp_ops[port]</code> (<code>eth_dev_fp_ops_setup()</code>).', run: function (c) { c.data.k = 8; } }
      ]
    });
  })();

  /* ------------------------------------------------------------------
   * Widget 8: eth_dev_ops map
   * ------------------------------------------------------------------ */
  (function () {
    var root = $('w-ops'); if (!root) return;
    var PMDS = ['net_null', 'net_ring', 'net_tap', 'net_toy'];
    var A = [
      { api: 'rte_eth_dev_configure()', checks: ['port valid', 'port stopped, else -EBUSY', 'queue counts &le; max_rx/tx_queues', 'offloads &sube; capa; MTU; RSS hf &sube; flow_type_rss_offloads'], op: 'dev_ops-&gt;dev_configure', after: 'on failure ethdev rolls the queue arrays back', impl: [1, 1, 1, 1] },
      { api: 'rte_eth_rx_queue_setup()', checks: ['queue id &lt; nb_rx_queues', 'nb_desc within rx_desc_lim (min, max, align)', 'mempool buffer &ge; min_rx_bufsize', 'existing queue released first (rx_queue_release)'], op: 'dev_ops-&gt;rx_queue_setup', after: 'PMD stores its queue in data-&gt;rx_queues[q]', impl: [1, 1, 1, 1] },
      { api: 'rte_eth_dev_start()', checks: ['already started? return 0', 'all queues set up'], op: 'dev_ops-&gt;dev_start', after: 'link_update if no LSC interrupt, then eth_dev_fp_ops_setup(): fast path goes live', impl: [1, 1, 1, 1] },
      { api: 'rte_eth_rx_burst()', checks: ['none in release builds (RTE_ETHDEV_DEBUG_RX adds them)'], op: 'rte_eth_fp_ops[port].rx_pkt_burst(rxq.data[q], ...)', after: 'post-RX callbacks if any (ch12)', impl: [1, 1, 1, 1] },
      { api: 'rte_eth_rx_queue_count()', checks: ['none in release builds'], op: 'rte_eth_fp_ops[port].rx_queue_count(qd)', after: 'NULL in the PMD means the dummy: returns 0, not -ENOTSUP', impl: [0, 0, 0, 1] },
      { api: 'rte_eth_tx_done_cleanup()', checks: ['port valid'], op: 'dev_ops-&gt;tx_done_cleanup(txq, free_cnt)', after: 'NULL: -ENOTSUP', impl: [0, 0, 0, 1] },
      { api: 'rte_eth_stats_get()', checks: ['port valid, stats != NULL', 'zero the struct'], op: 'dev_ops-&gt;stats_get(dev, stats, qstats)', after: 'ethdev adds rx_nombuf from data-&gt;rx_mbuf_alloc_failed', impl: [1, 1, 1, 1] },
      { api: 'rte_eth_xstats_get()', checks: ['count generic + per-queue + driver xstats'], op: 'dev_ops-&gt;xstats_get (after the generic stats_get part)', after: 'per-queue entries only with RTE_ETH_DEV_AUTOFILL_QUEUE_XSTATS; with NULL the app still gets the generic and per-queue xstats (net_toy adds its own in exercise 1)', impl: [0, 0, 0, 0] },
      { api: 'rte_eth_link_get_nowait()', checks: ['port valid', 'LSC interrupts on and started? read data-&gt;dev_link'], op: 'dev_ops-&gt;link_update(dev, 0)', after: 'NULL: -ENOTSUP', impl: [1, 1, 1, 1] },
      { api: 'rte_eth_dev_set_mtu()', checks: ['MTU within min_mtu..max_mtu', 'fits the mbuf if started without SCATTER'], op: 'dev_ops-&gt;mtu_set', after: 'stores data-&gt;mtu on success', impl: [1, 0, 1, 0] },
      { api: 'rte_eth_promiscuous_disable()', checks: ['already off? return 0'], op: 'dev_ops-&gt;promiscuous_disable', after: 'NULL: -ENOTSUP (net_null stays promiscuous)', impl: [0, 1, 1, 0] },
      { api: 'rte_eth_dev_flow_ctrl_set()', checks: ['send_xon / mac_ctrl_frame_fwd sane'], op: 'dev_ops-&gt;flow_ctrl_set', after: 'net_tap implements it but rejects every mode except NONE (-ENOTSUP)', impl: [0, 0, 1, 0] },
      { api: 'rte_eth_fec_get_capability()', checks: ['array/num consistent'], op: 'dev_ops-&gt;fec_get_capability', after: 'NULL: -ENOTSUP', impl: [0, 0, 0, 0] },
      { api: 'rte_eth_rx_burst_mode_get()', checks: ['queue id valid', 'zero the struct'], op: 'dev_ops-&gt;rx_burst_mode_get', after: 'NULL: -ENOTSUP', impl: [0, 0, 0, 1] }
    ];
    var list = $('ops-list');
    function show(i) {
      CourseJS.$$('button', list).forEach(function (b, k) { b.classList.toggle('on', k === i); });
      var a = A[i], h = '<div class="ops-step api"><b>' + a.api + '</b> (lib/ethdev/rte_ethdev.c or the inline in rte_ethdev.h)</div>';
      a.checks.forEach(function (c) { h += '<div class="ops-step chk">check: ' + c + '</div>'; });
      h += '<div class="ops-step op">call <b>' + a.op + '</b></div><div class="ops-step res">' + a.after + '; errors pass through eth_err() (-EIO if the device was removed)</div>';
      $('ops-path').innerHTML = h;
      /* short labels so all four PMD columns fit a narrow column (net_toy is the one that differs) */
      var cb = a.op.replace(/\(.*$/, '').replace(/^dev_ops-&gt;/, '').replace(/^rte_eth_fp_ops\[port\]\./, '').replace(/ .*$/, '');
      var t = '<thead><tr><th>callback</th>' + PMDS.map(function (p) { return '<th title="' + p + '">' + p.replace(/^net_/, '') + '</th>'; }).join('') + '</tr></thead><tbody><tr><td><code>' + cb + '</code></td>' +
        a.impl.map(function (v) { return '<td class="' + (v ? 'yes' : 'no') + '">' + (v ? 'yes' : 'NULL') + '</td>'; }).join('') + '</tr></tbody>';
      $('ops-impl').innerHTML = t;
    }
    A.forEach(function (a, i) {
      var b = document.createElement('button'); b.type = 'button'; b.textContent = a.api;
      b.addEventListener('click', function () { show(i); });
      list.appendChild(b);
    });
    show(0);
  })();

  /* ------------------------------------------------------------------
   * Widget 9: NIC feature filter
   * ------------------------------------------------------------------ */
  (function () {
    var root = $('w-nic'); if (!root || !window.NIC_FEATURES) return;
    var D = window.NIC_FEATURES, BUILT = ['af_packet', 'af_xdp', 'tap', 'vhost', 'virtio', 'memif', 'pcap', 'failsafe'];
    var PLATFORM = ['FreeBSD', 'Linux', 'Windows', 'ARMv7', 'ARMv8', 'LoongArch64', 'Power8', 'rv64', 'x86-32', 'x86-64'];
    var picked = {}, sel = 'Features', detail = null;
    var pmds = Object.keys(D.pmds).sort();
    function has(p, sec, f) {
      var v = (D.pmds[p][sec] || {})[f];
      return v === 'Y' || ($('nf-partial').checked && v === 'P');
    }
    function matching() {
      return pmds.filter(function (p) {
        return Object.keys(picked).every(function (key) {
          var parts = key.split('||'); return has(p, parts[0], parts[1]);
        });
      });
    }
    function drawFeats() {
      var q = $('nf-q').value.trim().toLowerCase(), box = $('nf-feats'); clear(box);
      (D.order[sel] || []).forEach(function (f) {
        if (sel === 'Features' && PLATFORM.indexOf(f) >= 0) return;
        if (q && f.toLowerCase().indexOf(q) < 0) return;
        var n = pmds.filter(function (p) { return has(p, sel, f); }).length;
        var l = document.createElement('label');
        var cb = document.createElement('input'); cb.type = 'checkbox';
        var key = sel + '||' + f; cb.checked = !!picked[key];
        cb.addEventListener('change', function () { if (cb.checked) picked[key] = 1; else delete picked[key]; drawPmds(); });
        l.appendChild(cb);
        var s = document.createElement('span'); s.textContent = f; l.appendChild(s);
        var c = document.createElement('span'); c.className = 'cnt'; c.textContent = n; l.appendChild(c);
        box.appendChild(l);
      });
    }
    function drawPmds() {
      var m = matching(), box = $('nf-pmds'); clear(box);
      m.forEach(function (p) {
        var c = document.createElement('button'); c.type = 'button';
        c.className = 'chip' + (BUILT.indexOf(p) >= 0 ? ' built' : '') + (p === detail ? ' on' : '');
        c.textContent = p;
        c.addEventListener('click', function () { detail = p; drawPmds(); drawDetail(); });
        box.appendChild(c);
      });
      var n = Object.keys(picked).length;
      $('nf-count').textContent = m.length + ' of ' + pmds.length + ' PMDs' + (n ? ' claim all ' + n + ' selected' : '');
    }
    function drawDetail() {
      var el = $('nf-detail'); if (!detail) return;
      var e = D.pmds[detail], f = e.Features || {};
      var feats = D.order.Features.filter(function (k) { return f[k] && PLATFORM.indexOf(k) < 0; })
        .map(function (k) { return k + (f[k] === 'P' ? ' (P)' : ''); });
      var items = Object.keys(e['rte_flow items'] || {}), acts = Object.keys(e['rte_flow actions'] || {});
      el.innerHTML = '<b>' + detail + '</b> (doc/guides/nics/features/' + detail + '.ini): ' + feats.length + ' features: ' +
        (feats.join(', ') || 'none besides platforms') +
        (items.length ? '<br>rte_flow items (' + items.length + '): ' + items.join(', ') : '') +
        (acts.length ? '<br>rte_flow actions (' + acts.length + '): ' + acts.join(', ') : '');
    }
    $('nf-sec').addEventListener('change', function () { sel = this.value; drawFeats(); });
    $('nf-q').addEventListener('input', drawFeats);
    $('nf-partial').addEventListener('change', function () { drawFeats(); drawPmds(); });
    $('nf-clear').addEventListener('click', function () { picked = {}; detail = null; $('nf-detail').textContent = 'Tick features to keep only the PMDs that claim all of them. Green chips are PMDs built on this machine. Click a chip for its full list.'; drawFeats(); drawPmds(); });
    /* start with a meaningful question: who claims descriptor status and TSO? */
    picked['Features||Descriptor status'] = 1;
    picked['Features||TSO'] = 1;
    drawFeats(); drawPmds();
  })();
});
