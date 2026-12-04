/* Chapter 24 widgets: split virtqueue stepper, packed virtqueue stepper,
 * vhost-user handshake + GPA->HVA translator, feature bitmap decoder and
 * the measured throughput chart. Plain ES5, no network, works from file://.
 * Numbers shown in the handshake, decoder and chart are taken from
 * code/expected_output.txt (real runs on the course machine). */
(function () {
  'use strict';
  var S, CJ;

  function txt(svg, x, y, s, cls) { return S.text(svg, x, y, s, cls || 'svg-label small mono'); }
  function hex(n) { return '0x' + n.toString(16); }

  /* ================================================================
   * 1. Split virtqueue: descriptor table, avail ring, used ring
   * ================================================================ */
  function splitWidget() {
    var root = document.getElementById('w-split');
    if (!root) return;
    var svg = root.querySelector('svg');
    var N = 8;
    var g = S.group(svg);
    // static frame
    S.text(g, 160, 18, 'Descriptor table (driver writes)', 'svg-label bold center');
    S.text(g, 450, 18, 'Avail ring (driver → device)', 'svg-label bold center');
    S.text(g, 650, 18, 'Used ring (device → driver)', 'svg-label bold center');
    var cols = ['id', 'addr (GPA)', 'len', 'flags', 'next'];
    var cx = [30, 95, 185, 230, 280];
    cols.forEach(function (c, i) { txt(g, cx[i], 40, c, 'svg-label small muted'); });
    var rows = [], av = [], us = [];
    for (var i = 0; i < N; i++) {
      var y = 48 + i * 26;
      var r = S.rect(g, 20, y, 280, 22, 'svg-slot');
      r.setAttribute('rx', 3);
      rows.push({
        rect: r,
        t: [txt(g, 30, y + 15, String(i)), txt(g, 95, y + 15, ''), txt(g, 185, y + 15, ''),
            txt(g, 230, y + 15, ''), txt(g, 280, y + 15, '')],
        pkt: txt(g, 304, y + 15, '', 'svg-label small bold')
      });
      var a = S.rect(g, 400, y, 100, 22, 'svg-slot'); a.setAttribute('rx', 3);
      av.push({ rect: a, slot: txt(g, 382, y + 15, '[' + i + ']', 'svg-label small muted'), v: txt(g, 440, y + 15, '') });
      var u = S.rect(g, 600, y, 100, 22, 'svg-slot'); u.setAttribute('rx', 3);
      us.push({ rect: u, slot: txt(g, 582, y + 15, '[' + i + ']', 'svg-label small muted'), v: txt(g, 615, y + 15, '') });
    }
    var availIdx = txt(g, 382, 270, '', 'svg-label small mono bold');
    var usedIdx = txt(g, 582, 270, '', 'svg-label small mono bold');
    // driver/device boxes
    var drv = S.box(g, 20, 290, 330, 52, '', 'c1');
    var dev = S.box(g, 400, 290, 320, 52, '', 'c6');
    drv.label.setAttribute('class', 'svg-label center small');
    dev.label.setAttribute('class', 'svg-label center small');
    var drvT = txt(g, 185, 330, '', 'svg-label center small mono');
    var devT = txt(g, 560, 330, '', 'svg-label center small mono');
    drv.label.setAttribute('y', 306); dev.label.setAttribute('y', 306);
    drv.label.textContent = 'Driver: virtio PMD (guest / virtio_user)';
    dev.label.textContent = 'Device: vhost back-end (host)';
    var kick = S.arrow(g, 352, 304, 396, 304, 'c3'); kick.classList.add('svg-fade');
    var kickT = txt(g, 374, 296, 'kick', 'svg-label center small bold');
    var irq = S.arrow(g, 396, 328, 352, 328, 'c5'); irq.classList.add('svg-fade');
    var irqT = txt(g, 374, 346, 'call', 'svg-label center small bold');

    function fresh() {
      var d = [];
      for (var i = 0; i < N; i++) d.push({ addr: '', len: '', flags: '', next: '', st: 'free', p: '' });
      return { d: d, avail: [], aidx: 0, used: [], uidx: 0, lastUsed: 0, lastAvail: 0,
               kick: false, irq: false, hl: {}, freeHead: 0 };
    }
    function render(s) {
      for (var i = 0; i < N; i++) {
        var row = rows[i], d = s.d[i];
        row.t[1].textContent = d.addr; row.t[2].textContent = d.len;
        row.t[3].textContent = d.flags; row.t[4].textContent = d.next;
        row.pkt.textContent = d.p;
        var cls = 'svg-slot';
        if (d.st === 'posted') cls = 'svg-box c3';
        else if (d.st === 'device') cls = 'svg-box c6';
        else if (d.st === 'used') cls = 'svg-box c2';
        row.rect.setAttribute('class', cls + (s.hl['d' + i] ? ' svg-highlight' : ''));
        var a = s.avail[i], u = s.used[i];
        av[i].v.textContent = a === undefined ? '' : 'desc ' + a;
        av[i].rect.setAttribute('class', (a === undefined ? 'svg-slot' : 'svg-box c3') + (s.hl['a' + i] ? ' svg-highlight' : ''));
        us[i].v.textContent = u === undefined ? '' : '{id ' + u.id + ', len ' + u.len + '}';
        us[i].rect.setAttribute('class', (u === undefined ? 'svg-slot' : 'svg-box c2') + (s.hl['u' + i] ? ' svg-highlight' : ''));
      }
      availIdx.textContent = 'avail.idx = ' + s.aidx + '  (next slot ' + (s.aidx & (N - 1)) + ')';
      usedIdx.textContent = 'used.idx = ' + s.uidx + '  (next slot ' + (s.uidx & (N - 1)) + ')';
      drvT.textContent = 'last_used_idx = ' + s.lastUsed + '   free descs = ' + s.d.filter(function (x) { return x.st === 'free'; }).length;
      devT.textContent = 'last_avail_idx = ' + s.lastAvail;
      kick.style.opacity = s.kick ? 1 : 0.12; kickT.style.opacity = s.kick ? 1 : 0.3;
      irq.style.opacity = s.irq ? 1 : 0.12; irqT.style.opacity = s.irq ? 1 : 0.3;
    }
    // primitive operations on the state
    function fill(s, id, name) {
      var d = s.d[id];
      d.addr = hex(0x100400000 + id * 0x800); d.len = '76'; d.flags = '0'; d.next = '-';
      d.st = 'posted'; d.p = name; s.hl['d' + id] = 1;
    }
    function publish(s, id) { s.avail[s.aidx & (N - 1)] = id; s.hl['a' + (s.aidx & (N - 1))] = 1; s.aidx++; }
    function devConsume(s) {
      var slot = s.lastAvail & (N - 1), id = s.avail[slot];
      s.d[id].st = 'device'; s.hl['d' + id] = 1; s.hl['a' + slot] = 1; s.lastAvail++;
      return id;
    }
    function devUsed(s, id) {
      var slot = s.uidx & (N - 1);
      s.used[slot] = { id: id, len: 0 }; s.d[id].st = 'used'; s.hl['u' + slot] = 1; s.uidx++;
    }
    function reclaim(s) {
      var slot = s.lastUsed & (N - 1), id = s.used[slot].id;
      s.d[id] = { addr: '', len: '', flags: '', next: '', st: 'free', p: '' }; s.hl['d' + id] = 1; s.lastUsed++;
    }
    function clearHl(s) { s.hl = {}; s.kick = false; s.irq = false; }

    new CJ.Stepper(root, {
      reset: function (ctx) { ctx.data.s = fresh(); },
      onStep: function (i, ctx) { render(ctx.data.s); },
      steps: [
        { caption: 'Start. The driver owns all 8 descriptors. <code>avail.idx</code> = <code>used.idx</code> = 0. All three structures sit in <em>guest</em> memory, which the device can read and write too.' },
        { caption: 'The driver puts packet A in a buffer and fills <b>descriptor 0</b>: guest-physical address, length 76 (12-byte <code>virtio_net_hdr</code> + 64-byte frame), flags 0 (no NEXT, no WRITE: the device only reads it).',
          run: function (ctx) { var s = ctx.data.s; clearHl(s); fill(s, 0, 'A'); } },
        { caption: 'It writes the head descriptor id into <code>avail.ring[0]</code>, then (after a write barrier) bumps <code>avail.idx</code> to 1. The barrier matters: the device must never see the new index before the ring entry.',
          run: function (ctx) { var s = ctx.data.s; clearHl(s); publish(s, 0); },
          predict: { question: 'What could go wrong if the driver wrote <code>avail.idx = 1</code> <em>before</em> <code>avail.ring[0]</code>?',
            options: ['Nothing: the device reads both at once', 'The device could read a stale ring entry and process the wrong descriptor', 'The kick would be lost'],
            answer: 1, explain: 'The index is the "publish" signal. A device polling on another core can read the new index, then the old ring slot. Hence the store-store barrier (on x86 stores are not reordered with other stores, so a compiler barrier is enough: <code>vq_update_avail_idx()</code> in drivers/net/virtio/virtqueue.h uses <code>rte_io_wmb()</code>, which is exactly that on x86, or a release store).' } },
        { caption: '<b>Kick</b>: the driver notifies the device by writing the kick eventfd it gave the back-end in <code>VHOST_USER_SET_VRING_KICK</code>. A polling DPDK back-end sets <code>VRING_USED_F_NO_NOTIFY</code> so the PMD can skip this syscall.',
          run: function (ctx) { var s = ctx.data.s; clearHl(s); s.kick = true; } },
        { caption: 'Device: <code>avail.idx</code> (1) differs from its private <code>last_avail_idx</code> (0), so it reads <code>avail.ring[0]</code> = desc 0, translates the guest-physical address to its own virtual address, and copies 76 bytes out.',
          run: function (ctx) { var s = ctx.data.s; clearHl(s); devConsume(s); } },
        { caption: 'Device writes <code>used.ring[0] = {id 0, len 0}</code> (len counts bytes the device <em>wrote</em>: 0 for a TX buffer), bumps <code>used.idx</code>, and may signal the call eventfd unless the driver set <code>VRING_AVAIL_F_NO_INTERRUPT</code> (a polling PMD does).',
          run: function (ctx) { var s = ctx.data.s; clearHl(s); devUsed(s, 0); s.irq = true; } },
        { caption: 'Driver: <code>used.idx</code> (1) differs from <code>last_used_idx</code> (0), so descriptor 0 goes back to the free list and the mbuf is freed. One packet took 5 shared-memory writes in 3 different structures.',
          run: function (ctx) { var s = ctx.data.s; clearHl(s); reclaim(s); } },
        { caption: 'Batching: packets B, C and D fill descriptors 1-3 and ring slots 1-3; <b>one</b> barrier and <b>one</b> <code>avail.idx</code> store publish all three.',
          run: function (ctx) { var s = ctx.data.s; clearHl(s); fill(s, 1, 'B'); fill(s, 2, 'C'); fill(s, 3, 'D'); publish(s, 1); publish(s, 2); publish(s, 3); s.kick = true; },
          predict: { question: 'How many kicks does a batch of 3 packets need?', options: ['3, one per packet', 'At most 1 (0 when the device polls)', '1 per descriptor table cache line'],
            answer: 1, explain: 'One notification covers everything published up to <code>avail.idx</code>. Batching amortizes both the barrier and the notification: the same reason DPDK has burst APIs.' } },
        { caption: 'The device drains all three in one pass and returns them in order (<code>VIRTIO_F_IN_ORDER</code> lets the driver reclaim a batch without reading every used entry).',
          run: function (ctx) { var s = ctx.data.s; clearHl(s); for (var k = 0; k < 3; k++) devUsed(s, devConsume(s)); for (k = 0; k < 3; k++) reclaim(s); } },
        { caption: 'Indexes are free-running 16-bit counters; the slot is <code>idx &amp; (N-1)</code>. After 5 more round trips <code>avail.idx</code> is 9.',
          run: function (ctx) { var s = ctx.data.s; clearHl(s);
            for (var k = 0; k < 5; k++) { var id = s.d.findIndex(function (x) { return x.st === 'free'; }); fill(s, id, 'EFGHI'.charAt(k)); publish(s, id); devUsed(s, devConsume(s)); reclaim(s); }
            clearHl(s); } },
        { caption: 'Packet J is published in slot <code>9 &amp; 7 = 1</code>. Nothing is ever "reset to 0"; wrap-around is free because N is a power of 2 and the index is 16 bits.',
          run: function (ctx) { var s = ctx.data.s; clearHl(s); var id = s.d.findIndex(function (x) { return x.st === 'free'; }); fill(s, id, 'J'); publish(s, id); },
          predict: { question: 'With <code>avail.idx = 9</code> and 8 slots, which <code>avail.ring</code> slot does packet J use?', options: ['slot 9 (out of range: error)', 'slot 1', 'slot 0, the ring restarts'],
            answer: 1, explain: '9 &amp; 7 = 1. The device compares indexes, never slots, so it can tell a full ring (idx difference 8) from an empty one (difference 0).' } }
      ]
    });
  }

  /* ================================================================
   * 2. Packed virtqueue: one ring, AVAIL/USED bits, wrap counters
   * ================================================================ */
  function packedWidget() {
    var root = document.getElementById('w-packed');
    if (!root) return;
    var svg = root.querySelector('svg');
    var N = 8, W = 80, X0 = 30;
    var g = S.group(svg);
    S.text(g, 360, 18, 'One descriptor ring, written in place by both sides', 'svg-label bold center');
    var cells = [];
    for (var i = 0; i < N; i++) {
      var x = X0 + i * W;
      var r = S.rect(g, x, 40, W - 8, 92, 'svg-slot'); r.setAttribute('rx', 4);
      cells.push({
        rect: r,
        idx: txt(g, x + 36, 54, 'desc ' + i, 'svg-label center small muted'),
        id: txt(g, x + 36, 74, '', 'svg-label center small mono'),
        a: txt(g, x + 36, 94, '', 'svg-label center mono'),
        u: txt(g, x + 36, 114, '', 'svg-label center mono'),
        st: txt(g, x + 36, 146, '', 'svg-label center small bold')
      });
    }
    var drvPtr = S.path(g, 'M0,0', 'svg-arrow c1');
    var devPtr = S.path(g, 'M0,0', 'svg-arrow c6');
    var drvLbl = txt(g, 0, 0, 'drv', 'svg-label center small bold');
    var devLbl = txt(g, 0, 0, 'dev', 'svg-label center small bold');
    var drvBox = S.box(g, 30, 218, 300, 64, '', 'c1');
    var devBox = S.box(g, 390, 218, 300, 64, '', 'c6');
    drvBox.label.setAttribute('y', 235); devBox.label.setAttribute('y', 235);
    drvBox.label.textContent = 'Driver (virtio PMD)'; devBox.label.textContent = 'Device (vhost)';
    var drvT = txt(g, 180, 255, '', 'svg-label center small mono');
    var drvT2 = txt(g, 180, 272, '', 'svg-label center small mono');
    var devT = txt(g, 540, 255, '', 'svg-label center small mono');
    var devT2 = txt(g, 540, 272, '', 'svg-label center small mono');
    var stats = document.getElementById('packed-stats');

    function fresh() {
      var d = [];
      for (var i = 0; i < N; i++) d.push({ id: '', A: 0, U: 0, hl: 0 });
      return { d: d, drvNext: 0, drvWrap: 1, usedNext: 0, usedWrap: 1, devNext: 0, devWrap: 1,
               posted: 0, done: 0, splitWrites: 0, packedWrites: 0, nextId: 0 };
    }
    function state(s, i) {
      var d = s.d[i];
      // available to the device: AVAIL == device wrap and USED != device wrap
      if (d.A !== d.U) return 'avail';
      if (d.id !== '' && d.A === d.U && d.pending) return 'used';
      return 'free';
    }
    function render(s) {
      for (var i = 0; i < N; i++) {
        var d = s.d[i], c = cells[i], st = state(s, i);
        c.id.textContent = d.id === '' ? 'id -' : 'id ' + d.id;
        c.a.textContent = 'AVAIL=' + d.A; c.u.textContent = 'USED=' + d.U;
        c.st.textContent = st === 'avail' ? 'available' : st === 'used' ? 'used' : '';
        var cls = st === 'avail' ? 'svg-box c3' : st === 'used' ? 'svg-box c2' : 'svg-slot';
        c.rect.setAttribute('class', cls + (d.hl ? ' svg-highlight' : ''));
      }
      function ptr(path, lbl, idx, dx) {
        var x = X0 + idx * W + 36 + dx;
        path.setAttribute('d', 'M' + x + ',192 L' + x + ',158');
        lbl.setAttribute('x', x); lbl.setAttribute('y', 206);
      }
      ptr(drvPtr, drvLbl, s.drvNext, -14);
      ptr(devPtr, devLbl, s.devNext, 14);
      drvT.textContent = 'avail_wrap_counter = ' + s.drvWrap + '   next = ' + s.drvNext;
      drvT2.textContent = 'used_wrap_counter = ' + s.usedWrap + '   reclaim at ' + s.usedNext;
      devT.textContent = 'wrap_counter = ' + s.devWrap + '   next = ' + s.devNext;
      devT2.textContent = 'available if AVAIL=' + s.devWrap + ' and USED=' + (1 - s.devWrap);
      if (stats) stats.innerHTML =
        '<div class="stat"><div class="stat-label">packets posted</div><div class="stat-value">' + s.posted + '</div></div>' +
        '<div class="stat"><div class="stat-label">split: structures written</div><div class="stat-value">' + s.splitWrites + '</div></div>' +
        '<div class="stat"><div class="stat-label">packed: structures written</div><div class="stat-value">' + s.packedWrites + '</div></div>';
    }
    function clr(s) { s.d.forEach(function (d) { d.hl = 0; }); }
    function post(s, n) {
      for (var k = 0; k < n; k++) {
        var d = s.d[s.drvNext];
        d.id = s.nextId++ % 100; d.A = s.drvWrap; d.U = 1 - s.drvWrap; d.hl = 1; d.pending = true;
        s.posted++;
        s.splitWrites += 2;   // desc table entry + avail.ring entry
        s.packedWrites += 1;  // the descriptor itself
        if (++s.drvNext === N) { s.drvNext = 0; s.drvWrap ^= 1; }
      }
      s.splitWrites += 1;     // one avail.idx store per batch (packed: none)
    }
    function consume(s, n) {
      for (var k = 0; k < n; k++) {
        var d = s.d[s.devNext];
        if (!(d.A === s.devWrap && d.U !== s.devWrap)) break;   // not available
        d.U = s.devWrap; d.A = s.devWrap; d.hl = 1;              // mark used in place
        s.splitWrites += 1;   // used.ring entry
        s.packedWrites += 1;  // same descriptor, written back
        if (++s.devNext === N) { s.devNext = 0; s.devWrap ^= 1; }
      }
      s.splitWrites += 1;     // one used.idx store per batch
    }
    function reclaim(s, n) {
      for (var k = 0; k < n; k++) {
        var d = s.d[s.usedNext];
        if (!(d.A === s.usedWrap && d.U === s.usedWrap && d.pending)) break;
        d.pending = false; d.hl = 1;
        if (++s.usedNext === N) { s.usedNext = 0; s.usedWrap ^= 1; }
      }
    }
    new CJ.Stepper(root, {
      interval: 2200,
      reset: function (ctx) { ctx.data.s = fresh(); },
      onStep: function (i, ctx) { render(ctx.data.s); },
      steps: [
        { caption: 'Start: all flags 0, every wrap counter 1. A descriptor with AVAIL=USED=0 looks "used in lap 0", so the device ignores it.' },
        { caption: 'Driver posts 3 descriptors: it writes buffer address, length, id and then the flags <code>AVAIL=1, USED=0</code> (AVAIL = its wrap counter, USED = the inverse). The flags store is the publish signal; there is no separate index.',
          run: function (ctx) { var s = ctx.data.s; clr(s); post(s, 3); } },
        { caption: 'Device polls the descriptor at its own position: AVAIL=1=its wrap counter and USED=0 &ne; wrap, so it is available. It processes two and writes each back <em>in place</em> with <code>AVAIL=USED=1</code>.',
          run: function (ctx) { var s = ctx.data.s; clr(s); consume(s, 2); } },
        { caption: 'Driver reclaims what it sees used (AVAIL=USED=its used wrap counter). Note what was touched: only the descriptors themselves, which share cache lines (4 &times; 16-byte descriptors per 64-byte line).',
          run: function (ctx) { var s = ctx.data.s; clr(s); reclaim(s, 2); } },
        { caption: 'Driver posts 5 more: slots 3..7. Its position reaches 8 = N, wraps to 0, and its <b>avail wrap counter flips to 0</b>.',
          run: function (ctx) { var s = ctx.data.s; clr(s); post(s, 5); } },
        { caption: 'Driver posts 2 more, into slots 0 and 1, on its second lap.',
          run: function (ctx) { var s = ctx.data.s; clr(s); post(s, 2); },
          predict: { question: 'Slot 0 is reused on the driver\'s second lap (wrap counter now 0). Which flags does the driver write?', options: ['AVAIL=1, USED=0 (same as lap 1)', 'AVAIL=0, USED=1', 'AVAIL=0, USED=0'], answer: 1,
            explain: 'AVAIL = wrap counter (0), USED = its inverse (1). The pattern 0/1 can only mean "available in lap 0", so the device never confuses it with the stale 1/1 left from lap 1. That is the whole trick: the wrap counter replaces the index.' } },
        { caption: 'Device drains slots 3..7, wraps (its counter flips to 0) and continues with slots 0 and 1, now looking for <code>AVAIL=0, USED=1</code>.',
          run: function (ctx) { var s = ctx.data.s; clr(s); consume(s, 8); } },
        { caption: 'Driver reclaims everything; its used wrap counter also flips. Compare the counters: the split ring needed index stores plus separate avail and used ring entries; the packed ring wrote only descriptors.',
          run: function (ctx) { var s = ctx.data.s; clr(s); reclaim(s, 8); } }
      ]
    });
  }

  /* ================================================================
   * 3. vhost-user handshake timeline + GPA -> HVA translator
   * ================================================================ */
  // sequence copied from code/expected_output.txt, section 1; the region
  // values come from perf_data.js, generated from the same captured log
  var REGION = window.CH24_REGION || { gpa: 0x100338000, size: 0x10000000, hva: 0x7fcdc0000000 };
  var HS = [
    ['connect()', 'new vhost user connection; vid allocated', 'conn'],
    ['VHOST_USER_SET_OWNER', 'this front-end now owns the device', ''],
    ['VHOST_USER_GET_FEATURES', 'back-end replies with the virtio feature bits it offers', 'reply'],
    ['VHOST_USER_GET_PROTOCOL_FEATURES', 'which vhost-user protocol extensions exist', 'reply'],
    ['VHOST_USER_SET_PROTOCOL_FEATURES', 'negotiated Vhost-user protocol features: 0x10009 (MQ, REPLY_ACK, STATUS)', ''],
    ['VHOST_USER_SET_VRING_CALL ×2', 'one eventfd per ring for device → driver interrupts (fd via SCM_RIGHTS)', 'fd'],
    ['VHOST_USER_SET_FEATURES', 'negotiated Virtio features: 0x950008000', ''],
    ['VHOST_USER_SET_STATUS 0x0b', 'ACKNOWLEDGE | DRIVER | FEATURES_OK', ''],
    ['VHOST_USER_GET_STATUS', 'front-end checks FEATURES_OK stuck', 'reply'],
    ['VHOST_USER_SET_MEM_TABLE', 'region fd (SCM_RIGHTS), size ' + hex(REGION.size) + ', GPA ' + hex(REGION.gpa) + ' → back-end mmap()s it at ' + hex(REGION.hva), 'fd mem'],
    ['SET_VRING_NUM / BASE / ADDR / KICK (ring 0)', 'size 256, start index 0, ring addresses, kick eventfd', 'fd'],
    ['SET_VRING_NUM / BASE / ADDR / KICK (ring 1)', 'same for the guest TX ring', 'fd'],
    ['VHOST_USER_SET_VRING_ENABLE ×2', 'set queue enable: 1 to qp idx 0 and 1 (vring_state_changed)', ''],
    ['VHOST_USER_SET_STATUS 0x0f', 'DRIVER_OK: "virtio is now ready for processing" → new_device(vid)', 'ready']
  ];

  function handshakeWidget() {
    var root = document.getElementById('w-handshake');
    if (!root) return;
    var svg = root.querySelector('svg');
    var g = S.group(svg);
    var L = 120, R = 600, top = 50, dy = 22;
    S.box(g, L - 100, 8, 200, 30, 'front-end: virtio_user', 'c1');
    S.box(g, R - 100, 8, 200, 30, 'back-end: librte_vhost', 'c6');
    S.line(g, L, 38, L, top + HS.length * dy + 10).setAttribute('class', 'svg-line dashed');
    S.line(g, R, 38, R, top + HS.length * dy + 10).setAttribute('class', 'svg-line dashed');
    var items = HS.map(function (h, i) {
      var y = top + i * dy + 8;
      var grp = S.group(g, 'svg-fade');
      var a = h[2].indexOf('reply') >= 0 ? S.arrow(grp, L + 4, y, R - 6, y, 'c1') : S.arrow(grp, L + 4, y, R - 6, y, h[2].indexOf('fd') >= 0 ? 'c3' : 'c1');
      var t = S.text(grp, (L + R) / 2, y - 9, h[0], 'svg-label center small mono');
      var icon = null;
      if (h[2].indexOf('fd') >= 0) icon = S.text(grp, R + 14, y + 4, 'fd', 'svg-label small bold');
      if (h[2].indexOf('reply') >= 0) S.arrow(grp, R - 4, y + 4, L + 6, y + 4, 'c6').classList.add('dashed');
      grp.style.opacity = 0.15;
      return { g: grp, t: t, a: a, icon: icon };
    });
    var mem = S.group(g, 'svg-fade');
    S.rect(mem, R - 60, top + HS.length * dy + 14, 160, 26, 'svg-box c2');
    S.text(mem, R + 20, top + HS.length * dy + 28, 'guest memory mmap()ed', 'svg-label center small');
    mem.style.opacity = 0;
    var cap = document.getElementById('hs-detail');
    new CJ.Stepper(root, {
      interval: 1400,
      reset: function () {
        items.forEach(function (it) { it.g.style.opacity = 0.15; it.t.classList.remove('bold'); });
        mem.style.opacity = 0;
      },
      onStep: function (i) {
        items.forEach(function (it, k) { it.g.style.opacity = k < i ? 0.55 : k === i ? 1 : 0.15; it.t.classList.toggle('bold', k === i); });
        mem.style.opacity = i >= 9 ? 1 : 0;
        if (cap) cap.textContent = HS[i][1];
      },
      steps: HS.map(function (h, i) {
        var st = { caption: '<code>' + h[0] + '</code>: ' + h[1] };
        if (i === 9) st.predict = {
          question: 'The front-end is a separate process. How can the back-end read packet buffers that live in the front-end\'s memory?',
          options: ['It copies them over the unix socket', 'The front-end passes a file descriptor of its memory (SCM_RIGHTS) and the back-end mmap()s it', 'Through /dev/mem'],
          answer: 1, explain: 'SET_MEM_TABLE carries one fd per memory region in the socket\'s ancillary data. With --no-huge the EAL backs memory with a memfd, so this works without hugepages in 26.11.' };
        return st;
      })
    });

    // translator: values from the captured SET_MEM_TABLE
    var REG = REGION;
    var inp = document.getElementById('gpa-in'), out = document.getElementById('gpa-out');
    if (!inp || !out) return;
    function tr() {
      var s = (inp.value || '').trim();
      var v = parseInt(s, 16);
      if (isNaN(v)) { out.innerHTML = '<span class="err">not a hex number</span>'; return; }
      if (v < REG.gpa || v >= REG.gpa + REG.size) {
        out.innerHTML = 'GPA ' + hex(v) + ' is outside region 0 [' + hex(REG.gpa) + ', ' + hex(REG.gpa + REG.size) + ') &rarr; <span class="err">no mapping: vhost logs an error and drops the descriptor</span>';
        return;
      }
      var off = v - REG.gpa;
      out.innerHTML = 'offset = GPA &minus; guest_phys_addr = ' + hex(v) + ' &minus; ' + hex(REG.gpa) + ' = <b>' + hex(off) + '</b><br>' +
        'HVA = host_user_addr + offset = ' + hex(REG.hva) + ' + ' + hex(off) + ' = <b class="ok">' + hex(REG.hva + off) + '</b>';
    }
    inp.addEventListener('input', tr);
    // example buttons carry an offset relative to the captured region start
    CJ.$$('#w-handshake [data-gpa-off]').forEach(function (b) {
      var off = parseInt(b.getAttribute('data-gpa-off'), 16);
      b.addEventListener('click', function () { inp.value = hex(REG.gpa + off); tr(); });
    });
    inp.value = hex(REG.gpa + 0x2a40);
    tr();
  }

  /* ================================================================
   * 4. Feature bitmap decoder
   * ================================================================ */
  var FEAT = {
    0: 'NET_F_CSUM', 1: 'NET_F_GUEST_CSUM', 2: 'NET_F_CTRL_GUEST_OFFLOADS', 3: 'NET_F_MTU', 5: 'NET_F_MAC', 6: 'NET_F_GSO',
    7: 'NET_F_GUEST_TSO4', 8: 'NET_F_GUEST_TSO6', 9: 'NET_F_GUEST_ECN', 10: 'NET_F_GUEST_UFO', 11: 'NET_F_HOST_TSO4',
    12: 'NET_F_HOST_TSO6', 13: 'NET_F_HOST_ECN', 14: 'NET_F_HOST_UFO', 15: 'NET_F_MRG_RXBUF', 16: 'NET_F_STATUS',
    17: 'NET_F_CTRL_VQ', 18: 'NET_F_CTRL_RX', 19: 'NET_F_CTRL_VLAN', 20: 'NET_F_CTRL_RX_EXTRA', 21: 'NET_F_GUEST_ANNOUNCE',
    22: 'NET_F_MQ', 23: 'NET_F_CTRL_MAC_ADDR', 24: 'F_NOTIFY_ON_EMPTY', 26: 'VHOST_F_LOG_ALL', 27: 'F_ANY_LAYOUT',
    28: 'RING_F_INDIRECT_DESC', 29: 'RING_F_EVENT_IDX', 30: 'VHOST_USER_F_PROTOCOL_FEATURES', 32: 'F_VERSION_1',
    33: 'F_IOMMU_PLATFORM', 34: 'F_RING_PACKED', 35: 'F_IN_ORDER', 36: 'F_ORDER_PLATFORM', 37: 'F_SR_IOV',
    38: 'F_NOTIFICATION_DATA', 54: 'NET_F_GUEST_USO4', 55: 'NET_F_GUEST_USO6', 56: 'NET_F_HOST_USO',
    57: 'NET_F_HASH_REPORT', 60: 'NET_F_RSS', 61: 'NET_F_RSC_EXT', 62: 'NET_F_STANDBY', 63: 'NET_F_SPEED_DUPLEX'
  };
  function parseMask(s) {
    s = (s || '').trim().toLowerCase().replace(/^0x/, '');
    if (!/^[0-9a-f]{1,16}$/.test(s)) return null;
    var hi = s.length > 8 ? parseInt(s.slice(0, s.length - 8), 16) : 0;
    var lo = parseInt(s.slice(-8), 16);
    return [hi >>> 0, lo >>> 0];
  }
  function bit(m, b) { return b < 32 ? (m[1] >>> b) & 1 : (m[0] >>> (b - 32)) & 1; }
  function setBit(m, b, v) {
    var r = [m[0], m[1]];
    if (b < 32) r[1] = v ? (r[1] | (1 << b)) >>> 0 : (r[1] & ~(1 << b)) >>> 0;
    else r[0] = v ? (r[0] | (1 << (b - 32))) >>> 0 : (r[0] & ~(1 << (b - 32))) >>> 0;
    return r;
  }
  function fmt(m) {
    var lo = m[1].toString(16);
    if (!m[0]) return '0x' + lo;
    while (lo.length < 8) lo = '0' + lo;
    return '0x' + m[0].toString(16) + lo;
  }
  function featureWidget() {
    var root = document.getElementById('w-features');
    if (!root) return;
    var svg = root.querySelector('svg');
    var devIn = document.getElementById('f-dev'), drvIn = document.getElementById('f-drv');
    var outEl = document.getElementById('f-out'), listEl = document.getElementById('f-list');
    var g = S.group(svg), cells = [];
    var CW = 44, CH = 34, X0 = 30, Y0 = 26;
    for (var r = 0; r < 4; r++) txt(g, 4, Y0 + r * (CH + 22) + 22, (63 - r * 16) + '', 'svg-label small muted');
    for (var b = 63; b >= 0; b--) {
      var pos = 63 - b, row = Math.floor(pos / 16), col = pos % 16;
      var x = X0 + col * CW, y = Y0 + row * (CH + 22);
      var rect = S.rect(g, x, y, CW - 4, CH, 'svg-slot'); rect.setAttribute('rx', 3);
      rect.style.cursor = 'pointer';
      var t = txt(g, x + (CW - 4) / 2, y + CH / 2, String(b), 'svg-label center small mono');
      t.style.pointerEvents = 'none';
      var nm = txt(g, x + (CW - 4) / 2, y + CH + 10, FEAT[b] ? FEAT[b].replace(/^(NET_F_|F_|RING_F_|VHOST_USER_F_|VHOST_F_)/, '').slice(0, 7) : '', 'svg-label center small muted');
      nm.style.fontSize = '8px';
      var title = document.createElementNS('http://www.w3.org/2000/svg', 'title');
      title.textContent = 'bit ' + b + (FEAT[b] ? ': ' + FEAT[b] : '');
      rect.appendChild(title);
      (function (bb) { rect.addEventListener('click', function () { toggle(bb); }); })(b);
      cells[b] = rect;
    }
    function toggle(b) {
      var d = parseMask(drvIn.value) || [0, 0];
      drvIn.value = fmt(setBit(d, b, !bit(d, b)));
      update();
    }
    function update() {
      var dev = parseMask(devIn.value), drv = parseMask(drvIn.value);
      devIn.classList.toggle('bad', !dev); drvIn.classList.toggle('bad', !drv);
      if (!dev || !drv) { outEl.innerHTML = '<span class="err">enter up to 16 hex digits</span>'; return; }
      var neg = [(dev[0] & drv[0]) >>> 0, (dev[1] & drv[1]) >>> 0];
      var rows = [], nOnlyDev = 0, nOnlyDrv = 0;
      for (var b = 0; b < 64; b++) {
        var a = bit(dev, b), c = bit(drv, b), cls = 'svg-slot';
        if (a && c) cls = 'svg-box c2';
        else if (a) { cls = 'svg-box c6'; nOnlyDev++; }
        else if (c) { cls = 'svg-box c4'; nOnlyDrv++; }
        cells[b].setAttribute('class', cls);
        if (a && c) rows.push('<li><code>bit ' + b + '</code> ' + (FEAT[b] ? 'VIRTIO_' + FEAT[b] : '(unnamed)') + '</li>');
      }
      var withProto = bit(dev, 30) ? setBit(neg, 30, 1) : neg;
      outEl.innerHTML = 'negotiated = device &amp; driver = <b class="mono">' + fmt(neg) + '</b>' +
        (bit(dev, 30) && !bit(drv, 30) ? ' &nbsp;(+ bit 30 set by the vhost-user front-end &rarr; <b class="mono">' + fmt(withProto) + '</b>, the value vhost logs)' : '') +
        '<br><span class="muted">' + nOnlyDev + ' bits offered but not wanted, ' + nOnlyDrv + ' wanted but not offered (they will be dropped)</span>';
      listEl.innerHTML = rows.join('') || '<li>none</li>';
      listEl.querySelectorAll('li').forEach(function (li) {
        li.innerHTML = li.innerHTML.replace('VIRTIO_VHOST', 'VHOST');
      });
    }
    devIn.addEventListener('input', update); drvIn.addEventListener('input', update);
    CJ.$$('#w-features [data-drv]').forEach(function (b) {
      b.addEventListener('click', function () { drvIn.value = b.getAttribute('data-drv'); if (b.getAttribute('data-dev')) devIn.value = b.getAttribute('data-dev'); update(); });
    });
    update();
  }

  /* ================================================================
   * 5. Measured throughput chart (median of 5, min..max whiskers)
   * ================================================================ */
  function chart() {
    var svg = document.getElementById('perf-chart');
    if (!svg || !window.CH24_PERF) return;
    var data = window.CH24_PERF, g = S.group(svg);
    var X0 = 300, X1 = 700, max = 0;
    data.forEach(function (d) { max = Math.max(max, d.max); });
    max = Math.ceil(max / 5) * 5;
    var H = 26;
    for (var v = 0; v <= max; v += 5) {
      var x = X0 + (X1 - X0) * v / max;
      S.line(g, x, 14, x, 20 + data.length * H).setAttribute('class', 'svg-grid');
      txt(g, x, 32 + data.length * H, v + '', 'svg-label center small muted');
    }
    txt(g, (X0 + X1) / 2, 50 + data.length * H, 'Mpps (64-byte packets), median of 5 runs, whisker = min..max', 'svg-label center small muted');
    data.forEach(function (d, i) {
      var y = 20 + i * H;
      txt(g, X0 - 8, y + 13, d.label, 'svg-label small').setAttribute('text-anchor', 'end');
      var w = (X1 - X0) * d.med / max;
      var r = S.rect(g, X0, y + 3, Math.max(w, 1), H - 9, 'svg-box ' + d.c);
      r.setAttribute('rx', 2);
      var x1 = X0 + (X1 - X0) * d.min / max, x2 = X0 + (X1 - X0) * d.max / max;
      S.line(g, x1, y + H / 2 - 1, x2, y + H / 2 - 1).setAttribute('class', 'svg-line');
      txt(g, X0 + w + 4 + (x2 > X0 + w ? x2 - X0 - w : 0), y + 14, d.med.toFixed(2), 'svg-label small bold');
    });
  }

  function init() {
    CJ = window.CourseJS; S = CJ.svg;
    splitWidget();
    packedWidget();
    handshakeWidget();
    featureWidget();
    chart();
  }
  window.CourseJS.ready(init);
})();
