/* Chapter 18 widgets
 *   1. DIR-24-8 guided tour (predict, then step)       #w-dir-tour
 *   2. DIR-24-8 painter (free play: add/delete/lookup)  #w-dir-paint
 *   3. RIB tree <-> FIB arrays, kept in sync (animation) #w-ribfib
 *   4. ACL trie walk in parallel SIMD lanes (animation)  #w-acl
 * The DIR-24-8 engine models rte_lpm exactly for prefixes inside 10.0.0.0/8:
 * tbl24 (65,536 entries for 10/8 here, 2^24 in DPDK) + tbl8 groups of 256,
 * lowest-free group allocation, covering-prefix re-expansion on delete, and
 * freed groups that keep stale data (only entry 0 is cleared), as in
 * lib/lpm/rte_lpm.c. Requires ../../assets/course.js. */
(function () {
  'use strict';
  var CJ = window.CourseJS, S = CJ.svg;

  /* ----------------------------------------------------------------------
   * helpers
   * -------------------------------------------------------------------- */
  function ipToU32(s) {
    var p = String(s).trim().split('.');
    if (p.length !== 4) return null;
    var v = 0;
    for (var i = 0; i < 4; i++) {
      if (!/^\d+$/.test(p[i])) return null;
      var n = +p[i];
      if (n > 255) return null;
      v = v * 256 + n;
    }
    return v >>> 0;
  }
  function u32ToIp(v) { return [v >>> 24, (v >>> 16) & 255, (v >>> 8) & 255, v & 255].join('.'); }
  function hex6(n) { return '0x' + ('000000' + n.toString(16)).slice(-6); }
  var NH_CLASS = ['c7', 'c7', 'c1', 'c2', 'c3', 'c5', 'c6', 'c4', 'c1', 'c2', 'c3', 'c5'];
  function nhClass(nh) { return NH_CLASS[nh % NH_CLASS.length]; }

  /* ----------------------------------------------------------------------
   * DIR-24-8 engine (state recomputed from the rule set, diffed against the
   * previous state so that "entries written" counts are exact)
   * -------------------------------------------------------------------- */
  var N24 = 65536;                       /* tbl24 entries covering 10.0.0.0/8 */
  function key24(ip) { return (ip >>> 8) & 0xffff; }   /* index within 10/8 */

  function Dir24(nGroups) {
    this.nGroups = nGroups;
    this.rules = [];                     /* {ip, d, nh} */
    this.groupOf = {};                   /* tbl24 key -> group */
    this.groupKey = [];                  /* group -> tbl24 key, or -1 if free */
    this.groupStale = [];                /* freed but data left behind */
    this.t24 = { v: new Uint8Array(N24), g: new Uint8Array(N24), d: new Uint8Array(N24), nh: new Int32Array(N24) };
    var n8 = nGroups * 256;
    this.t8 = { v: new Uint8Array(n8), d: new Uint8Array(n8), nh: new Int32Array(n8) };
    for (var i = 0; i < nGroups; i++) { this.groupKey.push(-1); this.groupStale.push(false); }
  }
  Dir24.prototype.has = function (ip, d) {
    return this.rules.some(function (r) { return r.ip === ip && r.d === d; });
  };
  Dir24.prototype.snapshot = function () {
    return {
      t24: { v: this.t24.v.slice(), g: this.t24.g.slice(), d: this.t24.d.slice(), nh: this.t24.nh.slice() },
      t8: { v: this.t8.v.slice(), d: this.t8.d.slice(), nh: this.t8.nh.slice() },
      groupKey: this.groupKey.slice()
    };
  };
  /* rebuild tables from this.rules; returns false (and changes nothing) if
   * more tbl8 groups would be needed than exist (-ENOSPC) */
  Dir24.prototype.rebuild = function () {
    var self = this, rules = this.rules.slice();
    var longKeys = {};
    rules.forEach(function (r) { if (r.d > 24) longKeys[key24(r.ip)] = true; });
    /* group allocation: keep existing, free unused, allocate lowest free */
    var newGroupOf = {}, used = [];
    var k;
    for (k in this.groupOf) if (longKeys[k]) { newGroupOf[k] = this.groupOf[k]; used[this.groupOf[k]] = true; }
    var keys = Object.keys(longKeys).map(Number).sort(function (a, b) { return a - b; });
    for (var i = 0; i < keys.length; i++) {
      if (newGroupOf[keys[i]] !== undefined) continue;
      var g = -1;
      for (var j = 0; j < this.nGroups; j++) if (!used[j]) { g = j; break; }
      if (g < 0) return false;
      newGroupOf[keys[i]] = g; used[g] = true;
    }
    /* tbl24 from prefixes <= /24, shortest first, longer ones overwrite */
    var t = this.t24;
    t.v.fill(0); t.g.fill(0); t.d.fill(0); t.nh.fill(0);
    rules.filter(function (r) { return r.d <= 24; })
      .sort(function (a, b) { return a.d - b.d; })
      .forEach(function (r) {
        var s = key24(r.ip), n = 1 << (24 - r.d);
        if (r.d < 8) { s = 0; n = N24; }
        for (var x = s; x < s + n && x < N24; x++) { t.v[x] = 1; t.d[x] = r.d; t.nh[x] = r.nh; }
      });
    /* freed groups: a group is freed only when its last > /24 rule is
     * deleted. delete_depth_big() first rewrites the deleted rule's range
     * with the covering (sub-)rule, or just clears valid when there is none;
     * tbl8_recycle_check() then sees a uniform group, tbl24 gets the
     * covering entry back and tbl8_free() clears ONLY entry 0. The other
     * 255 entries keep that data (stale). */
    for (var gi = 0; gi < this.nGroups; gi++) {
      var wasKey = this.groupKey[gi];
      if (wasKey >= 0 && newGroupOf[wasKey] !== gi) {
        for (var z = gi * 256; z < gi * 256 + 256; z++) {
          if (t.v[wasKey]) { this.t8.v[z] = 1; this.t8.d[z] = t.d[wasKey]; this.t8.nh[z] = t.nh[wasKey]; }
          else this.t8.v[z] = 0;              /* depth/next_hop bits stay */
        }
        this.t8.v[gi * 256] = 0; this.t8.d[gi * 256] = 0; this.t8.nh[gi * 256] = 0;
        this.groupStale[gi] = true; this.groupKey[gi] = -1;
      }
    }
    /* fill each used group: base = covering <= /24 entry, then long rules */
    keys.forEach(function (key) {
      var g = newGroupOf[key], b = g * 256, e = self.t8;
      for (var x = 0; x < 256; x++) { e.v[b + x] = t.v[key]; e.d[b + x] = t.d[key]; e.nh[b + x] = t.nh[key]; }
      rules.filter(function (r) { return r.d > 24 && key24(r.ip) === key; })
        .sort(function (a, c) { return a.d - c.d; })
        .forEach(function (r) {
          var s = r.ip & 255, n = 1 << (32 - r.d);
          for (var y = s; y < s + n; y++) { e.v[b + y] = 1; e.d[b + y] = r.d; e.nh[b + y] = r.nh; }
        });
      t.v[key] = 1; t.g[key] = 1; t.d[key] = 0; t.nh[key] = g;
      self.groupKey[g] = key; self.groupStale[g] = false;
    });
    this.groupOf = newGroupOf;
    return true;
  };
  Dir24.prototype.diff = function (old) {
    var c24 = 0, c8 = 0, ch24 = {}, ch8 = {}, t = this.t24, e = this.t8, x;
    for (x = 0; x < N24; x++)
      if (t.v[x] !== old.t24.v[x] || t.g[x] !== old.t24.g[x] || t.d[x] !== old.t24.d[x] || t.nh[x] !== old.t24.nh[x]) { c24++; ch24[x] = 1; }
    for (x = 0; x < e.v.length; x++)
      if (e.v[x] !== old.t8.v[x] || e.d[x] !== old.t8.d[x] || e.nh[x] !== old.t8.nh[x]) { c8++; ch8[x] = 1; }
    return { c24: c24, c8: c8, ch24: ch24, ch8: ch8 };
  };
  Dir24.prototype.add = function (ip, d, nh) {
    var old = this.snapshot(), oldGroupOf = JSON.parse(JSON.stringify(this.groupOf));
    var oldStale = this.groupStale.slice();
    this.rules = this.rules.filter(function (r) { return !(r.ip === ip && r.d === d); });
    this.rules.push({ ip: ip, d: d, nh: nh });
    if (!this.rebuild()) {
      this.rules.pop();
      this.groupOf = oldGroupOf; this.groupKey = old.groupKey; this.groupStale = oldStale;
      return { err: -28 };
    }
    return this.diff(old);
  };
  Dir24.prototype.del = function (ip, d) {
    var old = this.snapshot();
    var n = this.rules.length;
    this.rules = this.rules.filter(function (r) { return !(r.ip === ip && r.d === d); });
    if (this.rules.length === n) return { err: -2 };
    this.rebuild();
    return this.diff(old);
  };
  Dir24.prototype.lookup = function (ip) {
    if ((ip >>> 24) !== 10) return { reads: [{ t: 24, idx: ip >>> 8, v: 0 }], hit: false };
    var k = key24(ip), t = this.t24, res = { reads: [] };
    res.reads.push({ t: 24, idx: ip >>> 8, v: t.v[k], g: t.g[k], d: t.d[k], nh: t.nh[k] });
    if (t.v[k] && t.g[k]) {
      var i = t.nh[k] * 256 + (ip & 255), e = this.t8;
      res.reads.push({ t: 8, grp: t.nh[k], idx: ip & 255, v: e.v[i], d: e.d[i], nh: e.nh[i] });
    }
    var last = res.reads[res.reads.length - 1];
    res.hit = !!last.v; res.nh = last.nh; res.d = last.d;
    return res;
  };

  /* ----------------------------------------------------------------------
   * DIR-24-8 view (shared by the tour and the painter)
   *   tbl24 window: 10.1.0.x .. 10.1.31.x (32 cells) + 3 summary cells
   *   tbl8: nGroups rows x 16 cells (one cell = 16 entries)
   * -------------------------------------------------------------------- */
  function DirView(svg, eng) {
    this.svg = svg; this.eng = eng;
    S.clear(svg);
    var g = this.g = {};
    /* address bits */
    S.text(svg, 8, 18, 'lookup address', 'svg-label small muted');
    g.bits = [];
    for (var b = 0; b < 32; b++) {
      var x = 104 + b * 18 + (b >= 24 ? 8 : 0);
      var r = S.rect(svg, x, 6, 16, 18, 'svg-box ' + (b < 24 ? 'c1' : 'c3'), { rx: 2 });
      var tx = S.text(svg, x + 8, 15.5, '', 'svg-label small center mono');
      g.bits.push({ r: r, t: tx });
    }
    g.bitNote = S.text(svg, 104, 38, '', 'svg-label small mono');
    /* tbl24 row */
    S.text(svg, 8, 62, 'tbl24', 'svg-label bold');
    S.text(svg, 50, 62, '(index = top 24 bits; window 10.1.0.x to 10.1.31.x, plus 3 summary cells)', 'svg-label small muted');
    this.X0 = 62; this.CW = 18;
    g.sumL = this.cell(svg, 6, 72, 52, '10.0.*');
    g.c24 = [];
    for (var i = 0; i < 32; i++) g.c24.push(this.cell(svg, this.X0 + i * this.CW, 72, this.CW - 2, ''));
    var xr = this.X0 + 32 * this.CW + 4;
    g.sumR1 = this.cell(svg, xr, 72, 30, '1.32+');
    g.sumR2 = this.cell(svg, xr + 33, 72, 30, '10.2+');
    for (i = 0; i < 32; i += 4)
      S.text(svg, this.X0 + i * this.CW + 1, 116, '1.' + i, 'svg-label small muted mono');
    S.text(svg, 6, 116, '256 ent.', 'svg-label small muted');
    S.text(svg, xr, 116, '224', 'svg-label small muted');
    S.text(svg, xr + 33, 116, '65,024', 'svg-label small muted');
    /* tbl8 groups */
    S.text(svg, 8, 140, 'tbl8', 'svg-label bold');
    S.text(svg, 46, 140, '(one row = one group of 256 entries; one cell = 16 entries)', 'svg-label small muted');
    g.grp = [];
    for (var gi = 0; gi < eng.nGroups; gi++) {
      var y = 150 + gi * 34;
      var lab = S.text(svg, 8, y + 18, 'group ' + gi, 'svg-label small mono');
      var sub = S.text(svg, 8, y + 30, '', 'svg-label small muted');
      var cells = [];
      for (var c = 0; c < 16; c++) cells.push(this.cell(svg, 100 + c * 38, y + 2, 36, ''));
      g.grp.push({ lab: lab, sub: sub, cells: cells, y: y });
    }
    g.arrow = S.path(svg, 'M0,0', 'svg-arrow accent', { style: 'opacity:0' });
    g.arrow2 = S.path(svg, 'M0,0', 'svg-arrow accent', { style: 'opacity:0' });
  }
  DirView.prototype.cell = function (svg, x, y, w, label) {
    var grp = S.group(svg);
    grp.r = S.rect(grp, x, y, w, 30, 'svg-slot', { rx: 3 });
    grp.t = S.text(grp, x + w / 2, y + 15.5, label, 'svg-label small center mono');
    grp.tt = S.el('title', null, grp);
    grp.x = x; grp.w = w; grp.y = y;
    return grp;
  };
  DirView.prototype.paint = function (cell, v, g, d, nh, changed, label, tip, stale) {
    var cls = 'svg-slot';
    if (v && g) cls = 'svg-box c5';
    else if (v) cls = 'svg-box ' + nhClass(nh);
    if (stale) cls += ' dashed';
    cell.r.setAttribute('class', cls);
    cell.r.classList.toggle('svg-highlight', !!changed);
    cell.t.textContent = label != null ? label : (v ? (g ? 'G' + nh : String(nh)) : '');
    cell.tt.textContent = tip || '';
  };
  /* diff: optional {ch24, ch8, c24, c8}; look: optional lookup result + ip */
  DirView.prototype.render = function (diff, ip) {
    var e = this.eng, t = e.t24, g = this.g, self = this;
    function entryTip(name, v, gg, d, nh) {
      if (!v) return name + ': valid=0';
      if (gg) return name + ': valid=1 valid_group=1 -> tbl8 group ' + nh;
      return name + ': valid=1 depth=' + d + ' next_hop=' + nh;
    }
    var ch24 = diff && diff.ch24 || {}, ch8 = diff && diff.ch8 || {};
    for (var i = 0; i < 32; i++) {
      var k = 0x100 + i;
      this.paint(g.c24[i], t.v[k], t.g[k], t.d[k], t.nh[k], ch24[k], null,
        entryTip('tbl24[' + hex6(0x0a0000 + k) + '] 10.1.' + i + '.x', t.v[k], t.g[k], t.d[k], t.nh[k]));
    }
    function sumCell(cell, from, to) {
      var any = false;
      for (var x = from; x < to; x++) if (ch24[x]) { any = true; break; }
      self.paint(cell, t.v[from], t.g[from], t.d[from], t.nh[from], any, t.v[from] ? String(t.nh[from]) : '',
        entryTip('tbl24 summary', t.v[from], t.g[from], t.d[from], t.nh[from]));
    }
    sumCell(g.sumL, 0, 0x100); sumCell(g.sumR1, 0x120, 0x200); sumCell(g.sumR2, 0x200, N24);
    for (var gi = 0; gi < e.nGroups; gi++) {
      var row = g.grp[gi], key = e.groupKey[gi], stale = e.groupStale[gi];
      row.sub.textContent = key >= 0 ? '10.' + (key >> 8) + '.' + (key & 255) + '.x' : (stale ? 'free (stale)' : 'free');
      for (var c = 0; c < 16; c++) {
        var b = gi * 256 + c * 16, any = false;
        for (var y = b; y < b + 16; y++) if (ch8[y]) { any = true; break; }
        var v = e.t8.v[b + (c === 0 ? 1 : 0)];
        /* show entry c*16 (entry 1 for cell 0 so a cleared entry 0 of a stale group still shows the leftovers) */
        var idx = b + (c === 0 && key < 0 ? 1 : 0);
        v = e.t8.v[idx];
        this.paint(row.cells[c], v, 0, e.t8.d[idx], e.t8.nh[idx], any,
          v ? e.t8.nh[idx] + '/' + e.t8.d[idx] : '',
          'tbl8 group ' + gi + ' entries ' + (c * 16) + '..' + (c * 16 + 15) + ': ' +
          (v ? 'next_hop=' + e.t8.nh[idx] + ' depth=' + e.t8.d[idx] : 'invalid'), key < 0 && stale);
      }
    }
    /* lookup walk */
    g.arrow.style.opacity = 0; g.arrow2.style.opacity = 0;
    var res = null;
    if (ip != null) {
      res = e.lookup(ip);
      for (var bb = 0; bb < 32; bb++) {
        g.bits[bb].t.textContent = (ip >>> (31 - bb)) & 1;
        g.bits[bb].r.style.opacity = 1;
      }
      g.bitNote.textContent = u32ToIp(ip) + ' = tbl24 index ' + hex6(ip >>> 8) + ' | tbl8 index ' + (ip & 255);
      var k2 = key24(ip), cellA = null;
      if ((ip >>> 24) === 10) {
        if (k2 >= 0x100 && k2 < 0x120) cellA = g.c24[k2 - 0x100];
        else if (k2 < 0x100) cellA = g.sumL;
        else if (k2 < 0x200) cellA = g.sumR1;
        else cellA = g.sumR2;
      }
      if (cellA) {
        cellA.r.classList.add('svg-highlight');
        var ax = cellA.x + cellA.w / 2;
        g.arrow.setAttribute('d', 'M' + ax + ',42 L' + ax + ',70');
        g.arrow.style.opacity = 1;
        if (res.reads.length > 1) {
          var rd = res.reads[1], row2 = g.grp[rd.grp], cellB = row2.cells[rd.idx >> 4];
          cellB.r.classList.add('svg-highlight');
          var bx = cellB.x + cellB.w / 2;
          g.arrow2.setAttribute('d', 'M' + ax + ',103 C' + ax + ',130 ' + bx + ',' + (row2.y - 20) + ' ' + bx + ',' + (row2.y + 1));
          g.arrow2.style.opacity = 1;
        }
      }
    } else {
      g.bits.forEach(function (x) { x.t.textContent = ''; x.r.style.opacity = 0.35; });
      g.bitNote.textContent = '';
    }
    return res;
  };
  function describeLookup(ip, res) {
    var s = 'lookup ' + u32ToIp(ip) + ': ';
    res.reads.forEach(function (r, i) {
      s += (i ? ', then ' : '') + 'read ' + (i + 1) + ' ';
      if (r.t === 24) s += 'tbl24[' + hex6(r.idx) + '] = ' + (!r.v ? '{valid=0}' : r.g ? '{group ' + r.nh + '}' : '{depth ' + r.d + ', nh ' + r.nh + '}');
      else s += 'tbl8[group ' + r.grp + '][' + r.idx + '] = ' + (r.v ? '{depth ' + r.d + ', nh ' + r.nh + '}' : '{valid=0}');
    });
    s += res.hit ? ' &rArr; <strong>next hop ' + res.nh + '</strong> (' + res.reads.length + ' memory read' + (res.reads.length > 1 ? 's' : '') + ')'
                 : ' &rArr; <strong>miss</strong> (rte_lpm_lookup returns -ENOENT)';
    return s;
  }
  function describeDiff(op, d) {
    if (d.err === -28) return op + ' = <strong>-28 (-ENOSPC)</strong>: every tbl8 group is in use; nothing changed.';
    if (d.err) return op + ' = ' + d.err;
    return op + ' = 0: wrote <strong>' + CJ.fmt(d.c24) + '</strong> tbl24 entr' + (d.c24 === 1 ? 'y' : 'ies') +
      ' and <strong>' + CJ.fmt(d.c8) + '</strong> tbl8 entr' + (d.c8 === 1 ? 'y' : 'ies') + ' (outlined cells changed).';
  }
  var A = function (a, b, c, d) { return (((a * 256 + b) * 256 + c) * 256 + d) >>> 0; };

  /* ======================================================================
   * 1. Guided tour (predict, then step) - replays code/dir24_visual.c
   * ==================================================================== */
  function dirTour() {
    var root = document.getElementById('w-dir-tour');
    if (!root) return;
    var svg = root.querySelector('svg'), out = root.querySelector('.w-out');
    function add(ip, d, nh) { return function (ctx, cur) { var r = ctx.data.eng.add(ip, d, nh); if (cur) { ctx.data.diff = r; ctx.data.msg = describeDiff('rte_lpm_add(' + u32ToIp(ip) + '/' + d + ', nh=' + nh + ')', r); } }; }
    function del(ip, d) { return function (ctx, cur) { var r = ctx.data.eng.del(ip, d); if (cur) { ctx.data.diff = r; ctx.data.msg = describeDiff('rte_lpm_delete(' + u32ToIp(ip) + '/' + d + ')', r); } }; }
    function look(ip) { return function (ctx, cur) { if (cur) ctx.data.ip = ip; }; }
    new CJ.Stepper(root, {
      reset: function (ctx) {
        ctx.data.eng = new Dir24(4);
        ctx.data.view = new DirView(svg, ctx.data.eng);
        ctx.data.diff = null; ctx.data.ip = null; ctx.data.msg = 'Empty table: every tbl24 entry is invalid, all 4 tbl8 groups are free.';
      },
      onStep: function (i, ctx) {
        var res = ctx.data.view.render(ctx.data.diff, ctx.data.ip);
        out.innerHTML = res ? describeLookup(ctx.data.ip, res) : ctx.data.msg;
      },
      steps: [
        { caption: 'rte_lpm_create(): 64 MiB of tbl24, all invalid. The window shows 32 of the 2<sup>24</sup> tbl24 entries.' },
        { caption: 'Add 10.0.0.0/8, next hop 1. Prefix expansion: a /8 covers 2<sup>24-8</sup> tbl24 entries.',
          run: add(A(10, 0, 0, 0), 8, 1),
          predict: { question: 'How many tbl24 entries does rte_lpm_add(10.0.0.0/8) write?', options: ['1', '256', '65,536', '16,777,216'], answer: 2,
            explain: 'A /8 leaves 24 - 8 = 16 free bits in the tbl24 index: 2<sup>16</sup> = 65,536 entries all get {depth 8, nh 1}.' } },
        { caption: 'Add 10.1.0.0/16, next hop 2: 256 entries, each overwritten because 16 &gt; 8.', run: add(A(10, 1, 0, 0), 16, 2) },
        { caption: 'Add 10.1.1.0/24, next hop 3: exactly one tbl24 entry.', run: add(A(10, 1, 1, 0), 24, 3) },
        { caption: 'Add 10.1.1.128/25, next hop 4. Longer than /24, so it cannot be expressed in tbl24 alone.',
          run: add(A(10, 1, 1, 128), 25, 4),
          predict: { question: 'What happens to tbl24 entry 10.1.1.x?', options: ['It now holds next hop 4', 'It becomes a pointer to a tbl8 group; the group\'s 256 entries hold nh 3 (lower half) and nh 4 (upper half)', 'Nothing: /25 routes live only in the rules list'], answer: 1,
            explain: 'A tbl8 group is allocated, pre-filled with the /24\'s next hop, and entries 128..255 get the /25. tbl24 gets valid_group=1 and the group number.' } },
        { caption: 'Look up 10.1.1.5: tbl24 says "go to group 0", entry 5 of the group says nh 3.', run: look(A(10, 1, 1, 5)) },
        { caption: 'Look up 10.1.1.200.', run: look(A(10, 1, 1, 200)),
          predict: { question: 'How many memory reads does this lookup take?', options: ['1', '2', '3'], answer: 1,
            explain: 'One read in tbl24 (a group pointer) and one in tbl8. DIR-24-8 never needs more than two.' } },
        { caption: 'Look up 10.200.3.4: one read, the /8 answers.', run: look(A(10, 200, 3, 4)) },
        { caption: 'Add 10.1.0.0/20, next hop 5, AFTER the longer routes.', run: add(A(10, 1, 0, 0), 20, 5),
          predict: { question: 'Which tbl24 entries change?', options: ['All 16 entries 10.1.0.x to 10.1.15.x', '15 of them: 10.1.1.x holds a longer route (a group pointer) and is skipped', 'None, /20 is shorter than /24'], answer: 1,
            explain: 'rte_lpm_add only overwrites entries whose depth is smaller or equal. 10.1.1.x points to a tbl8 group whose entries are /24 and /25, deeper than 20.' } },
        { caption: 'Delete 10.1.1.128/25: delete_depth_big() first rewrites group entries 128..255 with the covering /24 (3/24). Now the whole group holds the /24, so tbl8_recycle_check() lets it go: tbl24 gets {depth 24, nh 3} back and tbl8_free() clears only entry 0 (1 + 128 tbl8 writes).', run: del(A(10, 1, 1, 128), 25) },
        { caption: 'Delete 10.1.1.0/24.', run: del(A(10, 1, 1, 0), 24),
          predict: { question: 'What does tbl24 entry 10.1.1.x hold now?', options: ['valid=0: a miss', 'nh 5: the covering prefix 10.1.0.0/20 is re-expanded into it', 'nh 2 from the /16'], answer: 1,
            explain: 'Delete looks up the next-longest rule that covers the deleted prefix (here the /20) and writes it into the freed entries. That is why LPM keeps a rules table, and FIB keeps a RIB.' } },
        { caption: 'Look up 10.1.1.200 again: one read, next hop 5. Dashed group 0 = freed, but the 3/24 data written during the /25 delete is still there (only entry 0 was cleared).', run: look(A(10, 1, 1, 200)) }
      ]
    });
  }

  /* ======================================================================
   * 2. Painter (free play)
   * ==================================================================== */
  var PRESETS = [
    [A(10, 0, 0, 0), 8, 1], [A(10, 1, 0, 0), 16, 2], [A(10, 1, 1, 0), 24, 3], [A(10, 1, 1, 128), 25, 4],
    [A(10, 1, 0, 0), 20, 5], [A(10, 1, 20, 0), 22, 6], [A(10, 1, 3, 64), 26, 7], [A(10, 1, 9, 16), 28, 8],
    [A(10, 1, 30, 0), 27, 9], [A(10, 1, 20, 128), 25, 10]
  ];
  function dirPaint() {
    var root = document.getElementById('w-dir-paint');
    if (!root) return;
    var svg = root.querySelector('svg'), out = root.querySelector('.w-out');
    var box = root.querySelector('.prefix-btns'), inp = root.querySelector('#dp-ip');
    var eng = new Dir24(4), view = new DirView(svg, eng);
    var btns = [];
    function refreshBtns() {
      btns.forEach(function (b, i) {
        var p = PRESETS[i];
        b.setAttribute('aria-pressed', eng.has(p[0], p[1]) ? 'true' : 'false');
      });
      root.querySelector('.dp-rules').textContent = eng.rules.length ? eng.rules.map(function (r) { return u32ToIp(r.ip) + '/' + r.d + '→' + r.nh; }).join('  ') : '(no routes)';
    }
    PRESETS.forEach(function (p) {
      var b = document.createElement('button');
      b.type = 'button'; b.className = 'btn small';
      b.textContent = u32ToIp(p[0]) + '/' + p[1] + ' → ' + p[2];
      b.title = 'Add or delete this route';
      b.addEventListener('click', function () {
        var d = eng.has(p[0], p[1]) ? eng.del(p[0], p[1]) : eng.add(p[0], p[1], p[2]);
        var op = (b.getAttribute('aria-pressed') === 'true' ? 'rte_lpm_delete(' : 'rte_lpm_add(') + u32ToIp(p[0]) + '/' + p[1] + ')';
        view.render(d.err ? null : d, null);
        out.innerHTML = describeDiff(op, d);
        refreshBtns();
      });
      btns.push(b); box.appendChild(b);
    });
    function doLookup() {
      var ip = ipToU32(inp.value);
      if (ip == null) { out.textContent = 'Type a dotted IPv4 address, for example 10.1.1.200'; return; }
      var res = view.render(null, ip);
      out.innerHTML = describeLookup(ip, res) + ((ip >>> 24) !== 10 ? ' (this model only holds routes inside 10.0.0.0/8)' : '');
    }
    root.querySelector('#dp-look').addEventListener('click', doLookup);
    inp.addEventListener('keydown', function (e) { if (e.key === 'Enter') doLookup(); });
    root.querySelector('#dp-clear').addEventListener('click', function () {
      eng = new Dir24(4); view = new DirView(svg, eng); view.render(null, null);
      out.textContent = 'All routes deleted (rte_lpm_delete_all).'; refreshBtns();
    });
    [[A(10, 0, 0, 0), 8, 1], [A(10, 1, 0, 0), 16, 2], [A(10, 1, 1, 0), 24, 3], [A(10, 1, 1, 128), 25, 4]]
      .forEach(function (p) { eng.add(p[0], p[1], p[2]); });
    view.render(null, A(10, 1, 1, 200));
    out.innerHTML = describeLookup(A(10, 1, 1, 200), eng.lookup(A(10, 1, 1, 200)));
    refreshBtns();
  }

  /* ======================================================================
   * 3. RIB tree <-> FIB arrays (animation)
   * ==================================================================== */
  function ribFib() {
    var root = document.getElementById('w-ribfib');
    if (!root) return;
    var svg = root.querySelector('svg'), out = root.querySelector('.w-out');
    var OPS = [
      ['add', A(10, 0, 0, 0), 8, 1], ['add', A(10, 1, 0, 0), 16, 2], ['add', A(10, 1, 1, 0), 24, 3],
      ['add', A(10, 1, 1, 128), 25, 4], ['add', A(10, 1, 4, 0), 22, 5], ['add', A(10, 1, 6, 0), 24, 6],
      ['del', A(10, 1, 1, 0), 24], ['del', A(10, 1, 6, 0), 24], ['del', A(10, 1, 1, 128), 25],
      ['del', A(10, 1, 4, 0), 22], ['del', A(10, 1, 0, 0), 16], ['del', A(10, 0, 0, 0), 8]
    ];
    var PHASE = [1.0, 1.0, 1.4];   /* seconds per phase. add: walk, insert RIB node, write FIB;
                                  * delete: walk, write FIB from the parent, remove RIB node */
    var st;
    /* layout: tree on the left (x 0..330), FIB on the right (x 350..720) */
    function layoutTree(rules) {
      /* containment tree: parent = longest other prefix that covers it */
      var nodes = rules.map(function (r) { return { r: r, kids: [] }; });
      var rootN = { r: null, kids: [] };
      nodes.forEach(function (n) {
        var best = rootN, bd = -1;
        nodes.forEach(function (m) {
          if (m === n || m.r.d >= n.r.d) return;
          var mask = m.r.d === 0 ? 0 : (0xffffffff << (32 - m.r.d)) >>> 0;
          if (((n.r.ip & mask) >>> 0) === m.r.ip && m.r.d > bd) { best = m; bd = m.r.d; }
        });
        best.kids.push(n); n.parent = best;
      });
      var leaves = 0;
      (function place(n, depth) {
        n.kids.sort(function (a, b) { return a.r.ip - b.r.ip || a.r.d - b.r.d; });
        n.depthLvl = depth;
        if (!n.kids.length) { n.slot = leaves++; return; }
        n.kids.forEach(function (k) { place(k, depth + 1); });
        n.slot = (n.kids[0].slot + n.kids[n.kids.length - 1].slot) / 2;
      })(rootN, 0);
      return { root: rootN, nodes: nodes, leaves: Math.max(leaves, 1) };
    }
    function nodeXY(n, T) { return { x: 20 + (n.slot + 0.5) * (300 / T.leaves), y: 40 + n.depthLvl * 52 }; }
    function drawTree(T, hl) {
      S.clear(st.gTree);
      S.text(st.gTree, 8, 16, 'RIB (control plane): a tree of prefixes', 'svg-label bold');
      var all = [T.root].concat(T.nodes);
      all.forEach(function (n) {
        if (!n.parent) return;
        var a = nodeXY(n.parent, T), b = nodeXY(n, T);
        S.line(st.gTree, a.x, a.y + 12, b.x, b.y - 12, 'svg-line' + (hl && hl.path && hl.path.indexOf(n) >= 0 ? ' svg-stroke-c3' : ''),
          { style: hl && hl.path && hl.path.indexOf(n) >= 0 ? 'stroke-width:3' : '' });
      });
      all.forEach(function (n) {
        var p = nodeXY(n, T), isHl = hl && hl.node === n, isPar = hl && hl.parent === n;
        var lbl = n.r ? u32ToIp(n.r.ip).replace(/(\.0)+$/, '') + '/' + n.r.d : 'root';
        var w = Math.max(54, lbl.length * 7.6 + 12);
        var cls = n.r ? 'svg-box ' + nhClass(n.r.nh) : 'svg-box c7 dashed';
        var r = S.rect(st.gTree, p.x - w / 2, p.y - 12, w, 24, cls, { rx: 12 });
        if (isHl || isPar) r.classList.add('svg-highlight');
        S.text(st.gTree, p.x, p.y + 0.5, lbl, 'svg-label small center mono');
        if (n.r) S.text(st.gTree, p.x, p.y + 22, 'nh ' + n.r.nh, 'svg-label small center muted');
      });
      if (hl && hl.ghost) {
        var gp = hl.ghost;
        var gw = Math.max(54, hl.ghostLabel.length * 7.6 + 12);
        S.rect(st.gTree, gp.x - gw / 2, gp.y - 12, gw, 24, 'svg-box c4 dashed', { rx: 12 });
        S.text(st.gTree, gp.x, gp.y + 0.5, hl.ghostLabel, 'svg-label small center mono');
      }
    }
    function drawFib(diff) {
      var e = st.eng, t = e.t24, G = st.gFib;
      S.clear(G);
      S.text(G, 360, 16, 'FIB DIR24_8 (data plane): arrays', 'svg-label bold');
      S.text(G, 360, 36, 'tbl24 entries 10.1.0.x .. 10.1.7.x', 'svg-label small muted');
      var ch24 = diff && diff.ch24 || {}, ch8 = diff && diff.ch8 || {};
      for (var i = 0; i < 8; i++) {
        var k = 0x100 + i, x = 360 + i * 44;
        var cls = !t.v[k] ? 'svg-slot' : t.g[k] ? 'svg-box c5' : 'svg-box ' + nhClass(t.nh[k]);
        var r = S.rect(G, x, 44, 40, 34, cls, { rx: 3 });
        if (ch24[k]) r.classList.add('svg-highlight');
        S.text(G, x + 20, 61.5, !t.v[k] ? '-' : t.g[k] ? 'G' + t.nh[k] : 'nh' + t.nh[k], 'svg-label small center mono');
        S.text(G, x + 20, 92, '1.' + i, 'svg-label small center muted mono');
      }
      S.text(G, 360, 122, 'tbl8 group 0 (16 cells x 16 entries)', 'svg-label small muted');
      var key = e.groupKey[0], stale = e.groupStale[0];
      for (var c = 0; c < 16; c++) {
        var b = c * 16, idx = b + (c === 0 && key < 0 ? 1 : 0), v = e.t8.v[idx];
        var any = false;
        for (var y = b; y < b + 16; y++) if (ch8[y]) { any = true; break; }
        var cls2 = !v ? 'svg-slot' : 'svg-box ' + nhClass(e.t8.nh[idx]);
        if (key < 0 && stale) cls2 += ' dashed';
        var r2 = S.rect(G, 360 + c * 22, 130, 20, 30, cls2, { rx: 3 });
        if (any) r2.classList.add('svg-highlight');
        if (v) S.text(G, 370 + c * 22, 145.5, e.t8.nh[idx], 'svg-label small center mono');
      }
      S.text(G, 360, 178, key >= 0 ? 'in use for 10.1.' + (key & 255) + '.x' : (stale ? 'free (stale data left behind)' : 'free'), 'svg-label small muted');
      var cnt = diff ? 'last change: ' + CJ.fmt(diff.c24) + ' tbl24 + ' + CJ.fmt(diff.c8) + ' tbl8 entries written' : '';
      S.text(G, 360, 206, cnt, 'svg-label small');
      S.text(G, 360, 228, 'whole 10/8: 65,536 tbl24 entries are modelled exactly', 'svg-label small muted');
    }
    function opText(op) { return (op[0] === 'add' ? 'rte_fib_add(' : 'rte_fib_delete(') + u32ToIp(op[1]) + '/' + op[2] + (op[0] === 'add' ? ', nh ' + op[3] : '') + ')'; }
    function reset() {
      st = { eng: new Dir24(1), opIdx: 0, phase: 0, t: 0, diff: null };
      S.clear(svg);
      st.gTree = S.group(svg); st.gFib = S.group(svg);
      S.line(svg, 344, 10, 344, 290, 'svg-line', { style: 'stroke-dasharray:4 4' });
      drawTree(layoutTree(st.eng.rules), null); drawFib(null);
      out.innerHTML = 'Press Play. rte_fib_add()/rte_fib_delete() call the DIR24_8 modify callback, which keeps the RIB tree and the arrays in sync and rewrites only the array entries that change.';
      st.phase = -1;
    }
    function startPhase() {
      var op = OPS[st.opIdx], T, rules = st.eng.rules;
      if (st.phase === 0) {
        /* walk: highlight the path from the root to where the prefix lives */
        T = layoutTree(op[0] === 'add' ? rules.concat([{ ip: op[1], d: op[2], nh: op[3] }]) : rules);
        var node = T.nodes.filter(function (n) { return n.r.ip === op[1] && n.r.d === op[2]; })[0];
        var path = []; for (var n = node; n; n = n.parent) path.push(n);
        if (op[0] === 'add') {
          T = layoutTree(rules);
          var parent = null; path = [];
          T.nodes.forEach(function (m) {
            var mask = m.r.d === 0 ? 0 : (0xffffffff << (32 - m.r.d)) >>> 0;
            if (m.r.d < op[2] && ((op[1] & mask) >>> 0) === m.r.ip && (!parent || m.r.d > parent.r.d)) parent = m;
          });
          for (var q = parent; q; q = q.parent) path.push(q);
          var pp = parent ? nodeXY(parent, T) : { x: 170, y: 40 };
          drawTree(T, { path: path, ghost: { x: Math.min(Math.max(pp.x + 40, 50), 290), y: pp.y + 52 }, ghostLabel: u32ToIp(op[1]).replace(/(\.0)+$/, '') + '/' + op[2] });
          out.innerHTML = '<strong>' + opText(op) + '</strong>: rte_rib_insert() walks the tree to the covering prefix ' +
            (parent ? u32ToIp(parent.r.ip) + '/' + parent.r.d : '(none)') + '.';
        } else {
          drawTree(T, { node: node, path: path });
          out.innerHTML = '<strong>' + opText(op) + '</strong>: rte_rib_lookup_exact() finds the node; rte_rib_lookup_parent() gives the covering prefix ' +
            (node.parent && node.parent.r ? u32ToIp(node.parent.r.ip) + '/' + node.parent.r.d : '(none: entries become invalid)') + ', whose next hop will refill the freed entries.';
          if (node.parent && node.parent.r) drawTree(T, { node: node, path: path, parent: node.parent });
        }
      } else if (op[0] === 'add' ? st.phase === 1 : st.phase === 2) {
        /* RIB step: an add inserts the node BEFORE the arrays are written;
         * a delete removes it only AFTER modify_fib() succeeded */
        T = layoutTree(op[0] === 'add' ? rules.concat([{ ip: op[1], d: op[2], nh: op[3] }]) : rules);
        drawTree(T, null);
        out.innerHTML = op[0] === 'add' ?
          'dir24_8_modify(): rte_rib_insert() adds the node first (for a depth &gt; 24 it checked earlier that a tbl8 group can be reserved, else -ENOSPC). Next, modify_fib() writes the arrays; if that fails, the node is removed again.' :
          'Only now, after the arrays already point at the parent\'s next hop, rte_rib_remove() deletes the node from the RIB.';
      } else {
        st.diff = op[0] === 'add' ? st.eng.add(op[1], op[2], op[3]) : st.eng.del(op[1], op[2]);
        drawFib(st.diff);
        out.innerHTML = '<strong>' + opText(op) + '</strong>: modify_fib() rewrote ' + CJ.fmt(st.diff.c24) + ' tbl24 and ' + CJ.fmt(st.diff.c8) +
          ' tbl8 entries (outlined)' + (op[0] === 'del' ? ' with the parent\'s next hop, while the RIB node still exists' : '') + '. Lookups never touch the tree.';
      }
    }
    var anim = new CJ.Animator({
      root: root, autoplay: 'visible',
      onReset: reset,
      onFrame: function (dt) {
        st.t -= dt;
        if (st.t > 0) return;
        if (st.phase === -1) { st.phase = 0; }
        else if (st.phase < 2) st.phase++;
        else {
          st.phase = 0; st.opIdx++;
          if (st.opIdx >= OPS.length) { reset(); st.phase = 0; }
        }
        st.t = PHASE[st.phase];
        startPhase();
      }
    });
    return anim;
  }

  /* ======================================================================
   * 4. ACL trie walk: a byte-wise DFA over (proto, dst IP), lanes in lockstep
   * ==================================================================== */
  function aclWalk() {
    var root = document.getElementById('w-acl');
    if (!root) return;
    var svg = root.querySelector('svg'), out = root.querySelector('.w-out');
    var mat = root.querySelector('.acl-matrix');
    /* rules on 5 input bytes: proto, dst[0..3]. range per byte [lo,hi]. */
    function dst(a, b, c, d, len) {
      var r = [];
      var oct = [a, b, c, d];
      for (var i = 0; i < 4; i++) {
        var bits = Math.max(0, Math.min(8, len - 8 * i));
        var m = bits === 0 ? 0 : (0xff << (8 - bits)) & 0xff;
        r.push([oct[i] & m, (oct[i] & m) | (~m & 0xff)]);
      }
      return r;
    }
    var RULES = [
      { name: 'R1', cat: 0, prio: 30, res: 'DROP', cls: 'c4', b: [[6, 6]].concat(dst(10, 18, 1, 0, 24)) },
      { name: 'R2', cat: 0, prio: 10, res: 'ALLOW', cls: 'c2', b: [[0, 255]].concat(dst(10, 18, 0, 0, 16)) },
      { name: 'R3', cat: 1, prio: 20, res: 'VOICE', cls: 'c5', b: [[17, 17]].concat(dst(10, 18, 0, 0, 16)) },
      { name: 'R4', cat: 1, prio: 1, res: 'BEST-EFF', cls: 'c7', b: [[0, 255]].concat(dst(0, 0, 0, 0, 0)) }
    ];
    var LEVEL_NAME = ['proto', 'dst byte 0', 'dst byte 1', 'dst byte 2', 'dst byte 3'];
    /* build the DFA: node = (level, set of live rules) */
    var levels = [[{ set: [0, 1, 2, 3], edges: [] }]];
    for (var L = 0; L < 5; L++) {
      var next = [], keyMap = {};
      levels[L].forEach(function (node) {
        /* split 0..255 into ranges by rule boundaries */
        var cuts = [0, 256];
        node.set.forEach(function (ri) { var rg = RULES[ri].b[L]; cuts.push(rg[0], rg[1] + 1); });
        cuts = cuts.filter(function (v, i, a) { return a.indexOf(v) === i; }).sort(function (a, b) { return a - b; });
        for (var c = 0; c + 1 < cuts.length; c++) {
          var lo = cuts[c], hi = cuts[c + 1] - 1;
          var live = node.set.filter(function (ri) { var rg = RULES[ri].b[L]; return lo >= rg[0] && hi <= rg[1]; });
          var k = live.join(',');
          if (keyMap[k] === undefined) { keyMap[k] = next.length; next.push({ set: live, edges: [] }); }
          var tgt = keyMap[k];
          var ex = node.edges.filter(function (e) { return e.to === tgt; })[0];
          if (ex) ex.ranges.push([lo, hi]); else node.edges.push({ to: tgt, ranges: [[lo, hi]] });
        }
      });
      levels.push(next);
    }
    function resultOf(set) {
      var r = [null, null];
      set.forEach(function (ri) { var R = RULES[ri]; if (!r[R.cat] || R.prio > r[R.cat].prio) r[R.cat] = R; });
      return r;
    }
    function rangeLabel(rs) {
      if (rs.length === 1 && rs[0][0] === 0 && rs[0][1] === 255) return 'any';
      var tot = 0; rs.forEach(function (r) { tot += r[1] - r[0] + 1; });
      if (rs.length > 1 || tot > 128) return 'other';
      return rs.map(function (r) { return r[0] === r[1] ? r[0] : r[0] + '-' + r[1]; }).join(',');
    }
    var PKTS = [
      { d: 'tcp 10.18.1.7', b: [6, 10, 18, 1, 7] },
      { d: 'udp 10.18.0.9', b: [17, 10, 18, 0, 9] },
      { d: 'tcp 10.18.2.1', b: [6, 10, 18, 2, 1] },
      { d: 'udp 10.19.0.1', b: [17, 10, 19, 0, 1] },
      { d: 'icmp 10.18.1.3', b: [1, 10, 18, 1, 3] },
      { d: 'udp 10.18.1.50', b: [17, 10, 18, 1, 50] },
      { d: 'tcp 192.0.2.1', b: [6, 192, 0, 2, 1] },
      { d: 'udp 10.18.7.7', b: [17, 10, 18, 7, 7] }
    ];
    /* layout */
    /* x starts at 56 so the lane chips (drawn 28 px LEFT of a node) fit */
    var X = function (l) { return 56 + l * 116; };
    var pos = [];
    S.clear(svg);
    var gEdges = S.group(svg), gLabels = S.group(svg), gNodes = S.group(svg), gLanes = S.group(svg);
    levels.forEach(function (lv, l) {
      pos[l] = [];
      var n = lv.length;
      lv.forEach(function (node, i) { pos[l][i] = { x: X(l), y: 50 + (i + 0.5) * (200 / n) }; });
      if (l < 5) S.text(svg, X(l) + 60, 18, LEVEL_NAME[l], 'svg-label small center muted');
    });
    S.text(svg, X(5), 18, 'match', 'svg-label small center muted');
    var placed = [];   /* label boxes already drawn */
    levels.forEach(function (lv, l) {
      lv.forEach(function (node, i) {
        node.edges.forEach(function (e, k) {
          var a = pos[l][i], b = pos[l + 1][e.to];
          S.line(gEdges, a.x + 12, a.y, b.x - 12, b.y, 'svg-line');
          /* place each label at the first point along its edge where its
           * box does not overlap a label already placed (greedy), so the
           * labels of neighbouring edges do not collide; a halo in the
           * page background keeps them readable where they cross an edge */
          var txt = rangeLabel(e.ranges), w = txt.length * 7 + 4, best = null;
          [0.3, 0.5, 0.7, 0.2, 0.4, 0.6, 0.8].some(function (f) {
            var x = a.x + 12 + f * (b.x - a.x - 24), y = a.y + f * (b.y - a.y) - 5;
            var box = { x0: x - w / 2, x1: x + w / 2, y0: y - 8, y1: y + 6 };
            if (!best) best = box;
            var hit = placed.some(function (q) { return box.x0 < q.x1 && q.x0 < box.x1 && box.y0 < q.y1 && q.y0 < box.y1; });
            if (!hit) { best = box; return true; }
            return false;
          });
          placed.push(best);
          S.text(gLabels, (best.x0 + best.x1) / 2, best.y0 + 8, txt, 'svg-label small center mono',
            { style: 'paint-order:stroke;stroke:var(--surface);stroke-width:4px;stroke-linejoin:round' });
        });
        var isLeaf = l === 5;
        node.el = S.el('circle', { cx: pos[l][i].x, cy: pos[l][i].y, r: 11, 'class': 'svg-box ' + (isLeaf ? 'c2' : 'c7') }, gNodes);
        if (isLeaf) {
          var rr = resultOf(node.set);
          S.text(gNodes, pos[l][i].x + 16, pos[l][i].y + 4, (rr[0] ? rr[0].name : '-') + ' / ' + (rr[1] ? rr[1].name : '-'), 'svg-label small mono');
        }
      });
    });
    var st;
    var laneSel = root.querySelector('#acl-lanes');
    function lanes() { return +laneSel.value; }
    function renderMatrix() {
      var h = '<table class="compact"><thead><tr><th>packet</th><th>lane</th><th>cat 0 (firewall)</th><th>cat 1 (QoS)</th></tr></thead><tbody>';
      PKTS.forEach(function (p, i) {
        var r = st.res[i];
        h += '<tr><td class="mono">' + p.d + '</td><td>' + (r ? r.lane : '') + '</td>';
        for (var c = 0; c < 2; c++) {
          var R = r && r.r[c];
          h += '<td>' + (r ? (R ? '<span class="acl-chip ' + R.cls + '">' + R.res + ' (' + R.name + ')</span>' : '<span class="acl-chip">0: no match</span>') : '') + '</td>';
        }
        h += '</tr>';
      });
      mat.innerHTML = h + '</tbody></table>';
    }
    function reset() {
      S.clear(gLanes);
      st = { batch: 0, level: 0, t: 0.6, ticks: 0, trans: 0, res: [], pk: [] };
      levels.forEach(function (lv) { lv.forEach(function (n) { n.el.classList.remove('svg-highlight'); }); });
      loadBatch();
      renderMatrix();
    }
    function loadBatch() {
      S.clear(gLanes);
      st.pk = [];
      var L0 = lanes();
      for (var j = 0; j < L0; j++) {
        var pi = st.batch * L0 + j;
        if (pi >= PKTS.length) break;
        var p = S.packet(gLanes, pos[0][0].x, pos[0][0].y, 22, 14, ['c1', 'c2', 'c5', 'c4'][j % 4], String(pi + 1));
        st.pk.push({ i: pi, node: 0, el: p, lane: j, off: (j - (L0 - 1) / 2) * 6 });
        S.moveTo(p, pos[0][0].x - 28, pos[0][0].y + st.pk[st.pk.length - 1].off);
      }
      st.level = 0;
      updateOut();
    }
    function updateOut() {
      var L0 = lanes();
      out.innerHTML = 'Lanes: <strong>' + L0 + '</strong> (' + ({ 2: 'scalar', 4: 'SSE x4', 8: 'SSE x8 / AVX2 half', 16: 'AVX2 / AVX512x16', 32: 'AVX512x32' })[L0] + '). ' +
        'Batch ' + (st.batch + 1) + ' of ' + Math.ceil(PKTS.length / L0) + ', at level ' + st.level + ' (' + (LEVEL_NAME[st.level] || 'done') + '). ' +
        'Steps so far: <strong>' + st.ticks + '</strong>, transitions: ' + st.trans + '. ' +
        'All ' + PKTS.length + ' packets need ' + Math.ceil(PKTS.length / L0) * 5 + ' steps with ' + L0 + ' lanes.';
    }
    function step() {
      if (st.level >= 5) {
        st.batch++;
        if (st.batch * lanes() >= PKTS.length) { reset(); return; }
        loadBatch(); return;
      }
      var l = st.level;
      levels[l].forEach(function (n) { n.el.classList.remove('svg-highlight'); });
      st.pk.forEach(function (p) {
        var node = levels[l][p.node], byte = PKTS[p.i].b[l];
        var e = node.edges.filter(function (ed) { return ed.ranges.some(function (r) { return byte >= r[0] && byte <= r[1]; }); })[0];
        p.node = e.to; st.trans++;
        var to = pos[l + 1][p.node], from = { x: p.el._x, y: p.el._y };
        CJ.tween({ from: { x: from.x, y: from.y }, to: { x: to.x - 28, y: to.y + p.off }, duration: 450 / anim.speed,
          onUpdate: function (v) { S.moveTo(p.el, v.x, v.y); } });
        levels[l + 1][p.node].el.classList.add('svg-highlight');
      });
      st.ticks++; st.level++;
      if (st.level === 5) {
        st.pk.forEach(function (p) { st.res[p.i] = { lane: p.lane, r: resultOf(levels[5][p.node].set) }; });
        renderMatrix();
      }
      updateOut();
    }
    var anim = new CJ.Animator({
      root: root, autoplay: 'visible',
      onReset: function () { reset(); },
      onFrame: function (dt) { st.t -= dt; if (st.t <= 0) { st.t = 0.75; step(); } }
    });
    laneSel.addEventListener('change', function () { anim.reset(); });
    root.querySelector('#acl-step').addEventListener('click', function () { anim.pause(); step(); });
    return anim;
  }

  /* ======================================================================
   * 5. Memory footprint bars (numbers from code/expected_output.txt)
   * ==================================================================== */
  function memBars() {
    var root = document.getElementById('mem-bars');
    if (!root) return;
    var DATA = [
      ['LPM (256 tbl8 groups)', 64.3], ['LPM (65,536 tbl8 groups)', 128.0],
      ['FIB DIR24_8 1B (127 tbl8)', 16.2], ['FIB DIR24_8 2B (256 tbl8)', 32.3],
      ['FIB DIR24_8 4B (256 tbl8)', 64.4], ['FIB DIR24_8 8B (256 tbl8)', 128.7],
      ['LPM6 (65,536 tbl8 groups)', 129.1], ['FIB6 TRIE 4B (32,768 tbl8)', 96.3],
      ['ACL, 2000 rules (built)', 40.85], ['RIB (4096 nodes)', 0.3]
    ];
    var max = 130, h = '';
    DATA.forEach(function (d) {
      h += '<div class="bar-row"><span>' + d[0] + '</span><span class="bar-track"><span class="bar-fill" style="width:' +
        (100 * d[1] / max).toFixed(1) + '%"></span></span><span class="bar-val">' + d[1].toFixed(1) + '</span></div>';
    });
    root.innerHTML = h;
  }

  CJ.ready(function () {
    dirTour();
    dirPaint();
    ribFib();
    aclWalk();
    memBars();
  });
})();
