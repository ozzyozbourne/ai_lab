/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 26 widgets: async order-ticket model, session vs op byte coverage,
 * transform chain builder, measured throughput chart, ESP growth stepper.
 * Needs ../../assets/course.js (CourseJS) and window.CH26_PERF / CH26_BYTES
 * (real data injected by build_page.py from code/expected_output.txt).
 */
CourseJS.ready(function () {
  'use strict';
  var S = CourseJS.svg;
  var $ = function (id) { return document.getElementById(id); };
  var BYTES = window.CH26_BYTES || {};
  function hexBytes(h) { var a = []; for (var i = 0; i + 1 < h.length; i += 2) a.push(parseInt(h.substr(i, 2), 16)); return a; }
  function hx(b) { return (b < 16 ? '0' : '') + b.toString(16); }
  function esc(s) { return String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;'); }
  /* Narrow screens get a different, taller layout instead of a clipped,
   * horizontally scrolled SVG. isNarrow() looks at the widget's width. */
  function isNarrow(root) { return root.clientWidth > 0 && root.clientWidth < 560; }
  function onLayoutChange(root, fn) {
    var last = isNarrow(root), t = null;
    window.addEventListener('resize', function () {
      clearTimeout(t);
      t = setTimeout(function () { var n = isNarrow(root); if (n !== last) { last = n; fn(n); } }, 150);
    });
  }
  function setView(svg, narrow, wide, small) {
    svg.setAttribute('viewBox', narrow ? small : wide);
    svg.classList.toggle('compact', narrow);
  }

  /* ================================================================
   * 1. Order tickets: enqueue / device / dequeue
   * ================================================================ */
  (function () {
    var root = $('w-async');
    if (!root) return;
    var svg = root.querySelector('svg');
    var gStatic = S.group(svg), gSlots = S.group(svg), gFly = S.group(svg);
    var st;   // state

    function cfg() {
      return {
        burst: +$('as-burst').value, desc: +$('as-desc').value, rate: +$('as-rate').value,
        sw: $('as-sw').checked, nodeq: $('as-nodeq').checked
      };
    }
    CourseJS.bindRange('#as-burst', '#as-burst-o');
    CourseJS.bindRange('#as-desc', '#as-desc-o', null, function () { if (anim) anim.reset(); });
    CourseJS.bindRange('#as-rate', '#as-rate-o', function (v) { return v + '/s'; });
    $('as-sw').addEventListener('change', function () { anim.reset(); });

    var lcoreBox, devBox, devLbl, devBar, enqPtr, deqPtr, holdTxt, slotEls = [], slotX0 = 130, slotY = 92, slotW;

    /* Wide: lcore | ring | device in one row. Narrow (phones): the device
     * sits under the ring and the legend is stacked, so nothing is clipped. */
    function build() {
      S.clear(gStatic); S.clear(gSlots); S.clear(gFly);
      var c = cfg(), nar = isNarrow(root);
      setView(svg, nar, '0 0 640 230', '0 0 360 345');
      slotX0 = nar ? 108 : 130;
      lcoreBox = S.box(gStatic, 8, 70, 90, 60, 'lcore', 'c1');
      holdTxt = S.text(gStatic, 53, 148, 'holds 0', 'svg-label small center');
      S.text(gStatic, 53, 162, '(refused ops)', 'svg-label small center muted');
      var n = c.desc;
      slotW = Math.min(30, Math.floor((nar ? 244 : 360) / n));
      slotEls = [];
      S.text(gStatic, slotX0, 64, 'queue pair: ' + n + ' descriptors, usable ' + (n - 1), 'svg-label small');
      for (var i = 0; i < n; i++) {
        slotEls.push(S.rect(gSlots, slotX0 + i * slotW, slotY, slotW - 2, 30, 'svg-slot svg-fade', { rx: 3 }));
      }
      var dx = nar ? 240 : 530, dy = nar ? 176 : 60, dcx = dx + 51;
      devBox = S.rect(gStatic, dx, dy, 102, 64, 'svg-box c4');
      devLbl = S.text(gStatic, dcx, dy + 20, 'crypto device', 'svg-label small center bold');
      S.rect(gStatic, dx + 12, dy + 36, 78, 10, 'svg-slot', { rx: 2 });
      devBar = S.rect(gStatic, dx + 12, dy + 36, 0, 10, 'svg-fill-c4', { rx: 2 });
      S.text(gStatic, dcx, dy + 58, c.sw ? 'works in enqueue' : 'works later', 'svg-label small center muted');
      S.arrow(gStatic, 98, 92, slotX0 - 4, 100, 'c3');
      if (nar) S.text(gStatic, 53, 62, 'enq ->', 'svg-label small center');
      else S.text(gStatic, 112, 84, 'enq', 'svg-label small center');
      var endX = slotX0 + n * slotW;
      if (nar) {
        S.path(gStatic, 'M' + (endX - slotW / 2) + ',160 L' + dcx + ',' + (dy - 4), 'svg-line dashed');
        S.path(gStatic, 'M' + dx + ',' + (dy + 40) + ' C150,' + (dy + 60) + ' 60,215 53,166', 'svg-arrow c2 dashed');
        S.text(gStatic, 180, 268, 'dequeue_burst(): finished ops, in order', 'svg-label small center muted');
      } else {
        S.path(gStatic, 'M' + (endX + 4) + ',107 L526,95', 'svg-line dashed');
        S.path(gStatic, 'M581,124 C581,200 60,205 53,166', 'svg-arrow c2 dashed');
        S.text(gStatic, 330, 196, 'dequeue_burst(): finished ops, in order', 'svg-label small center muted');
      }
      enqPtr = S.text(gStatic, 0, 140, 'enq', 'svg-label small center bold');
      deqPtr = S.text(gStatic, 0, 154, 'deq', 'svg-label small center');
      var L = nar ? [[20, 290], [20, 310], [20, 330]] : [[128, 211], [188, 211], [368, 211]];
      S.rect(gStatic, L[0][0], L[0][1], 10, 10, 'svg-slot', { rx: 2 });
      S.text(gStatic, L[0][0] + 12, L[0][1] + 9, 'empty', 'svg-label small');
      S.rect(gStatic, L[1][0], L[1][1], 10, 10, 'svg-fill-c3', { rx: 2 });
      S.text(gStatic, L[1][0] + 12, L[1][1] + 9, 'queued (waiting for device)', 'svg-label small');
      S.rect(gStatic, L[2][0], L[2][1], 10, 10, 'svg-fill-c2', { rx: 2 });
      S.text(gStatic, L[2][0] + 12, L[2][1] + 9, 'done (waiting for dequeue)', 'svg-label small');
    }
    onLayoutChange(root, function () { if (anim) anim.reset(); });

    function slotState(i) { return st.ring[i]; }
    function paint() {
      var n = st.n;
      for (var i = 0; i < n; i++) {
        var s = slotState(i);
        slotEls[i].setAttribute('class', 'svg-slot svg-fade' + (s === 1 ? ' svg-fill-c3' : s === 2 ? ' svg-fill-c2' : ''));
      }
      var ex = slotX0 + (st.tail % n) * slotW + slotW / 2, dx = slotX0 + (st.head % n) * slotW + slotW / 2;
      enqPtr.setAttribute('x', ex); deqPtr.setAttribute('x', dx);
      $('as-off').textContent = st.offered;
      $('as-acc').textContent = st.accepted;
      $('as-ref').textContent = st.refused;
      $('as-inf').textContent = st.inflight;
      $('as-cap').textContent = '/ ' + (n - 1);
      $('as-deq').textContent = st.dequeued;
      holdTxt.textContent = 'holds ' + st.holding;
      devBar.setAttribute('width', st.sw ? 0 : Math.min(78, 78 * st.acc));
    }

    function log(msg) {
      st.lines.unshift(msg);
      st.lines = st.lines.slice(0, 3);
      $('as-log').innerHTML = st.lines.map(function (l, i) { return i ? '<span class="muted">' + l + '</span>' : l; }).join('<br>');
    }

    function fly(toSlot, ok) {
      var p = S.packet(gFly, 98, 100, 14, 10, ok ? 'c1' : 'c4');
      var tx = ok ? slotX0 + toSlot * slotW + slotW / 2 : 110, ty = ok ? slotY + 15 : 120;
      CourseJS.tween({ from: { x: 98, y: 100 }, to: { x: tx, y: ty }, duration: 350,
        onUpdate: function (v) { S.moveTo(p, v.x, v.y); },
        onDone: function () { if (p.parentNode) p.parentNode.removeChild(p); } });
    }

    function appTick() {
      var c = cfg(), n = st.n, d = 0;
      // 1. dequeue finished ops from the head, in order
      if (!c.nodeq) {
        while (st.inflight > 0 && st.ring[st.head % n] === 2 && d < 32) {
          st.ring[st.head % n] = 0; st.head++; st.inflight--; d++;
        }
        st.dequeued += d;
      }
      // 2. offer a burst: refused ops from last time first, then new ones
      var offer = c.burst;
      var room = (n - 1) - st.inflight;
      var acc = Math.max(0, Math.min(offer, room));
      for (var i = 0; i < acc; i++) {
        var slot = st.tail % n;
        st.ring[slot] = c.sw ? 2 : 1;   // SW PMD: done during enqueue
        st.tail++; st.inflight++;
        if (i < 12) fly(slot, true);
      }
      var ref = offer - acc;
      if (ref > 0) fly(0, false);
      st.offered += offer; st.accepted += acc; st.refused += ref;
      st.holding = ref;
      log((c.nodeq ? 'no dequeue' : 'dequeue_burst() -> ' + d) + '; enqueue_burst(' + offer + ') -> <b>' + acc + '</b>' +
          (ref ? ' <span class="bad">(' + ref + ' refused: still in your array, retry)</span>' : ' <span class="good">(all accepted)</span>'));
      paint();
    }

    var anim = new CourseJS.Animator({
      root: root, autoplay: 'visible',
      onReset: function () {
        var c = cfg();
        st = { n: c.desc, ring: [], head: 0, tail: 0, inflight: 0, offered: 0, accepted: 0, refused: 0,
               dequeued: 0, holding: 0, t: 0, acc: 0, lines: [], sw: c.sw };
        for (var i = 0; i < c.desc; i++) st.ring.push(0);
        build(); paint();
        $('as-log').textContent = 'Each app tick: dequeue what is done, then offer one burst.';
      },
      onFrame: function (dt) {
        var c = cfg();
        st.sw = c.sw;
        // device: process queued ops in ring order at c.rate ops/s
        if (!c.sw) {
          var n = st.n, first = -1;
          for (var k = 0; k < st.inflight; k++) {
            var idx = (st.head + k) % n;
            if (st.ring[idx] === 1) { first = idx; break; }
          }
          if (first >= 0) {
            st.acc += dt * c.rate;
            while (st.acc >= 1 && first >= 0) {
              st.ring[first] = 2; st.acc -= 1; first = -1;
              for (var j = 0; j < st.inflight; j++) {
                var id2 = (st.head + j) % n;
                if (st.ring[id2] === 1) { first = id2; break; }
              }
            }
            if (first < 0) st.acc = 0;
          } else st.acc = 0;
        }
        st.t += dt;
        if (st.t >= 0.9) { st.t = 0; appTick(); } else paint();
      }
    });
  })();

  /* ================================================================
   * 2. Session vs op: byte coverage on the real aes_cbc_hmac mbuf
   * ================================================================ */
  (function () {
    var root = $('w-sess');
    if (!root) return;
    var svg = root.querySelector('svg');
    var ct = hexBytes(BYTES.cbc_ct || ''), mac = hexBytes(BYTES.cbc_mac || ''), pt = BYTES.cbc_pt || '';
    var LEN = 84, selOp = 0, cells = [], over = [], opCards = [];
    var ivs = ['IVIVIVIVIVIVIVIV', 'per-packet IV #1', 'per-packet IV #2'];

    /* Wide: session card and three op cards in one row, 2 rows of 42 bytes.
     * Narrow (phones): op cards under the session card, 4 rows of 21 bytes. */
    function build() {
      var nar = isNarrow(root);
      S.clear(svg);
      setView(svg, nar, '0 0 640 300', '0 0 360 500');
      var PER = nar ? 21 : 42, CW = nar ? 16 : 14, X0 = nar ? 10 : 26;
      var ROWS = LEN / PER, Y = [], y0 = nar ? 272 : 150, dy = nar ? 48 : 72;
      for (var r0 = 0; r0 < ROWS; r0++) Y.push(y0 + r0 * dy);
      cells = []; over = []; opCards = [];

      // session card
      var sess = S.group(svg), sw = nar ? 344 : 240;
      S.rect(sess, 8, 8, sw, 96, 'svg-box c5');
      S.text(sess, 8 + sw / 2, 24, 'session (one per SA / flow)', 'svg-label small center bold');
      ['CIPHER AES-128-CBC encrypt', '-> AUTH HMAC-SHA1 generate, 20 B', 'AES key schedule: 11 round keys',
       'HMAC ipad/opad state precomputed'].forEach(function (t, i) { S.text(sess, 18, 44 + i * 15, t, 'svg-label small'); });
      for (var k = 0; k < 3; k++) {
        var x = nar ? 8 + k * 120 : 290 + k * 116, oy = nar ? 136 : 8, ow = nar ? 104 : 104;
        if (nar) S.path(svg, 'M' + (x + ow / 2) + ',' + oy + ' L180,108', 'svg-arrow c5 dashed');
        else S.path(svg, 'M' + (x + 52) + ',104 Q' + ((x + 52 + 200) / 2) + ',124 200,104', 'svg-arrow c5 dashed');
        var g = S.group(svg, 'svg-hot');
        g.rect = S.rect(g, x, oy, ow, 96, 'svg-box c3');
        S.text(g, x + ow / 2, oy + 16, 'op ' + k, 'svg-label small center bold');
        S.text(g, x + 8, oy + 34, 'session -> same', 'svg-label small');
        S.text(g, x + 8, oy + 49, 'IV: its own (#' + k + ')', 'svg-label small');
        S.text(g, x + 8, oy + 64, 'm_src: mbuf ' + k, 'svg-label small');
        S.text(g, x + 8, oy + 79, 'ranges: sliders', 'svg-label small muted');
        g.setAttribute('tabindex', '0');
        g.setAttribute('role', 'button');
        (function (kk) {
          g.addEventListener('click', function () { selOp = kk; draw(); });
          g.addEventListener('keydown', function (e) { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); selOp = kk; draw(); } });
        })(k);
        opCards.push(g);
      }
      S.text(svg, 8, y0 - 24, 'mbuf bytes of the selected op (' + ROWS + ' rows of ' + PER + ')', 'svg-label small bold');
      for (var r = 0; r < ROWS; r++) {
        for (var i = 0; i < PER; i++) {
          var idx = r * PER + i;
          var c = S.rect(svg, X0 + i * CW, Y[r], CW - 1, 22, 'cell cov-none', { rx: 1, 'data-i': idx });
          var o = S.rect(svg, X0 + i * CW, Y[r] + 14, CW - 1, 8, 'cov-a', { rx: 0, 'pointer-events': 'none' });
          cells.push(c); over.push(o);
          if (i % (nar ? 7 : 8) === 0) S.text(svg, X0 + i * CW + 2, Y[r] - 4, String(idx), 'svg-label small muted');
        }
      }
      // legend: one row (wide) or two rows (narrow)
      var ly = nar ? 466 : 268;
      var LG = nar ? [[10, ly], [170, ly], [10, ly + 20], [170, ly + 20]] : [[26, ly], [130, ly], [250, ly], [360, ly]];
      S.rect(svg, LG[0][0], LG[0][1], 12, 12, 'cov-c', { rx: 2 }); S.text(svg, LG[0][0] + 16, LG[0][1] + 10, 'cipher.data', 'svg-label small');
      S.rect(svg, LG[1][0], LG[1][1] + 6, 12, 6, 'cov-a', { rx: 0 }); S.text(svg, LG[1][0] + 16, LG[1][1] + 10, 'auth.data (bar)', 'svg-label small');
      S.rect(svg, LG[2][0], LG[2][1], 12, 12, 'cov-d', { rx: 2 }); S.text(svg, LG[2][0] + 16, LG[2][1] + 10, 'digest (20 B)', 'svg-label small');
      S.rect(svg, LG[3][0], LG[3][1], 12, 12, 'cov-none cell', { rx: 2 }); S.text(svg, LG[3][0] + 16, LG[3][1] + 10, 'untouched', 'svg-label small');
    }
    build();
    onLayoutChange(root, function () { build(); draw(); });

    var ids = ['ss-co', 'ss-cl', 'ss-ao', 'ss-al', 'ss-do'];
    ids.forEach(function (id) { CourseJS.bindRange('#' + id, '#' + id + '-o', null, draw); });
    $('ss-reset').addEventListener('click', function () {
      var v = [0, 64, 0, 64, 64];
      ids.forEach(function (id, i) { $(id).value = v[i]; $(id + '-o').textContent = v[i]; });
      draw();
    });

    function val(id) { return +$(id).value; }
    function inR(i, o, l) { return i >= o && i < o + l; }

    function byteInfo(i) {
      var co = val('ss-co'), cl = val('ss-cl'), ao = val('ss-ao'), al = val('ss-al'), dof = val('ss-do');
      var s = 'byte ' + i + ': ';
      if (i < 64) s += "plaintext '" + esc(pt.charAt(i)) + "' 0x" + hx(pt.charCodeAt(i) || 0);
      else s += 'digest room';
      if (selOp === 0 && ct.length) s += ' &rarr; after the real run: <b>0x' + hx(i < 64 ? ct[i] : mac[i - 64]) + '</b>';
      else if (selOp !== 0) s += ' &rarr; (different IV: different ciphertext)';
      s += ' | cipher: ' + (inR(i, co, cl) ? 'yes' : 'no') + ', auth: ' + (inR(i, ao, al) ? 'yes' : 'no') +
           ', digest: ' + (inR(i, dof, 20) ? 'yes' : 'no');
      return s;
    }
    svg.addEventListener('mouseover', function (e) {
      var i = e.target.getAttribute && e.target.getAttribute('data-i');
      if (i != null) $('ss-hex').innerHTML = byteInfo(+i);
    });
    svg.addEventListener('click', function (e) {
      var i = e.target.getAttribute && e.target.getAttribute('data-i');
      if (i != null) $('ss-hex').innerHTML = byteInfo(+i);
    });

    function draw() {
      var co = val('ss-co'), cl = val('ss-cl'), ao = val('ss-ao'), al = val('ss-al'), dof = val('ss-do');
      opCards.forEach(function (g, k) { g.rect.setAttribute('class', 'svg-box c3' + (k === selOp ? ' svg-highlight' : '')); });
      for (var i = 0; i < LEN; i++) {
        var cls = 'cell ' + (inR(i, dof, 20) ? 'cov-d' : inR(i, co, cl) ? 'cov-c' : 'cov-none');
        cells[i].setAttribute('class', cls);
        over[i].style.display = inR(i, ao, al) ? '' : 'none';
      }
      var msgs = [];
      var bad = function (m) { msgs.push('<span class="bad">&#10007;</span> ' + m); };
      var meh = function (m) { msgs.push('<span class="meh">!</span> ' + m); };
      var good = function (m) { msgs.push('<span class="good">&#10003;</span> ' + m); };
      if (co + cl > LEN) bad('cipher range ends at byte ' + (co + cl) + ', past the 84 data bytes of the mbuf: the op fails.');
      if (ao + al > LEN) bad('auth range ends past the mbuf data: the op fails.');
      if (cl % 16 !== 0) bad('AES-CBC works on whole 16-byte blocks: cipher.data.length ' + cl + ' is not a multiple of 16, so the op does not return SUCCESS.');
      if (dof + 20 > LEN) bad('the 20-byte digest would be written past the mbuf data.');
      if (cl > 0 && dof < co + cl && dof + 20 > co) bad('digest overlaps the cipher range: the MAC would overwrite ciphertext.');
      if (al > 0 && dof < ao + al && dof + 20 > ao) bad('digest lies inside the authenticated bytes: writing it changes what it covers, so the receiver cannot verify.');
      if (cl > 0 && !(ao <= co && ao + al >= co + cl)) meh('some ciphertext bytes are not covered by auth.data: an attacker can flip them without AUTH_FAILED.');
      if (al === 0 || cl === 0) meh(al === 0 ? 'auth.data.length 0: the MAC protects nothing.' : 'cipher.data.length 0: nothing is encrypted.');
      if (!msgs.length) {
        if (co === 0 && cl === 64 && ao === 0 && al === 64 && dof === 64) good('the real layout of aes_cbc_hmac.c: encrypt 64 bytes, MAC the same 64 ciphertext bytes, digest right behind them.');
        else if (ao < co) good('auth covers clear bytes in front of the ciphertext as well: that is exactly ESP, where the ESP header and IV are authenticated but not encrypted.');
        else good('valid ranges: every ciphertext byte is authenticated and the digest sits outside both ranges.');
      }
      $('ss-out').innerHTML = '<b>op ' + selOp + '</b> (session shared, IV "' + esc(ivs[selOp]) + '"): ' + msgs.join('<br>');
    }
    draw();
  })();

  /* ================================================================
   * 3. Transform chain builder
   * ================================================================ */
  (function () {
    var root = $('w-chain');
    if (!root) return;
    var svg = root.querySelector('svg');
    var chain = [];
    var NAMES = { CE: 'CIPHER encrypt', CD: 'CIPHER decrypt', AG: 'AUTH generate', AV: 'AUTH verify', EE: 'AEAD encrypt', ED: 'AEAD decrypt' };
    var COL = { C: 'c3', A: 'c5', E: 'c2' };
    var note = '';

    root.querySelectorAll('#ch-palette [data-x]').forEach(function (b) {
      b.addEventListener('click', function () {
        if (chain.length >= 2) { note = 'Cryptodev chains are at most two transforms long (cipher + auth). Clear or swap first.'; }
        else { chain.push(b.getAttribute('data-x')); note = ''; }
        render();
      });
    });
    $('ch-swap').addEventListener('click', function () { chain.reverse(); note = ''; render(); });
    $('ch-clear').addEventListener('click', function () { chain = []; note = ''; render(); });

    function flowLabels() {
      // what data flows between blocks, given the chain
      var cur = 'P', labels = ['input: ' + (chain[0] && (chain[0] === 'CD' || chain[0] === 'AV' || chain[0] === 'ED') ? 'C + tag' : 'P')];
      cur = labels[0].slice(7);
      chain.forEach(function (x) {
        if (x === 'CE') cur = cur.replace('P', 'C');
        else if (x === 'CD') cur = cur.replace('C', 'P');
        else if (x === 'AG') cur = cur.indexOf('tag') < 0 ? cur + ' + tag(' + cur + ')' : cur;
        else if (x === 'AV') cur = cur.replace(' + tag', '') + ' (tag checked)';
        else if (x === 'EE') cur = 'C + tag';
        else if (x === 'ED') cur = 'P (tag checked)';
        labels.push(cur);
      });
      return labels;
    }

    function analyse() {
      var k = chain.join(',');
      var T = {
        '': ['', 'Add transforms with the buttons. Order matters: the list order is the processing order.'],
        'CE': ['meh', 'Confidentiality only. CBC and CTR ciphertext is malleable: without a MAC an attacker can flip bits undetected.'],
        'CD': ['meh', 'Decrypt only: you cannot tell a forged packet from a real one.'],
        'AG': ['meh', 'Integrity only (like ESP with NULL encryption, or AH): everyone can read the data. lib/ipsec accepts a single AUTH transform only for AES-GMAC (RFC 4543).'],
        'AV': ['meh', 'Verify only: checks integrity of clear data.'],
        'EE': ['good', 'AEAD encrypt: one transform does both jobs (AES-GCM, AES-CCM, ChaCha20-Poly1305). This is what aes_gcm.c and ipsec_esp.c use.'],
        'ED': ['good', 'AEAD decrypt: the tag is checked and the op returns AUTH_FAILED on mismatch.'],
        'CE,AG': ['good', 'Encrypt-then-MAC: the digest covers the ciphertext. This is ESP outbound, and lib/ipsec requires exactly this order for outbound SAs. Needs FF_SYM_OPERATION_CHAINING.'],
        'AV,CD': ['good', 'Verify-then-decrypt: ESP inbound. The MAC covers the ciphertext, so it is checked first; lib/ipsec requires this order for inbound SAs. The device still runs the whole chain: crypto_openssl decrypts even when the verify fails and only sets AUTH_FAILED, so forged packets do not save decryption work.'],
        'AG,CE': ['meh', 'MAC-then-encrypt (TLS 1.0-1.2 CBC cipher suites; SSH, by contrast, uses encrypt-and-MAC). crypto_openssl accepts the chain, but lib/ipsec returns -EINVAL for an outbound SA, and this construction is the root of padding-oracle attacks such as Lucky 13.'],
        'CD,AV': ['meh', 'Decrypt-then-verify: the receiver side of MAC-then-encrypt. You spend work decrypting forged packets; lib/ipsec rejects it for inbound SAs.'],
        'CE,CE': ['bad', 'Two ciphers: no PMD chain order for that (crypto_openssl: OPENSSL_CHAIN_NOT_SUPPORTED), session creation fails.'],
        'CD,CD': ['bad', 'Two ciphers: session creation fails.'], 'CE,CD': ['bad', 'Two ciphers: session creation fails.'], 'CD,CE': ['bad', 'Two ciphers: session creation fails.'],
        'AG,AG': ['bad', 'Two auth transforms: session creation fails.'], 'AV,AV': ['bad', 'Two auth transforms: session creation fails.'],
        'AG,AV': ['bad', 'Two auth transforms: session creation fails.'], 'AV,AG': ['bad', 'Two auth transforms: session creation fails.']
      };
      if (T[k]) return T[k];
      if (k.indexOf('E') >= 0 && (k.indexOf('EE') >= 0 || k.indexOf('ED') >= 0)) {
        var aeadFirst = chain[0] === 'EE' || chain[0] === 'ED';
        return ['bad', aeadFirst ? 'An AEAD transform must be alone (next = NULL). With AEAD first, crypto_openssl looks only at the first transform and silently ignores the rest; lib/ipsec returns -EINVAL. Do not chain AEAD.' : 'An AEAD transform must be alone (next = NULL). With AEAD after another transform, crypto_openssl has no chain order for it (OPENSSL_CHAIN_NOT_SUPPORTED) and session creation fails; lib/ipsec returns -EINVAL. Do not chain AEAD.'];
      }
      return ['bad', 'Mixed directions (' + chain.map(function (x) { return NAMES[x]; }).join(' then ') + '): crypto_openssl only checks the transform types and will build it, but the result means nothing for any protocol. A real bug, not a feature.'];
    }

    function code() {
      if (!chain.length) return '/* empty chain */';
      var v = chain.map(function (x, i) { return 'x' + i; });
      var lines = ['struct rte_crypto_sym_xform ' + v.join(', ') + ';'];
      chain.forEach(function (x, i) {
        var n = v[i];
        lines.push('memset(&' + n + ', 0, sizeof(' + n + '));');
        if (x[0] === 'C') {
          lines.push(n + '.type = RTE_CRYPTO_SYM_XFORM_CIPHER;');
          lines.push(n + '.cipher.op = RTE_CRYPTO_CIPHER_OP_' + (x === 'CE' ? 'ENCRYPT' : 'DECRYPT') + ';');
          lines.push(n + '.cipher.algo = RTE_CRYPTO_CIPHER_AES_CBC;  /* + key, iv.offset, iv.length */');
        } else if (x[0] === 'A') {
          lines.push(n + '.type = RTE_CRYPTO_SYM_XFORM_AUTH;');
          lines.push(n + '.auth.op = RTE_CRYPTO_AUTH_OP_' + (x === 'AG' ? 'GENERATE' : 'VERIFY') + ';');
          lines.push(n + '.auth.algo = RTE_CRYPTO_AUTH_SHA1_HMAC;  /* + key, digest_length */');
        } else {
          lines.push(n + '.type = RTE_CRYPTO_SYM_XFORM_AEAD;');
          lines.push(n + '.aead.op = RTE_CRYPTO_AEAD_OP_' + (x === 'EE' ? 'ENCRYPT' : 'DECRYPT') + ';');
          lines.push(n + '.aead.algo = RTE_CRYPTO_AEAD_AES_GCM;  /* + key, iv, aad_length, digest_length */');
        }
      });
      if (chain.length > 1) lines.push(v[0] + '.next = &' + v[1] + ';      /* processing order */');
      lines.push('void *sess = rte_cryptodev_sym_session_create(dev, &' + v[0] + ', sess_pool);');
      return lines.join('\n');
    }

    function render() {
      S.clear(svg);
      var labels = flowLabels();
      var n = chain.length, bw = 130, gap = 64;
      var total = 70 + n * (bw + gap) + gap + 70;
      var x = Math.max(10, (640 - total) / 2);
      S.box(svg, x, 50, 70, 44, 'in', 'c7');
      var px = x + 70;
      chain.forEach(function (c, i) {
        S.arrow(svg, px + 4, 72, px + gap - 4, 72, 'c3');
        S.text(svg, px + gap / 2, 64, labels[i].replace('input: ', '').replace(/ \+ /g, '+').replace(' (tag checked)', ' ok'), 'svg-label small center mono');
        var bx = px + gap;
        var b = S.box(svg, bx, 46, bw, 52, NAMES[c], COL[c[0]]);
        b.label.setAttribute('class', 'svg-label center small bold');
        S.text(svg, bx + bw / 2, 112, 'xform ' + i + (i + 1 < n ? ' (.next = xform ' + (i + 1) + ')' : ' (.next = NULL)'), 'svg-label small center muted');
        px = bx + bw;
      });
      S.arrow(svg, px + 4, 72, px + gap - 4, 72, 'c3');
      S.text(svg, px + gap / 2, 64, (n ? labels[n] : 'P').replace(/ \+ /g, '+').replace(' (tag checked)', ' ok'), 'svg-label small center mono');
      S.box(svg, px + gap, 50, 70, 44, 'out', 'c7');
      S.text(svg, 10, 142, 'P = plaintext, C = ciphertext, tag = MAC / ICV', 'svg-label small muted');
      var a = analyse();
      var cls = a[0] === 'good' ? 'good' : a[0] === 'bad' ? 'bad' : a[0] === 'meh' ? 'meh' : '';
      var sym = a[0] === 'good' ? '&#10003; ' : a[0] === 'bad' ? '&#10007; ' : a[0] === 'meh' ? '! ' : '';
      $('ch-out').innerHTML = (note ? '<span class="meh">' + note + '</span><br>' : '') +
        (cls ? '<span class="' + cls + '">' + sym + '</span>' : '') + a[1];
      $('ch-code').innerHTML = CourseJS.highlightC(code());
    }
    chain = ['CE', 'AG'];
    render();
  })();

  /* ================================================================
   * 4. Measured throughput chart
   * ================================================================ */
  (function () {
    var root = $('w-perf');
    if (!root || !window.CH26_PERF) return;
    var svg = root.querySelector('svg');
    var P = window.CH26_PERF, series = [];
    Object.keys(P).forEach(function (k) {
      if (k.indexOf('CBC') >= 0 && k.indexOf('1 worker') >= 0) series.push({ name: 'AES-128-CBC + HMAC-SHA1', cls: 'c3', rows: P[k] });
      if (k.indexOf('GCM (aead)') >= 0) series.push({ name: 'AES-128-GCM', cls: 'c1', rows: P[k] });
    });
    var metric = 'gbps';
    var UNITS = { gbps: 'Gbit/s', mops: 'Mops/s', cycles: 'cycles per buffer' };
    root.querySelectorAll('[data-metric]').forEach(function (b) {
      b.addEventListener('click', function () {
        metric = b.getAttribute('data-metric');
        root.querySelectorAll('[data-metric]').forEach(function (o) { o.classList.toggle('on', o === b); });
        draw();
      });
    });
    function draw() {
      S.clear(svg);
      if (!series.length) return;
      var X0 = 60, Y0 = 232, H = 170, W = 560;
      var max = 0;
      series.forEach(function (s) { s.rows.forEach(function (r) { max = Math.max(max, r[metric + '_max'] || r[metric]); }); });
      var step = Math.pow(10, Math.floor(Math.log10(max))), nice = Math.ceil(max / step) * step;
      if (nice / step < 4) { step /= 2; }
      for (var v = 0; v <= nice + 1e-9; v += step) {
        var y = Y0 - v / nice * H;
        S.line(svg, X0, y, X0 + W, y, 'svg-grid');
        S.text(svg, X0 - 6, y + 4, CourseJS.fmt(v, step < 1 ? 1 : 0), 'svg-label small', { 'text-anchor': 'end' });
      }
      S.text(svg, 12, 16, UNITS[metric] + (metric === 'cycles' ? ' (median of 5 only; perf_median.py keeps no min..max for cycles)' : ' (median of 5, whiskers min..max)'), 'svg-label small bold');
      var bufs = series[0].rows.map(function (r) { return r.buf; });
      var gw = W / bufs.length, bw = Math.min(46, gw / (series.length + 1));
      bufs.forEach(function (b, gi) {
        var gx = X0 + gi * gw + (gw - bw * series.length) / 2;
        S.text(svg, X0 + gi * gw + gw / 2, Y0 + 16, b + ' B', 'svg-label small center');
        series.forEach(function (s, si) {
          var r = s.rows[gi]; if (!r) return;
          var val = r[metric], h = val / nice * H, x = gx + si * bw;
          var rect = S.rect(svg, x, Y0 - h, bw - 4, h, 'svg-box ' + s.cls + ' svg-hot', { rx: 2 });
          var labelY = Y0 - h - 6;
          if (r[metric + '_min'] != null) {
            var y1 = Y0 - r[metric + '_min'] / nice * H, y2 = Y0 - r[metric + '_max'] / nice * H, cx = x + (bw - 4) / 2;
            S.line(svg, cx, y1, cx, y2, 'svg-line');
            S.line(svg, cx - 4, y1, cx + 4, y1, 'svg-line'); S.line(svg, cx - 4, y2, cx + 4, y2, 'svg-line');
            labelY = Math.min(labelY, y2 - 6);	/* above the whisker top, not on it */
          }
          S.text(svg, x + (bw - 4) / 2, labelY, CourseJS.fmt(val, metric === 'cycles' ? 0 : (val < 10 ? 2 : 1)), 'svg-label small center');
          var info = s.name + ', ' + b + '-byte buffers: ' + r.gbps + ' Gbit/s (' + r.gbps_min + '..' + r.gbps_max + '), ' +
            r.mops + ' Mops/s, ' + r.cycles + ' cycles per buffer, ' + r.runs + ' runs.';
          rect.addEventListener('mouseenter', function () { $('pf-out').textContent = info; });
          rect.addEventListener('click', function () { $('pf-out').textContent = info; });
        });
      });
      S.line(svg, X0, Y0, X0 + W, Y0, 'svg-line');
      series.forEach(function (s, si) {
        S.rect(svg, X0 + 10 + si * 230, 30, 12, 12, 'svg-box ' + s.cls, { rx: 2 });
        S.text(svg, X0 + 28 + si * 230, 40, s.name, 'svg-label small');
      });
      if (!$('pf-out').textContent) $('pf-out').textContent = 'Hover or tap a bar for the exact numbers.';
    }
    draw();
  })();

  /* ================================================================
   * 5. ESP growth, byte by byte (predict, then step)
   * ================================================================ */
  (function () {
    var root = $('w-esp');
    if (!root || !BYTES.esp) return;
    var svg = root.querySelector('svg');
    var esp = hexBytes(BYTES.esp), inner = hexBytes(BYTES.esp_inner);
    // segment catalogue: name, class, bytes (plaintext view), encrypted bytes (from the real ESP packet)
    var SEG = {
      outer: { name: 'outer IPv4', cls: 'c6', b: esp.slice(0, 20) },
      spi: { name: 'SPI', cls: 'c5', b: esp.slice(20, 24) },
      seq: { name: 'seq', cls: 'c5', b: esp.slice(24, 28) },
      iv: { name: 'IV', cls: 'c2', b: esp.slice(28, 36) },
      inner: { name: 'inner IPv4/UDP', cls: 'c3', b: inner, enc: esp.slice(36, 96) },
      trl: { name: 'padding 01 02, pad_len 02, next header 04', cls: 'c7', b: [1, 2, 2, 4], enc: esp.slice(96, 100) },
      icv: { name: 'ICV', cls: 'c4', b: [], icv: esp.slice(100, 116) }
    };
    var g = S.group(svg);
    var stateOf = function (ctx) { return ctx.data; };

    function draw(d, newSegs) {
      S.clear(g);
      var total = 0;
      d.segs.forEach(function (k) { total += (k === 'icv' ? 16 : SEG[k].b.length); });
      var scale = 600 / 116, x = 20;
      S.text(g, 20, 20, 'packet length: ' + total + ' bytes' + (d.encrypted ? ' (encrypted)' : ''), 'svg-label small bold');
      d.segs.forEach(function (k) {
        var s = SEG[k], len = k === 'icv' ? 16 : s.b.length, w = len * scale;
        var cls = 'svg-box ' + s.cls + (newSegs.indexOf(k) >= 0 ? ' svg-highlight' : '') + (k === 'icv' && !d.encrypted ? ' dashed ghost' : '');
        var r = S.rect(g, x, 40, w, 46, cls + ' svg-hot', { rx: 3 });
        if (w > 34) S.text(g, x + w / 2, 60, s.name, 'svg-label small center');
        S.text(g, x + w / 2, w > 34 ? 76 : 63, String(len), 'svg-label small center mono');
        var inCipher = d.encrypted && (k === 'inner' || k === 'trl');
        if (inCipher) S.rect(g, x, 88, w, 5, 'svg-fill-c4', { rx: 0 });
        (function (kk, sname) {
          var show = function () { $('esp-hex').innerHTML = '<b>' + sname + '</b>: ' + segHex(kk, d); };
          r.addEventListener('mouseenter', show); r.addEventListener('click', show);
        })(k, s.name);
        x += w;
      });
      if (d.encrypted) S.text(g, 20, 108, 'red underline: bytes 36..99 encrypted by AES-GCM; AAD = SPI + seq; ICV written by the device', 'svg-label small');
      if (d.aad) {
        S.text(g, 20, 108, 'AAD (authenticated, not encrypted) = SPI + seq, 8 bytes; ICV room reserved at the end', 'svg-label small');
      }
      // byte ruler
      S.line(g, 20, 130, 620, 130, 'svg-grid');
      [0, 20, 36, 60, 100, 116].forEach(function (b) {
        var bx = 20 + b * scale;
        S.line(g, bx, 126, bx, 134, 'svg-line');
        S.text(g, bx, 148, String(b), 'svg-label small center muted');
      });
      S.text(g, 20, 172, d.note || '', 'svg-label small');
      $('esp-hex').innerHTML = d.hex || 'Hover or tap a segment to see its bytes.';
    }

    function segHex(k, d) {
      var s = SEG[k], arr;
      if (k === 'icv') arr = d.encrypted ? s.icv : null;
      else if (d.encrypted && s.enc) arr = s.enc;
      else arr = s.b;
      if (!arr) return '16 bytes reserved, not yet written';
      return arr.map(hx).join(' ') + (k === 'inner' && !d.encrypted ? ' &nbsp;("' + esc(String.fromCharCode.apply(null, arr.slice(28, 51))) + '")' : '');
    }

    var st = new CourseJS.Stepper(root, {
      reset: function (ctx) { ctx.data = { segs: ['inner'], encrypted: false, aad: false, note: '', hex: '', newSegs: ['inner'] }; },
      steps: [
        { caption: 'The inner packet: 60 bytes of IPv4 (20) + UDP (8) + payload (32) from 10.26.1.10 to 10.26.2.20. Hover the bar to see the real bytes.',
          run: function (ctx, cur) { var d = stateOf(ctx); d.note = 'rte_ipsec_pkt_crypto_prepare() starts from this mbuf (l2_len 0, l3_len 20).'; if (cur) draw(d, ['inner']); } },
        { caption: 'Append the ESP trailer: padding, pad length, next header (4 = IPv4-in-IPv4, because this is tunnel mode).',
          predict: { question: 'AES-GCM pads to a multiple of 4 bytes (pad_align). The inner packet is 60 bytes and the trailer adds pad_len + next_header (2 bytes). How many padding bytes?',
                     options: ['0', '2', '4', '14'], answer: 1,
                     explain: '60 + 2 = 62, the next multiple of 4 is 64, so 2 bytes of padding. lib/ipsec writes 1, 2, 3, ... (esp_pad_bytes in lib/ipsec/pad.h). AES-CBC would pad to 16 instead.' },
          run: function (ctx, cur) { var d = stateOf(ctx); d.segs = ['inner', 'trl']; d.note = 'pad = 01 02, pad_len = 02, next header = 04: these 64 bytes will be encrypted.'; if (cur) draw(d, ['trl']); } },
        { caption: 'Prepend the ESP header (SPI, sequence number) and the 8-byte IV. lib/ipsec uses the sequence number as the GCM IV.',
          run: function (ctx, cur) { var d = stateOf(ctx); d.segs = ['spi', 'seq', 'iv'].concat(d.segs); d.note = 'SPI 0x00001000 tells the receiver which SA to use (section 11); seq = 1 feeds its anti-replay window.'; if (cur) draw(d, ['spi', 'seq', 'iv']); } },
        { caption: 'Prepend the outer IPv4 header from the SA template; lib/ipsec fills total_length (116) and packet_id. Protocol 50 = ESP.',
          run: function (ctx, cur) { var d = stateOf(ctx); d.segs = ['outer'].concat(d.segs); d.note = 'Outer 10.26.9.1 -> 10.26.9.2 (the two gateways). The header checksum is left to the application or the NIC.'; if (cur) draw(d, ['outer']); } },
        { caption: 'Reserve 16 bytes for the ICV and fill the crypto op: IV, AAD (SPI + seq), data range, digest pointer.',
          run: function (ctx, cur) { var d = stateOf(ctx); d.segs = d.segs.concat(['icv']); d.aad = true; d.note = 'Nothing is encrypted yet: prepare only builds the packet and the op. Now rte_cryptodev_enqueue_burst().'; if (cur) draw(d, ['icv']); } },
        { caption: 'The cryptodev runs AES-GCM: encrypts the inner packet and trailer in place and writes the 16-byte ICV. These are the real bytes from the run.',
          predict: { question: 'Which bytes of the 116-byte packet are encrypted?',
                     options: ['All 116 bytes', 'Bytes 20..115 (ESP header to ICV)', 'Bytes 36..99 (inner packet + trailer)', 'Only the 32-byte UDP payload'], answer: 2,
                     explain: 'The outer header must stay readable for routing; SPI and seq must be readable to find the SA and check replay (they are authenticated as AAD instead); the IV is needed to decrypt; the ICV is the tag itself.' },
          run: function (ctx, cur) { var d = stateOf(ctx); d.encrypted = true; d.aad = false; d.note = 'Then rte_ipsec_pkt_crypto_group() + rte_ipsec_pkt_process() finish the packet. 60 bytes became 116.'; if (cur) draw(d, ['inner', 'trl', 'icv']); } },
        { caption: 'Overhead: 20 (outer IPv4) + 8 (ESP header) + 8 (IV) + 4 (padding + trailer) + 16 (ICV) = 56 bytes per packet. Mind the MTU: a 1460-byte inner packet no longer fits in 1500 (ch19 fragmentation).',
          run: function (ctx, cur) { var d = stateOf(ctx); d.note = 'Inbound reverses it: SAD lookup on SPI, replay check, decrypt + verify, strip 56 bytes.'; if (cur) draw(d, []); } }
      ],
      onStep: function () {}
    });
    st.go(0);
  })();
});
