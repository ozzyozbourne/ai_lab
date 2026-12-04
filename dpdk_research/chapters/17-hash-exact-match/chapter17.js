/* Chapter 17 widgets: cuckoo displacement stepper, load-factor simulator,
 * bulk-lookup timeline and Bloom filter grid. Vanilla JS on top of
 * ../../assets/course.js (CourseJS). Works from file://. */
(function () {
  'use strict';
  var CJ = window.CourseJS;
  var S = CJ.svg;

  /* small seeded PRNG (mulberry32) so every learner sees the same "random" keys */
  function prng(seed) {
    var a = seed >>> 0;
    return function () {
      a = (a + 0x6D2B79F5) >>> 0;
      var t = a;
      t = Math.imul(t ^ (t >>> 15), t | 1);
      t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
      return ((t ^ (t >>> 14)) >>> 0);
    };
  }
  function hex(v, n) { var s = (v >>> 0).toString(16).toUpperCase(); while (s.length < n) s = '0' + s; return '0x' + s; }

  /* ===================================================================
   * 1. Cuckoo displacement stepper (predict, then step)
   *    Toy table: 8 buckets of 4 slots each (the real rte_hash has 8 slots
 *    per bucket); every slot is drawn, so "full" means all 4 are used.
   * =================================================================== */
  function initCuckoo() {
    var root = document.getElementById('w-cuckoo');
    if (!root) return;
    var svg = root.querySelector('svg');
    var NB = 8, NS = 4;
    var X0 = 52, SW = 64, SG = 4, Y0 = 44, RH = 30, SH = 24;
    var KX = 372, KW = 60, KH = 22;
    var INITIAL = [
      [['A', 3], ['B', 6], ['C', 4], ['D', 2]],
      [['E', 5], ['F', 0], null, null],
      [['P', 6], ['Q', 4], ['R', 6], ['S', 0]],
      [['K', 0], ['L', 5], ['M', 7], null],
      [['T', 7], ['U', 2], ['V', 6], ['W', 0]],
      [['N', 1], ['O', 3], null, null],
      [['G', 2], ['H', 0], ['I', 2], ['J', 4]],
      [['Y', 4], null, null, null]
    ];
    var STORE = 'ABCDEFPQRSKLMTUVWNOGHIJY'.split('');

    function slotXY(b, s) { return { x: X0 + s * (SW + SG), y: Y0 + b * RH }; }
    function storeXY(i) { return { x: KX + (i % 5) * (KW + 2), y: Y0 + Math.floor(i / 5) * (KH + 6) }; }

    var gStatic = S.group(svg), gArrows = S.group(svg), gDyn = S.group(svg), gInfo = S.group(svg);
    S.text(gStatic, 8, 22, 'toy bucket array: 8 buckets x 4 slots (real rte_hash: 8 slots)', 'svg-label small bold');
    S.text(gStatic, KX, 22, 'key store (never moves)', 'svg-label small bold');

    function draw(d) {
      S.clear(gDyn); S.clear(gArrows); S.clear(gInfo);
      d.tokens = {};
      for (var b = 0; b < NB; b++) {
        var y = Y0 + b * RH;
        var rowCls = d.hl[b] ? ' ' + d.hl[b] : '';
        S.rect(gDyn, 4, y - 2, 44, SH + 4, 'svg-box c7' + rowCls, { rx: 4 });
        S.text(gDyn, 26, y + SH / 2, 'bkt ' + b, 'svg-label small center mono');
        for (var s = 0; s < NS; s++) {
          var p = slotXY(b, s), e = d.t[b][s];
          S.rect(gDyn, p.x, p.y, SW, SH, 'svg-slot' + (e ? ' full' : ''), { rx: 3 });
          if (e) {
            var g = S.group(gDyn, 'ck-token');
            var isNew = e[0] === 'Z';
            S.rect(g, 0, 0, SW, SH, 'svg-box ' + (isNew ? 'c1' : 'c3') + (d.mark[e[0]] ? ' svg-highlight' : ''), { rx: 3 });
            S.text(g, 14, SH / 2 + 1, e[0], 'svg-label center bold');
            S.text(g, 44, SH / 2 + 1, '→' + e[1], 'svg-label small center mono');
            S.moveTo(g, p.x, p.y);
            d.tokens[e[0]] = g;
          }
        }
      }
      for (var i = 0; i < d.store.length; i++) {
        var q = storeXY(i), k = d.store[i];
        S.rect(gDyn, q.x, q.y, KW, KH, 'svg-box ' + (k === 'Z' ? 'c1' : 'c2') + (d.storeHl[k] ? ' svg-highlight' : ''), { rx: 3 });
        S.text(gDyn, q.x + 4, q.y + KH / 2 + 1, String(i + 1), 'svg-label small mono', { 'dominant-baseline': 'middle' });
        S.text(gDyn, q.x + KW - 14, q.y + KH / 2 + 1, k, 'svg-label center bold');
      }
      d.arrows.forEach(function (a) {
        var p = slotXY(a.b, a.s);
        var ty = Y0 + a.to * RH + SH / 2;
        var x2 = X0 + NS * (SW + SG) + 2, y1 = p.y + SH / 2 + (a.s - 1.5) * 3;
        var bx = x2 + 14 + a.bend;
        var path = 'M' + x2 + ',' + y1 + ' C' + bx + ',' + y1 + ' ' + bx + ',' + ty + ' ' + (x2 + 4) + ',' + ty;
        S.path(gArrows, path, 'svg-arrow ' + a.cls);
      });
      d.info.forEach(function (line, i) {
        S.text(gInfo, KX, 214 + i * 18, line[0], 'svg-label small' + (line[1] ? ' ' + line[1] : ''));
      });
    }

    function slide(d, key, from, to) {
      var tok = d.tokens[key];
      if (!tok) return;
      S.moveTo(tok, from.x, from.y);
      CJ.tween({ from: { x: from.x, y: from.y }, to: { x: to.x, y: to.y }, duration: 650, ease: CJ.ease.inOut,
        onUpdate: function (v) { S.moveTo(tok, v.x, v.y); } });
    }

    new CJ.Stepper(root, {
      reset: function (ctx) {
        var d = ctx.data;
        d.t = INITIAL.map(function (row) { return row.map(function (e) { return e ? e.slice() : null; }); });
        d.store = STORE.slice();
        d.hl = {}; d.mark = {}; d.storeHl = {}; d.arrows = []; d.info = [];
        draw(d);
      },
      steps: [
        { caption: 'A toy table: 8 buckets of 4 slots (the real rte_hash has 8 slots per bucket). Each slot holds a 16-bit signature and an index into the key store; we show the key\'s letter and its <em>alternative</em> bucket (→n). The keys themselves live in the key store (the right-hand panel; on a narrow screen, scroll the picture sideways).',
          run: function (ctx) {
            ctx.data.info = [['Each entry knows its other bucket:'], ['alt = (bucket ^ sig) & mask', 'mono'], ['so moving it never re-reads the key.']];
            draw(ctx.data);
          } },
        { caption: 'Insert key Z. rte_hash_hash() gives 0x91A73C2A. Primary bucket = hash &amp; 7 = 2. Signature = hash &gt;&gt; 16 = 0x91A7. Alternative = (2 ^ 0x91A7) &amp; 7 = 5.',
          run: function (ctx) {
            var d = ctx.data; d.hl = { 2: 'svg-highlight', 5: 'svg-highlight' };
            d.info = [['hash(Z) = 0x91A73C2A', 'mono'], ['primary = 0x2A & 7 = 2', 'mono'], ['sig = 0x91A7, alt = (2^0x91A7)&7 = 5', 'mono']];
            draw(d);
          } },
        { caption: 'Bucket 2 is full. rte_hash first searches for a way to make room in the <strong>primary</strong> bucket (BFS), even though bucket 5 has free slots. Level 1 of the search: the alternative buckets of the four entries in bucket 2 are 6, 4, 6 and 0. All full.',
          predict: { question: 'Bucket 2 (primary) is full; bucket 5 (alternative) has free slots. What does rte_hash_add_key() try first?',
            options: ['Store Z in bucket 5 straight away', 'Search for a chain of moves that frees a slot in bucket 2'], answer: 1,
            explain: 'In 26.11 __rte_hash_add_key_with_hash() tries: free slot in primary, then rte_hash_cuckoo_make_space_mw() starting from the primary, and only then the same search starting from the secondary (whose first node is the secondary bucket itself). Keeping keys in their primary bucket makes later lookups cheaper.' },
          run: function (ctx) {
            var d = ctx.data; d.hl = { 2: 'svg-highlight', 6: 'ck-full', 4: 'ck-full', 0: 'ck-full' };
            d.arrows = [{ b: 2, s: 0, to: 6, cls: 'c5 dashed', bend: 0 }, { b: 2, s: 1, to: 4, cls: 'c5 dashed', bend: 8 },
              { b: 2, s: 2, to: 6, cls: 'c5 dashed', bend: 16 }, { b: 2, s: 3, to: 0, cls: 'c5 dashed', bend: 24 }];
            d.mark = { P: 1, Q: 1, R: 1, S: 1 };
            d.info = [['BFS level 1 (queue): 6, 4, 6, 0'], ['all four buckets are full'], ['enqueue their entries\' alternatives']];
            draw(d);
          } },
        { caption: 'Level 2: the entries of bucket 6 point to 2, 0, 2, 4 (all full). The first entry of bucket 4, T, points to bucket 7, which has free slots. Path found: Q (2→4), T (4→7).',
          predict: { question: 'The path is bucket 2 → 4 → 7. How many existing entries must move?', options: ['1', '2', '3'], answer: 1,
            explain: 'T moves from 4 to 7 first (into the free slot), then Q from 2 to 4 (into T\'s old slot), then Z takes Q\'s slot. Moves happen from the end of the path backwards, so every key is always findable in one of its two buckets.' },
          run: function (ctx) {
            var d = ctx.data; d.hl = { 2: 'svg-highlight', 4: 'svg-highlight', 7: 'ck-free' };
            d.arrows = [{ b: 2, s: 1, to: 4, cls: 'c3', bend: 0 }, { b: 4, s: 0, to: 7, cls: 'c3', bend: 16 }];
            d.mark = { Q: 1, T: 1 };
            d.info = [['path: Q 2→4, T 4→7'], ['bucket 7 has a free slot'], ['moves are applied end-first']];
            draw(d);
          } },
        { caption: 'Move 1: T goes from bucket 4 to its alternative, bucket 7. Its key-store index (14) does not change: only the 6-byte (signature, index) pair is copied.',
          run: function (ctx, cur) {
            var d = ctx.data; d.t[7][1] = d.t[4][0]; d.t[7][1] = ['T', 4]; d.t[4][0] = null;
            d.arrows = []; d.mark = { T: 1 }; d.storeHl = { T: 1 }; d.hl = { 4: 'svg-highlight', 7: 'svg-highlight' };
            d.info = [['T now sits in its secondary bucket'], ['(its arrow now points back to 4)'], ['key store entry 14 untouched']];
            draw(d);
            if (cur) slide(d, 'T', slotXY(4, 0), slotXY(7, 1));
          } },
        { caption: 'Move 2: Q goes from bucket 2 to its alternative, bucket 4, into the slot T just left.',
          run: function (ctx, cur) {
            var d = ctx.data; d.t[4][0] = ['Q', 2]; d.t[2][1] = null;
            d.mark = { Q: 1 }; d.storeHl = { Q: 1 }; d.hl = { 2: 'svg-highlight', 4: 'svg-highlight' };
            d.info = [['Q now lives in bucket 4'], ['slot 1 of bucket 2 is free'], ['key store entry 8 untouched']];
            draw(d);
            if (cur) slide(d, 'Q', slotXY(2, 1), slotXY(4, 0));
          } },
        { caption: 'Z is written: its key (and data pointer) into a free key-store entry (25), then the (signature 0x91A7, index 25) pair into bucket 2. Two entries moved; no key was copied.',
          run: function (ctx, cur) {
            var d = ctx.data; d.t[2][1] = ['Z', 5]; d.store.push('Z');
            d.mark = { Z: 1 }; d.storeHl = { Z: 1 }; d.hl = { 2: 'svg-highlight' };
            d.info = [['rte_hash_add_key() returns 24'], ['(position = key-store index - 1;'], [' slot 0 is a dummy entry)']];
            draw(d);
            if (cur) slide(d, 'Z', { x: 330, y: 4 }, slotXY(2, 1));
          } },
        { caption: 'Lookup of Z later: read bucket 2 (one cache line), compare the 16-bit signature against all slots at once (SIMD), fetch key-store entry 25 only for the matching slot, compare the full key. Bucket 5 is read only if bucket 2 has no match.',
          run: function (ctx) {
            var d = ctx.data; d.hl = { 2: 'svg-highlight' }; d.mark = { Z: 1 }; d.storeHl = { Z: 1 };
            d.info = [['1. sig 0x91A7 vs bucket 2: slot 1', 'mono'], ['2. key store[25] == Z ? yes', 'mono'], ['3. return position 24', 'mono']];
            draw(d);
          } }
      ]
    });
  }

  /* ===================================================================
   * 2. Load-factor simulator: the real 26.11 insert algorithm in JS
   * =================================================================== */
  function initLoad() {
    var root = document.getElementById('w-load');
    if (!root) return;
    var svg = root.querySelector('svg');
    var NB = 128, BE = 8, MASK = NB - 1, ENTRIES = 1024, QMAX = 1000, MAXOFFER = 1100;
    var range = root.querySelector('#lf-n'), out = root.querySelector('#lf-nout');
    var chkExt = root.querySelector('#lf-ext'), bSeed = root.querySelector('#lf-seed'), bFail = root.querySelector('#lf-fail');
    var st = {
      stored: root.querySelector('#lf-stored'), load: root.querySelector('#lf-load'), prim: root.querySelector('#lf-prim'),
      sec: root.querySelector('#lf-sec'), first: root.querySelector('#lf-first'), fails: root.querySelector('#lf-fails'),
      ext: root.querySelector('#lf-extb'), moves: root.querySelector('#lf-moves')
    };
    var seed = 17;

    function simulate(n, ext, sd) {
      var rnd = prng(sd), t = [], i, extCnt = new Array(NB), res;
      for (i = 0; i < NB; i++) { t.push([-1, -1, -1, -1, -1, -1, -1, -1]); extCnt[i] = 0; }
      res = { t: t, ext: extCnt, stored: 0, fails: 0, first: -1, maxMoves: 0, curve: [], lastB: -1 };

      function bfs(start, sig, h) {
        var q = [{ b: start, prev: -1, slot: -1 }], tail = 0, head = 1;
        while (tail < head && head < QMAX - BE) {
          var node = q[tail], bk = t[node.b];
          for (var s = 0; s < BE; s++) {
            if (bk[s] === -1) {
              /* apply moves from the leaf back to the root */
              var cur = node, slot = s, moves = 0;
              while (cur.prev !== -1) {
                var pr = q[cur.prev];
                t[cur.b][slot] = t[pr.b][cur.slot];
                slot = cur.slot; cur = pr; moves++;
              }
              t[cur.b][slot] = h;
              return { moves: moves, b: cur.b };
            }
            q[head++] = { b: (node.b ^ (bk[s] >>> 16)) & MASK, prev: tail, slot: s };
          }
          tail++;
        }
        return null;
      }

      for (i = 0; i < n; i++) {
        var h = rnd(), prim = h & MASK, sig = h >>> 16, sec = (prim ^ sig) & MASK, r = null;
        if (res.stored < ENTRIES) {
          r = bfs(prim, sig, h);          /* node 0 = primary: free slot or moves */
          if (!r) r = bfs(sec, sig, h);   /* then from the secondary */
          if (!r && ext) { extCnt[sec]++; r = { moves: 0, b: sec }; }
        }
        if (r) { res.stored++; if (r.moves > res.maxMoves) res.maxMoves = r.moves; res.lastB = r.b; }
        else { res.fails++; if (res.first < 0) res.first = i; }
        if (res.curve) {
          /* share of entries outside their primary bucket, sampled every 10 offers */
          if (i % 10 === 9) res.curve.push([i + 1, res.stored, secShare(res)]);
        }
      }
      return res;
    }
    function secShare(res) {
      var p = 0, s = 0, e = 0;
      for (var b = 0; b < NB; b++) for (var k = 0; k < BE; k++) {
        var h = res.t[b][k]; if (h === -1) continue;
        if ((h & MASK) === b) p++; else s++;
      }
      for (b = 0; b < NB; b++) e += res.ext[b];
      return { p: p, s: s, e: e };
    }

    var VB = { w: 640, h: 340 }, CW = 39, CH = 28, GX = 8, GY = 8;
    var gGrid = S.group(svg), gChart = S.group(svg);
    var slots = [], frames = [];
    for (var b = 0; b < NB; b++) {
      var cx = GX + (b % 16) * CW, cy = GY + Math.floor(b / 16) * CH;
      frames.push(S.rect(gGrid, cx, cy, CW - 3, CH - 4, 'lf-bucket', { rx: 2 }));
      var row = [];
      for (var k = 0; k < BE; k++) {
        row.push(S.rect(gGrid, cx + 2 + (k % 4) * 8.4, cy + 2 + Math.floor(k / 4) * 11, 7.4, 9.5, 'lf-slot', { rx: 1 }));
      }
      slots.push(row);
    }
    /* chart: % of stored entries in their secondary bucket vs keys offered */
    var CX0 = 50, CY0 = 252, CWd = 570, CHt = 70;
    function drawChart(full, n) {
      S.clear(gChart);
      S.line(gChart, CX0, CY0 + CHt, CX0 + CWd, CY0 + CHt, 'svg-line');
      S.line(gChart, CX0, CY0, CX0, CY0 + CHt, 'svg-line');
      S.text(gChart, CX0 - 6, CY0 + 4, '40%', 'svg-label small muted', { 'text-anchor': 'end' });
      S.text(gChart, CX0 - 6, CY0 + CHt, '0%', 'svg-label small muted', { 'text-anchor': 'end' });
      S.text(gChart, CX0 + CWd, CY0 + CHt + 14, MAXOFFER + ' keys offered', 'svg-label small muted', { 'text-anchor': 'end' });
      S.text(gChart, CX0 + 4, CY0 + CHt + 14, 'share of entries outside their primary bucket (orange) and in ext buckets (purple)', 'svg-label small muted');
      var pts = [], ptsE = [];
      full.curve.forEach(function (c) {
        var tot = c[2].p + c[2].s + c[2].e || 1;
        var x = CX0 + c[0] / MAXOFFER * CWd;
        pts.push(x.toFixed(1) + ',' + (CY0 + CHt - Math.min(c[2].s / tot, 0.4) / 0.4 * CHt).toFixed(1));
        ptsE.push(x.toFixed(1) + ',' + (CY0 + CHt - Math.min(c[2].e / tot, 0.4) / 0.4 * CHt).toFixed(1));
      });
      S.el('polyline', { points: pts.join(' '), 'class': 'lf-curve' }, gChart);
      if (chkExt.checked) S.el('polyline', { points: ptsE.join(' '), 'class': 'lf-curve-ext' }, gChart);
      if (full.first >= 0) {
        var fx = CX0 + full.first / MAXOFFER * CWd;
        S.line(gChart, fx, CY0, fx, CY0 + CHt, 'lf-failline');
        S.text(gChart, fx - 4, CY0 + 10, 'first -ENOSPC', 'svg-label small', { 'text-anchor': 'end', fill: 'var(--c4)' });
      }
      var kx = CX0 + ENTRIES / MAXOFFER * CWd;
      S.line(gChart, kx, CY0, kx, CY0 + CHt, 'lf-capline');
      S.text(gChart, kx - 4, CY0 + CHt - 6, '1024 key slots', 'svg-label small muted', { 'text-anchor': 'end' });
      var nx = CX0 + n / MAXOFFER * CWd;
      S.line(gChart, nx, CY0 - 4, nx, CY0 + CHt + 4, 'lf-cursor');
    }

    var full = null;
    function refresh() {
      var n = +range.value, ext = chkExt.checked;
      out.textContent = n;
      if (!full || full.seed !== seed || full.extf !== ext) { full = simulate(MAXOFFER, ext, seed); full.seed = seed; full.extf = ext; }
      var r = simulate(n, ext, seed);
      var sh = secShare(r);
      for (var b2 = 0; b2 < NB; b2++) {
        for (var k2 = 0; k2 < BE; k2++) {
          var h = r.t[b2][k2];
          slots[b2][k2].setAttribute('class', 'lf-slot' + (h === -1 ? '' : ((h & MASK) === b2 ? ' p' : ' s')));
        }
        frames[b2].setAttribute('class', 'lf-bucket' + (r.ext[b2] ? ' ext' : '') + (b2 === r.lastB && n > 0 ? ' last' : ''));
      }
      var tot = sh.p + sh.s + sh.e;
      st.stored.textContent = r.stored;
      st.load.textContent = (100 * r.stored / ENTRIES).toFixed(1);
      st.prim.textContent = tot ? (100 * sh.p / tot).toFixed(1) : '-';
      st.sec.textContent = tot ? (100 * sh.s / tot).toFixed(1) : '-';
      st.first.textContent = full.first >= 0 ? (full.first + 1) + ' (' + (100 * full.first / ENTRIES).toFixed(1) + '%)' : 'none';
      st.fails.textContent = r.fails;
      var eb = 0; for (var i = 0; i < NB; i++) eb += Math.ceil(r.ext[i] / BE);
      st.ext.textContent = ext ? eb + ' (' + sh.e + ' keys)' : 'off';
      st.moves.textContent = r.maxMoves;
      drawChart(full, n);
    }
    range.addEventListener('input', refresh);
    chkExt.addEventListener('change', refresh);
    bSeed.addEventListener('click', function () { seed = (seed * 1103515245 + 12345) >>> 0; full = null; refresh(); });
    bFail.addEventListener('click', function () {
      if (!full) refresh();
      range.value = full.first >= 0 ? full.first + 1 : MAXOFFER; refresh();
    });
    refresh();
  }

  /* ===================================================================
   * 3. Bulk lookup timeline: one key at a time vs a pipelined burst
   * =================================================================== */
  function initBulk() {
    var root = document.getElementById('w-bulk');
    if (!root) return;
    var svg = root.querySelector('svg');
    var rL = root.querySelector('#bk-lat'), oL = root.querySelector('#bk-latout');
    var rB = root.querySelector('#bk-n'), oB = root.querySelector('#bk-nout');
    var sSingle = root.querySelector('#bk-single'), sBulk = root.querySelector('#bk-bulk'), sGain = root.querySelector('#bk-gain');
    var H = 20, C = 8, K = 10;   /* cycles: hash, signature compare, key compare */
    var gA = S.group(svg), gB = S.group(svg), gHead = S.group(svg);
    var model = null;

    function schedule(n, L) {
      var segs = { single: [], bulk: [] }, t = 0, i;
      for (i = 0; i < n; i++) {           /* one key at a time */
        segs.single.push({ k: i, a: t, b: t + H, c: 'h' }); t += H;
        segs.single.push({ k: i, a: t, b: t + L, c: 'w' }); t += L;
        segs.single.push({ k: i, a: t, b: t + C, c: 's' }); t += C;
        segs.single.push({ k: i, a: t, b: t + L, c: 'w' }); t += L;
        segs.single.push({ k: i, a: t, b: t + K, c: 'k' }); t += K;
      }
      var tSingle = t; t = 0;
      var bReady = [], kReady = [];
      for (i = 0; i < n; i++) {           /* stage 1: hash + prefetch bucket */
        segs.bulk.push({ k: i, a: t, b: t + H, c: 'h' }); t += H;
        bReady[i] = t + L; segs.bulk.push({ k: i, a: t, b: t + L, c: 'm' });
      }
      for (i = 0; i < n; i++) {           /* stage 2: compare signatures + prefetch key */
        if (bReady[i] > t) { segs.bulk.push({ k: i, a: t, b: bReady[i], c: 'w' }); t = bReady[i]; }
        segs.bulk.push({ k: i, a: t, b: t + C, c: 's' }); t += C;
        kReady[i] = t + L; segs.bulk.push({ k: i, a: t, b: t + L, c: 'm' });
      }
      for (i = 0; i < n; i++) {           /* stage 3: compare full keys */
        if (kReady[i] > t) { segs.bulk.push({ k: i, a: t, b: kReady[i], c: 'w' }); t = kReady[i]; }
        segs.bulk.push({ k: i, a: t, b: t + K, c: 'k' }); t += K;
      }
      return { segs: segs, tSingle: tSingle, tBulk: t, n: n };
    }

    var X0 = 92, XW = 530, RH = 14, YA = 34, YB;
    function layout() {
      var n = +rB.value, L = +rL.value;
      oL.textContent = L + ' cycles'; oB.textContent = n;
      model = schedule(n, L);
      YB = YA + n * RH + 36;
      svg.setAttribute('viewBox', '0 0 640 ' + (YB + n * RH + 30));
      var scale = XW / model.tSingle;
      [gA, gB, gHead].forEach(S.clear);
      function lane(g, y0, segs, title, total) {
        S.text(g, 4, y0 - 10, title, 'svg-label small bold');
        S.text(g, 636, y0 - 10, total + ' cycles for ' + n + ' key' + (n > 1 ? 's' : ''), 'svg-label small mono', { 'text-anchor': 'end' });
        for (var i = 0; i < n; i++) S.text(g, X0 - 8, y0 + i * RH + RH / 2, 'key ' + i, 'svg-label small mono', { 'text-anchor': 'end', 'dominant-baseline': 'middle' });
        g.segs = segs.map(function (s) {
          var y = y0 + s.k * RH + (s.c === 'm' ? RH * 0.62 : 1), h = s.c === 'm' ? RH * 0.24 : RH - 2;
          var r = S.rect(g, X0 + s.a * scale, y, Math.max((s.b - s.a) * scale, 0.8), h, 'bk-' + s.c, { rx: 1.5 });
          r._a = X0 + s.a * scale;
          return r;
        });
      }
      lane(gA, YA, model.segs.single, 'rte_hash_lookup(), one key at a time', model.tSingle);
      lane(gB, YB, model.segs.bulk, 'rte_hash_lookup_bulk(): 3 stages over the whole burst', model.tBulk);
      gHead.line = S.line(gHead, X0, YA - 4, X0, YB + n * RH + 4, 'bk-head');
      sSingle.textContent = (model.tSingle / n).toFixed(0);
      sBulk.textContent = (model.tBulk / n).toFixed(0);
      sGain.textContent = (model.tSingle / model.tBulk).toFixed(1) + 'x';
      reveal(1e9);
    }
    function reveal(x) {
      [gA, gB].forEach(function (g) { g.segs.forEach(function (r) { r.style.opacity = r._a <= x ? 1 : 0.07; }); });
      if (gHead.line) { gHead.line.setAttribute('x1', Math.min(x, X0 + XW)); gHead.line.setAttribute('x2', Math.min(x, X0 + XW)); }
    }
    var pos = 0;
    var anim = new CJ.Animator({
      root: root, autoplay: 'visible',
      onReset: function () { pos = 0; if (model) reveal(X0); },
      onFrame: function (dt) {
        if (!model) return;
        pos += dt * 160;
        if (pos > XW + 120) pos = 0;
        reveal(X0 + pos);
      }
    });
    rL.addEventListener('input', function () { layout(); pos = 0; });
    rB.addEventListener('input', function () { layout(); pos = 0; });
    layout();
    if (!anim.running) reveal(1e9);
  }

  /* ===================================================================
   * 4. Bloom filter grid: k hash arrows per key, false positives
   * =================================================================== */
  function initBloom() {
    var root = document.getElementById('w-bloom');
    if (!root) return;
    var svg = root.querySelector('svg');
    var rM = root.querySelector('#bf-m'), oM = root.querySelector('#bf-mout');
    var rK = root.querySelector('#bf-k'), oK = root.querySelector('#bf-kout');
    var inp = root.querySelector('#bf-key'), msg = root.querySelector('#bf-msg');
    var st = { n: root.querySelector('#bf-n'), set: root.querySelector('#bf-set'), th: root.querySelector('#bf-th'), me: root.querySelector('#bf-me') };
    var SAMPLE = ['10.17.0.1:1024', '10.17.0.2:1025', '10.17.0.3:1026', '10.17.0.4:1027', '10.17.0.5:1028', '10.17.0.6:1029', '10.17.0.7:1030', '10.17.0.8:1031'];
    var keys = SAMPLE.slice(), query = null, queryRes = null;

    function fnv(s) { var h = 0x811c9dc5; for (var i = 0; i < s.length; i++) { h ^= s.charCodeAt(i); h = Math.imul(h, 0x01000193); } return h >>> 0; }
    function mix(h) { h ^= h >>> 16; h = Math.imul(h, 0x85ebca6b); h ^= h >>> 13; h = Math.imul(h, 0xc2b2ae35); h ^= h >>> 16; return h >>> 0; }
    /* double hashing, as member's vBF does with its two seeds */
    function positions(s, m, k) {
      var h1 = fnv(s), h2 = mix(h1 ^ 0x9e3779b9) | 1, out = [];
      for (var i = 0; i < k; i++) out.push(((h1 + Math.imul(i, h2)) >>> 0) % m);
      return out;
    }
    function bits() {
      var m = +rM.value, k = +rK.value, b = new Array(m).fill(0);
      keys.forEach(function (s) { positions(s, m, k).forEach(function (p) { b[p] = 1; }); });
      return b;
    }
    function test(s) {
      var m = +rM.value, k = +rK.value, b = bits();
      return positions(s, m, k).every(function (p) { return b[p]; });
    }

    var COLS = 16, CW = 37, CH = 30, X0 = 24, Y0 = 70;
    function draw() {
      var m = +rM.value, k = +rK.value, rows = Math.ceil(m / COLS), b = bits();
      oM.textContent = m + ' bits'; oK.textContent = k;
      svg.setAttribute('viewBox', '0 0 640 ' + (Y0 + rows * CH + 16));
      S.clear(svg);
      var hit = {};
      var label = query != null ? query : (keys.length ? keys[keys.length - 1] : null);
      var isQuery = query != null;
      if (label != null) positions(label, m, k).forEach(function (p) { hit[p] = 1; });
      for (var i = 0; i < m; i++) {
        var x = X0 + (i % COLS) * CW, y = Y0 + Math.floor(i / COLS) * CH;
        S.rect(svg, x, y, CW - 4, CH - 6, 'bf-bit' + (b[i] ? ' on' : '') + (hit[i] ? (isQuery ? ' q' : ' last') : ''), { rx: 3 });
        S.text(svg, x + (CW - 4) / 2, y + (CH - 6) / 2 + 1, b[i] ? '1' : '0', 'svg-label small center mono');
      }
      if (label != null) {
        var lx = 320;
        S.text(svg, lx, 16, (isQuery ? 'query: ' : 'added: ') + label, 'svg-label small center bold');
        Object.keys(hit).forEach(function (p) {
          p = +p;
          var x = X0 + (p % COLS) * CW + (CW - 4) / 2, y = Y0 + Math.floor(p / COLS) * CH - 2;
          S.arrow(svg, lx, 24, x, y, isQuery ? (queryRes === 'fp' ? 'c4' : queryRes === 'yes' ? 'c2' : 'c7') : 'c3');
        });
      }
      st.n.textContent = keys.length;
      var ones = b.reduce(function (a, v) { return a + v; }, 0);
      st.set.textContent = ones + ' / ' + m;
      var th = Math.pow(1 - Math.exp(-k * keys.length / m), k);
      st.th.textContent = (100 * th).toFixed(1) + '%';
      var fpc = 0, T = 2000;
      for (var j = 0; j < T; j++) if (test('probe-' + j)) fpc++;
      st.me.textContent = (100 * fpc / T).toFixed(1) + '%';
    }
    function add(s) {
      s = (s || '').trim(); if (!s) return;
      if (keys.indexOf(s) < 0) keys.push(s);
      query = null; msg.textContent = 'Added "' + s + '": its ' + rK.value + ' bits are now 1.';
      draw();
    }
    function ask(s) {
      s = (s || '').trim(); if (!s) return;
      query = s;
      var yes = test(s), member = keys.indexOf(s) >= 0;
      queryRes = yes ? (member ? 'yes' : 'fp') : 'no';
      msg.innerHTML = !yes ? '"' + s + '": at least one bit is 0, so it is <strong>definitely not</strong> in the set.' :
        member ? '"' + s + '": all bits are 1 and it really is in the set.' :
        '"' + s + '": all ' + rK.value + ' bits are 1 but it was <strong>never added</strong>: a <span class="bf-fp">false positive</span>.';
      draw();
    }
    root.querySelector('#bf-add').addEventListener('click', function () { add(inp.value); });
    root.querySelector('#bf-query').addEventListener('click', function () { ask(inp.value); });
    root.querySelector('#bf-sample').addEventListener('click', function () { SAMPLE.forEach(function (s) { if (keys.indexOf(s) < 0) keys.push(s); }); query = null; msg.textContent = 'Added 8 sample flow keys.'; draw(); });
    root.querySelector('#bf-find').addEventListener('click', function () {
      if (!keys.length) { msg.textContent = 'Add some keys first.'; return; }
      for (var j = 0; j < 20000; j++) {
        var c = '10.17.9.' + (j % 250) + ':' + (2000 + j);
        if (keys.indexOf(c) < 0 && test(c)) { inp.value = c; ask(c); return; }
      }
      msg.textContent = 'No false positive among 20,000 candidates: the filter is sparse enough. Add keys or shrink m.';
    });
    root.querySelector('#bf-clear').addEventListener('click', function () { keys = []; query = null; msg.textContent = 'Empty filter.'; draw(); });
    inp.addEventListener('keydown', function (e) { if (e.key === 'Enter') { e.preventDefault(); ask(inp.value); } });
    rM.addEventListener('input', function () { query = null; draw(); });
    rK.addEventListener('input', function () { query = null; draw(); });
    draw();
  }

  CJ.ready(function () {
    initCuckoo();
    initLoad();
    initBulk();
    initBloom();
  });
})();
