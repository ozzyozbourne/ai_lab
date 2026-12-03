/* Chapter 15: distributor flow-affinity animation.
 * A simplified model of rte_distributor_process() in burst mode
 * (lib/distributor/rte_distributor.c):
 *   - a packet whose tag is in flight or in the backlog of worker w goes to w
 *   - any other packet goes to the "current" worker (a round-robin pointer)
 *   - a backlog holds at most 8 packets (RTE_DIST_BURST_SIZE); when the
 *     chosen backlog is full the distributor core waits (stall)
 * Workers take packets from their backlog one at a time, spend 1..3 ticks on
 * each and return them; returns arrive in completion order, not arrival
 * order. Simplification: the real library advances the round-robin pointer
 * once per burst of 8 and hands packets over in cache-line sized bursts. */
(function () {
  'use strict';
  var CJ = window.CourseJS, S = CJ.svg;
  var TAGS = ['A', 'B', 'C', 'D', 'E', 'F'];
  var TCOL = ['c1', 'c2', 'c3', 'c5', 'c6', 'c4'];
  var BL = 8;

  function distWidget() {
    var root = document.getElementById('w-dist');
    if (!root) return;
    var svg = root.querySelector('svg');
    var heavyEl = root.querySelector('#dw-heavy'), nwEl = root.querySelector('#dw-workers');
    var outEl = root.querySelector('.dw-out');
    var st, rnd = Math.random, acc = 0;

    function reset() {
      var n = +nwEl.value;
      st = { input: [], seq: 0, rr: 0, stalls: 0, ret: [], lastRet: -1, ooo: 0, nret: 0, workers: [], tick: 0, why: '' };
      for (var i = 0; i < n; i++) st.workers.push({ cur: null, left: 0, bl: [], done: 0, busy: 0, tags: {} });
      refill();
      draw();
    }
    function newPkt() {
      var t;
      if (heavyEl.checked) t = rnd() < 0.5 ? 0 : 1 + Math.floor(rnd() * 5);
      else t = Math.floor(rnd() * 6);
      return { tag: t, seq: st.seq++ };
    }
    function refill() { while (st.input.length < 8) st.input.push(newPkt()); }
    function holds(w, tag) {
      if (w.cur && w.cur.tag === tag) return true;
      for (var i = 0; i < w.bl.length; i++) if (w.bl[i].tag === tag) return true;
      return false;
    }
    function tick() {
      st.tick++;
      /* 1. workers */
      st.workers.forEach(function (w) {
        if (w.cur) {
          w.busy++;
          if (--w.left <= 0) {
            var p = w.cur; w.cur = null; w.done++;
            if (p.seq < st.lastRet) st.ooo++;
            st.lastRet = Math.max(st.lastRet, p.seq); st.nret++;
            st.ret.push(p); if (st.ret.length > 12) st.ret.shift();
          }
        }
        if (!w.cur && w.bl.length) { w.cur = w.bl.shift(); w.left = 1 + Math.floor(rnd() * 3); w.tags[w.cur.tag] = 1; }
      });
      /* 2. distributor: up to 2 packets per tick */
      st.why = '';
      for (var k = 0; k < 2; k++) {
        var p = st.input[0], tgt = -1, i;
        for (i = 0; i < st.workers.length; i++) if (holds(st.workers[i], p.tag)) { tgt = i; break; }
        var matched = tgt >= 0;
        if (!matched) tgt = st.rr;
        var w = st.workers[tgt];
        if (w.bl.length >= BL) {
          st.stalls++;
          st.why = 'stall: worker ' + tgt + ' backlog full (' + (matched ? 'tag ' + TAGS[p.tag] + ' is pinned there' : 'round-robin choice') + ')';
          break;
        }
        w.bl.push(st.input.shift());
        st.why = 'packet ' + p.seq + ' tag ' + TAGS[p.tag] + ' -> worker ' + tgt + (matched ? ' (tag already in flight there)' : ' (new tag: current worker)');
        if (!matched) st.rr = (st.rr + 1) % st.workers.length;
        refill();
      }
    }
    function pkt(x, y, p, cls) {
      var r = S.rect(svg, x, y, 22, 18, 'svg-fill-' + TCOL[p.tag] + ' dw-pkt' + (cls ? ' ' + cls : ''));
      r.setAttribute('rx', 3);
      S.text(svg, x + 11, y + 9.5, TAGS[p.tag], 'svg-label center small bold dw-pkt-t');
    }
    function draw() {
      S.clear(svg);
      var n = st.workers.length, H = 250, gap = H / n;
      S.text(svg, 10, 16, 'input (next 8)', 'svg-label small bold');
      for (var i = 0; i < st.input.length; i++) pkt(10 + (i % 4) * 26, 104 + Math.floor(i / 4) * 24, st.input[i]);
      S.arrow(svg, 116, 128, 146, 128, 'c3');
      var d = S.box(svg, 150, 100, 90, 56, 'distributor', 'c1');
      d.label.setAttribute('y', 122);
      S.text(svg, 195, 142, 'rr -> w' + st.rr, 'svg-label center small mono');
      st.workers.forEach(function (w, j) {
        var y = 14 + j * gap + (gap - 56) / 2;
        S.arrow(svg, 240, 128, 268, y + 28, 'c1');
        for (var s = 0; s < BL; s++) {
          var sl = S.rect(svg, 272 + s * 25, y + 19, 23, 20, 'svg-slot');
          sl.setAttribute('rx', 3);
        }
        w.bl.forEach(function (p, s) { pkt(272.5 + s * 25, y + 20, p); });
        S.text(svg, 272, y + 12, 'backlog w' + j + ' (' + w.bl.length + '/8)', 'svg-label small muted');
        S.arrow(svg, 474, y + 28, 494, y + 28, 'c3');
        var b = S.rect(svg, 496, y, 92, 56, 'svg-box c1' + (w.cur ? ' svg-highlight' : ''));
        b.setAttribute('rx', 6);
        S.text(svg, 504, y + 14, 'worker ' + j, 'svg-label small bold');
        if (w.cur) pkt(504, y + 22, w.cur);
        S.text(svg, 532, y + 33, w.cur ? '#' + w.cur.seq : 'idle', 'svg-label small mono');
        var tags = Object.keys(w.tags).map(function (t) { return TAGS[t]; }).join('');
        S.text(svg, 504, y + 51, w.done + ' done ' + (tags ? '[' + tags + ']' : ''), 'svg-label small mono');
        S.arrow(svg, 588, y + 28, 606, y + 28, 'c3');
      });
      S.text(svg, 610, 16, 'returns', 'svg-label small bold');
      st.ret.slice().reverse().forEach(function (p, k) {
        pkt(610, 24 + k * 19.5, p);
        S.text(svg, 638, 34 + k * 19.5, '#' + p.seq, 'svg-label small mono');
      });
      var tot = st.workers.map(function (w) { return w.done; });
      var busy = st.workers.map(function (w) { return st.tick ? Math.round(100 * w.busy / st.tick) + '%' : '-'; });
      outEl.innerHTML = '<div>' + (st.why || 'Press Play (or Step) to start.') + '</div>' +
        '<div>done per worker: <code>' + tot.join(' / ') + '</code> &nbsp; busy: <code>' + busy.join(' / ') + '</code>' +
        ' &nbsp; distributor stalls: <code>' + st.stalls + '</code> &nbsp; returned out of order: <code>' + st.ooo + ' of ' + st.nret + '</code></div>';
    }
    var anim = new CJ.Animator({
      root: root, autoplay: 'visible',
      onReset: function () { acc = 0; reset(); },
      onFrame: function (dt) { acc += dt; if (acc >= 0.45) { acc = 0; tick(); draw(); } }
    });
    root.querySelector('#dw-step').addEventListener('click', function () { anim.pause(); tick(); draw(); });
    heavyEl.addEventListener('change', function () { anim.reset(); });
    nwEl.addEventListener('change', function () { anim.reset(); });
  }
  CJ.ready(distWidget);
})();
