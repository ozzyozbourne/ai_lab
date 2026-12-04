/* Chapter 16 widgets: multi-process memory, IPC sequences, pdump pipeline,
 * capture cost explorer. Vanilla JS on top of ../../assets/course.js.
 * Numbers shown in the widgets come from code/expected_output.txt
 * (W1: section 1; W4: section 10, embedded as window.CH16_COST in index.html). */
(function () {
  'use strict';

  CourseJS.ready(function () {
    var S = CourseJS.svg;

    function show(el, on) { if (el) el.classList.toggle('svg-hidden', !on); }
    function setText(el, s) { if (el) el.textContent = s; }

    /* ================================================================
     * W1. Two address spaces, one memory (predict, then step)
     * ================================================================ */
    (function () {
      var root = document.getElementById('w-vas');
      if (!root) return;
      var svg = root.querySelector('svg');
      var g = {};

      /* runtime directory */
      S.rect(svg, 250, 8, 260, 132, 'svg-box c6');
      S.text(svg, 380, 24, '/run/dpdk/ch16-ipc/', 'svg-label center bold mono');
      g.fConfig = S.text(svg, 264, 46, 'config', 'svg-label mono small');
      g.lock = S.group(svg);
      S.rect(g.lock, 404, 35, 100, 17, 'svg-box c4', { rx: 3 });
      S.text(g.lock, 454, 44, 'F_WRLCK pid A', 'svg-label small center');
      g.fMemseg = S.text(svg, 264, 66, 'fbarray_memseg-2048k-0-0', 'svg-label mono small');
      g.fMemzone = S.text(svg, 264, 84, 'fbarray_memzone  hugepage_info', 'svg-label mono small');
      g.fSock = S.text(svg, 264, 102, 'mp_socket', 'svg-label mono small');
      g.fSock2 = S.text(svg, 264, 120, 'mp_socket_4059_279a4895970', 'svg-label mono small');
      g.fSock2.style.fill = 'var(--c5)';

      function proc(x, who, pid) {
        var p = S.group(svg, 'svg-fade');
        S.rect(p, x, 150, 200, 260, 'svg-box c7');
        p.title = S.text(p, x + 100, 168, who + '  pid ' + pid, 'svg-label center bold');
        p.huge = S.group(p);
        S.rect(p.huge, x + 10, 182, 180, 92, 'svg-box c2');
        S.text(p.huge, x + 100, 196, 'hugepage VA window', 'svg-label small center');
        S.text(p.huge, x + 100, 212, '0x100000000.. 32 x 2 MB', 'svg-label mono small center', { style: 'font-size:10.5px' });
        p.mz = S.group(p);
        S.rect(p.mz, x + 20, 222, 160, 22, 'svg-box c3', { rx: 3 });
        S.text(p.mz, x + 100, 233, 'ch16_shared 0x1041fdf00', 'svg-label mono small center', { style: 'font-size:10.5px' });
        p.cfg = S.group(p);
        S.rect(p.cfg, x + 20, 250, 160, 18, 'svg-box c6', { rx: 3 });
        S.text(p.cfg, x + 100, 259, 'rte_mem_config (same VA)', 'svg-label small center');
        p.code = S.group(p);
        S.rect(p.code, x + 10, 284, 180, 54, 'svg-box c1');
        S.text(p.code, x + 100, 298, 'program text (PIE + ASLR)', 'svg-label small center');
        p.codeTxt = S.text(p.code, x + 100, 318, '', 'svg-label mono small center', { style: 'font-size:10.5px' });
        p.heap = S.group(p);
        S.rect(p.heap, x + 10, 346, 180, 54, 'svg-box c7');
        S.text(p.heap, x + 100, 360, 'malloc() heap (private)', 'svg-label small center');
        p.heapTxt = S.text(p.heap, x + 100, 380, '', 'svg-label mono small center', { style: 'font-size:10.5px' });
        return p;
      }
      g.P = proc(20, 'PRIMARY', 4038);
      g.S = proc(540, 'SECONDARY', 4059);
      setText(g.P.codeTxt, '&on_ping 0x555b3b8f5e20');
      setText(g.P.heapTxt, 'heap_buf 0x555b545d01f0');
      setText(g.S.codeTxt, '&on_ping 0x55e4f33d8e20');
      setText(g.S.heapTxt, '(0x555b545d01f0 = nothing)');

      /* physical hugepages */
      g.phys = S.group(svg, 'svg-fade');
      S.rect(g.phys, 270, 196, 220, 84, 'svg-box c2 dashed');
      S.text(g.phys, 380, 212, 'physical 2 MB pages', 'svg-label small center');
      S.text(g.phys, 380, 228, '/dev/hugepages/ch16-ipcmap_0_*', 'svg-label mono small center', { style: 'font-size:10.5px' });
      for (var i = 0; i < 12; i++) S.rect(g.phys, 286 + i * 16, 242, 12, 26, 'svg-slot full', { rx: 2 });
      g.linkP = S.arrow(svg, 222, 228, 268, 240, 'c2 both');
      g.linkS = S.arrow(svg, 538, 228, 492, 240, 'c2 both');

      /* annotations */
      g.note = S.text(svg, 380, 430, '', 'svg-label center bold');
      g.note2 = S.text(svg, 380, 450, '', 'svg-label small center');
      g.note3 = S.text(svg, 380, 467, '', 'svg-label small center');
      g.cross = S.group(svg);
      S.line(g.cross, 548, 288, 732, 336, 'svg-line', { style: 'stroke:var(--c4);stroke-width:2' });
      S.line(g.cross, 548, 336, 732, 288, 'svg-line', { style: 'stroke:var(--c4);stroke-width:2' });
      g.cross2 = S.group(svg);
      S.line(g.cross2, 548, 350, 732, 398, 'svg-line', { style: 'stroke:var(--c4);stroke-width:2' });
      S.line(g.cross2, 548, 398, 732, 350, 'svg-line', { style: 'stroke:var(--c4);stroke-width:2' });

      function note(a, b, c) { setText(g.note, a || ''); setText(g.note2, b || ''); setText(g.note3, c || ''); }

      new CourseJS.Stepper(root, {
        interval: 2600,
        reset: function () {
          [g.fConfig, g.lock, g.fMemseg, g.fMemzone, g.fSock, g.fSock2, g.P, g.S, g.phys,
            g.linkP, g.linkS, g.P.mz, g.S.mz, g.S.huge, g.S.cfg, g.cross, g.cross2, g.P.huge, g.P.cfg]
            .forEach(function (e) { show(e, false); });
          g.S.title.textContent = 'pid 4059  (starting)';
          note('', '', '');
        },
        steps: [
          { caption: 'Nothing runs yet. A DPDK <em>group</em> is identified only by its <code>--file-prefix</code> (here <code>ch16-ipc</code>).' },
          { caption: 'The primary starts: it creates <code>/run/dpdk/ch16-ipc/config</code> and takes an <code>fcntl()</code> write lock on the <code>memsegs</code> part of it. That lock is how everyone else knows a primary is alive.',
            run: function () { show(g.P, true); show(g.fConfig, true); show(g.lock, true); note('lock held = primary alive'); } },
          { caption: 'It maps its 32 hugepage files at addresses it chooses and records every page in <code>fbarray_memseg-*</code>. It opens the IPC socket <code>mp_socket</code>.',
            run: function () { show(g.P.huge, true); show(g.P.cfg, true); show(g.phys, true); show(g.linkP, true);
              show(g.fMemseg, true); show(g.fMemzone, true); show(g.fSock, true); note('memseg list = which file is mapped at which VA'); } },
          { caption: '<code>rte_memzone_reserve("ch16_shared")</code> returns <code>0x1041fdf00</code>. The primary stores pointers there: to the zone itself, to an <code>rte_malloc</code> buffer, to a <code>malloc</code> buffer and to a function.',
            run: function () { show(g.P.mz, true); note('memzone written by the primary'); } },
          { caption: 'A second process starts with <code>--proc-type=auto</code>. It opens <code>config</code> and tries <code>F_SETLK</code>...',
            predict: { question: 'The config file exists and the primary holds its write lock. What does <code>--proc-type=auto</code> decide?',
              options: ['SECONDARY: the lock attempt fails, so a primary exists', 'PRIMARY: it could open the file', 'It refuses to start'],
              answer: 0, explain: 'eal_proc_type_detect() opens the file and tries F_SETLK. The lock fails, so the process becomes a secondary ("Auto-detected process type: SECONDARY").' },
            run: function () { show(g.S, true); g.S.title.textContent = 'SECONDARY  pid 4059'; note('F_SETLK failed -> "Auto-detected process type: SECONDARY"'); } },
          { caption: 'The secondary maps <code>config</code> at the primary\'s address, then maps every hugepage file listed in the memseg array at <em>exactly the same virtual address</em>. If that range is already taken in this process, start-up fails (the fix is <code>--base-virtaddr</code>).',
            run: function () { show(g.S.cfg, true); show(g.S.huge, true); show(g.linkS, true); show(g.fSock2, true);
              note('same physical pages, same virtual addresses', 'it also creates its own socket mp_socket_<pid>_<tsc>'); } },
          { caption: '<code>rte_memzone_lookup("ch16_shared")</code> in the secondary returns <code>0x1041fdf00</code>, the same value the primary stored in the zone. Pointers <em>into DPDK memory</em> mean the same thing in both processes.',
            predict: { question: 'The zone holds <code>dpdk_buf</code> (from <code>rte_malloc</code>) and <code>heap_buf</code> (from <code>malloc</code>). Which can the secondary dereference?',
              options: ['Only dpdk_buf', 'Both', 'Neither'], answer: 0,
              explain: 'rte_malloc memory lives in the shared hugepages. malloc() memory lives in the primary\'s private heap: the address means nothing (or something else) in the secondary.' },
            run: function () { show(g.S.mz, true); note('lookup -> 0x1041fdf00 (SAME address)', 'dpdk_buf -> "rte_malloc buffer of the primary"'); } },
          { caption: 'Everything outside DPDK memory is private: program text is loaded at a random address (PIE + ASLR), so <code>&amp;on_ping</code> differs, and the primary\'s heap pointer is meaningless here. Never share function pointers or <code>malloc</code> pointers.',
            run: function () { show(g.cross, true); show(g.cross2, true);
              note('function pointers and malloc() pointers do NOT cross', 'measured: 0x555b3b8f5e20 (primary) vs 0x55e4f33d8e20 (secondary)', 'this is why rte_hash needs the *_with_hash() calls across processes'); } }
        ]
      });
    })();

    /* ================================================================
     * W2. rte_mp IPC sequences (scenario select + predict, then step)
     * ================================================================ */
    (function () {
      var host = document.getElementById('w-ipc');
      if (!host) return;
      var stage = host.querySelector('.ipc-stage');
      var btns = host.querySelectorAll('[data-scn]');
      var X = { s1: 90, sock: 260, p: 420, s2: 600 };

      function lanes(svg, withS2) {
        var cols = [['s1', 'SECONDARY 1', 'c1'], ['sock', 'unix sockets', 'c6'], ['p', 'PRIMARY', 'c1']];
        if (withS2) cols.push(['s2', 'SECONDARY 2', 'c1']);
        cols.forEach(function (c) {
          var x = X[c[0]];
          S.rect(svg, x - 70, 8, 140, 30, 'svg-box ' + c[2]);
          S.text(svg, x, 23, c[1], 'svg-label center bold small');
          S.line(svg, x, 38, x, 300, 'svg-line', { style: 'stroke-dasharray:4 4' });
        });
        S.text(svg, X.sock, 50, '/run/dpdk/<prefix>/', 'svg-label mono small center');
      }
      function msg(svg, x1, x2, y, label, cls, dashed) {
        var g = S.group(svg, 'svg-fade');
        S.arrow(g, x1, y, x2 + (x2 > x1 ? -4 : 4), y, (cls || 'c5') + (dashed ? ' dashed' : ''));
        S.text(g, (x1 + x2) / 2, y - 6, label, 'svg-label small center mono');
        return g;
      }
      function note(svg, x, y, label, cls) {
        var g = S.group(svg, 'svg-fade');
        var w = Math.max(90, label.length * 6.3 + 12);
        /* keep the box inside the 720-wide viewBox */
        x = Math.min(Math.max(x, w / 2 + 4), 716 - w / 2);
        S.rect(g, x - w / 2, y - 11, w, 22, 'svg-box ' + (cls || 'c7'), { rx: 4 });
        S.text(g, x, y, label, 'svg-label small center');
        return g;
      }

      var SCN = {
        sync: {
          s2: false,
          steps: [
            { caption: 'Secondary 1 calls <code>rte_mp_request_sync(&amp;req, &amp;reply, &amp;ts)</code> with <code>req.name = "ch16_ping"</code> and a 1 s timeout. A request from a secondary always goes to the primary only.',
              draw: function (svg) { note(svg, X.s1, 70, 'request_sync(ch16_ping)', 'c5'); } },
            { caption: 'The message is a datagram sent to the primary\'s socket <code>mp_socket</code>. The caller thread now sleeps on a condition variable until the reply arrives or <code>ts</code> expires.',
              draw: function (svg) { msg(svg, X.s1, X.p, 110, 'MP_REQ "ch16_ping"'); } },
            { caption: 'The primary\'s <code>dpdk-mp-msg</code> thread receives it and finds the action registered with <code>rte_mp_action_register("ch16_ping", on_ping)</code>.',
              predict: { question: 'Which thread runs <code>on_ping()</code> in the primary?', options: ['The IPC control thread (dpdk-mp-msg), not an lcore', 'The main lcore', 'A new thread per request'], answer: 0,
                explain: 'IPC callbacks run in the dedicated IPC thread. That is why they must be short, must not allocate DPDK memory and must not send another request.' },
              draw: function (svg) { note(svg, X.p, 150, 'on_ping() in dpdk-mp-msg', 'c3'); } },
            { caption: 'The callback builds a reply and calls <code>rte_mp_reply(&amp;reply, peer)</code>. <code>peer</code> is the requester\'s socket path <code>mp_socket_4059_...</code>. Returning without replying would leave the caller waiting.',
              draw: function (svg) { msg(svg, X.p, X.s1, 190, 'MP_REP "pong #1 ..."', 'c2'); } },
            { caption: 'The caller wakes: <code>nb_sent=1 nb_received=1</code>, <code>reply.msgs[0]</code> holds the answer. The caller must <code>free(reply.msgs)</code>.',
              draw: function (svg) { note(svg, X.s1, 235, 'nb_sent=1 nb_received=1', 'c2'); note(svg, X.s1, 265, 'free(reply.msgs)', 'c7'); } }
          ]
        },
        timeout: {
          s2: false,
          steps: [
            { caption: 'Secondary 1 sends a request named <code>"ch16_nobody"</code> with a 300 ms timeout. No process registered that name.',
              draw: function (svg) { note(svg, X.s1, 70, 'request_sync(ch16_nobody)', 'c5'); } },
            { caption: 'The datagram reaches the primary.',
              draw: function (svg) { msg(svg, X.s1, X.p, 110, 'MP_REQ "ch16_nobody"'); } },
            { caption: 'The primary finds no action. It logs <code>EAL: Cannot find action: ch16_nobody</code> and drops the request. It does not send a "no such action" reply.',
              predict: { question: 'What does the requesting secondary see?', options: ['An immediate error reply', 'It waits the full timeout, then gets -1 with rte_errno=ETIMEDOUT', 'It blocks forever'], answer: 1,
                explain: 'Only a process that has not finished init answers MP_IGN. A running primary just logs and drops. The caller waits until ts expires.' },
              draw: function (svg) { note(svg, X.p, 150, 'Cannot find action: ch16_nobody', 'c4'); } },
            { caption: 'After 300 ms the caller gives up: <code>EAL: Fail to recv reply for request ...:ch16_nobody</code>, return -1, <code>rte_errno=110</code> (Connection timed out), <code>nb_sent=1 nb_received=0</code>.',
              draw: function (svg) { note(svg, X.s1, 200, 'timeout: ETIMEDOUT (110)', 'c4'); note(svg, X.s1, 230, 'nb_sent=1 nb_received=0', 'c7'); } }
          ]
        },
        bcast: {
          s2: true,
          steps: [
            { caption: 'Now the <em>primary</em> sends <code>rte_mp_request_sync("ch16_bye")</code>. A request from the primary is a broadcast: the EAL lists every <code>mp_socket_*</code> file in the runtime directory.',
              draw: function (svg) { note(svg, X.p, 70, 'request_sync(ch16_bye)', 'c5'); note(svg, X.sock, 92, 'readdir mp_socket_*', 'c6'); } },
            { caption: 'It sends to each secondary in turn and waits for each reply. Secondary 1 registered <code>"ch16_bye"</code> and answers.',
              draw: function (svg) { msg(svg, X.p, X.s1, 125, 'MP_REQ'); msg(svg, X.s1, X.p, 155, 'MP_REP "bye"', 'c2'); } },
            { caption: 'Secondary 2 (here: the async client from exercise 2) never registered <code>"ch16_bye"</code>.',
              predict: { question: 'One of two secondaries does not answer. What does the primary\'s <code>rte_mp_request_sync()</code> return?', options: ['0 with nb_sent=2, nb_received=1', '-1 with rte_errno=ETIMEDOUT for the whole call'], answer: 1,
                explain: 'The broadcast loop stops at the first peer that times out and the call returns -1. We captured "[P] broadcast failed: Connection timed out" in run 5 of run.sh.' },
              draw: function (svg) { msg(svg, X.p, X.s2, 195, 'MP_REQ'); note(svg, X.s2, 225, 'Cannot find action: ch16_bye', 'c4'); } },
            { caption: 'Result in the primary: <code>EAL: Fail to recv reply ... :ch16_bye</code> and <code>broadcast failed: Connection timed out</code>. Plan for it: every secondary must register every name the primary broadcasts, or use <code>rte_mp_sendmsg()</code> (no reply).',
              draw: function (svg) { note(svg, X.p, 262, '-1, rte_errno=ETIMEDOUT', 'c4'); } }
          ]
        },
        async: {
          s2: false,
          steps: [
            { caption: '<code>rte_mp_request_async(&amp;req, &amp;ts, on_reply)</code> returns at once. The caller keeps working.',
              draw: function (svg) { note(svg, X.s1, 70, 'request_async(...) returns 0', 'c5'); } },
            { caption: 'The request travels exactly like a synchronous one.',
              draw: function (svg) { msg(svg, X.s1, X.p, 110, 'MP_REQ "ch16_ping"'); note(svg, X.s1, 140, 'main loop keeps running', 'c1'); } },
            { caption: 'The primary answers.',
              draw: function (svg) { note(svg, X.p, 150, 'on_ping()', 'c3'); msg(svg, X.p, X.s1, 185, 'MP_REP', 'c2'); } },
            { caption: 'The IPC thread of the secondary calls <code>on_reply(request, reply)</code> when all replies are in, or the interrupt thread calls it at the timeout. The EAL frees <code>reply-&gt;msgs</code> afterwards: do not free them yourself.',
              predict: { question: 'Who frees <code>reply-&gt;msgs</code> for an async request?', options: ['The EAL, after the callback returns', 'The callback must free() them'], answer: 0,
                explain: 'For sync requests the caller frees reply.msgs; for async requests the EAL does (multi_proc_support.rst, "no need to free the resulting rte_mp_reply").' },
              draw: function (svg) { note(svg, X.s1, 225, 'on_reply(): nb_received=1', 'c2'); } }
          ]
        }
      };

      var current = null;
      function build(name) {
        var scn = SCN[name];
        /* Tear down the previous stepper (timer + keydown listener) before
           reusing the same stage element. */
        if (current) { if (current.destroy) current.destroy(); else current.pause(); current = null; }
        stage.innerHTML = '';
        var svg = S.el('svg', { viewBox: '0 0 720 300', role: 'img', 'aria-label': 'IPC sequence: ' + name });
        stage.appendChild(svg);
        CourseJS.svg.ensureDefs && CourseJS.svg.ensureDefs();
        var layer;
        current = new CourseJS.Stepper(stage, {
          interval: 2400,
          reset: function () {
            S.clear(svg);
            lanes(svg, scn.s2);
            layer = S.group(svg);
          },
          steps: scn.steps.map(function (st) {
            return { caption: st.caption, predict: st.predict, run: function () { st.draw(layer); } };
          })
        });
        btns.forEach ? btns.forEach(setPressed) : Array.prototype.forEach.call(btns, setPressed);
        function setPressed(b) { b.setAttribute('aria-pressed', b.getAttribute('data-scn') === name ? 'true' : 'false'); }
      }
      Array.prototype.forEach.call(btns, function (b) {
        b.addEventListener('click', function () { if (current) current.pause(); build(b.getAttribute('data-scn')); });
      });
      build('sync');
    })();

    /* ================================================================
     * W3. pdump architecture: packets, filter, copy, ring, pcapng blocks
     * ================================================================ */
    (function () {
      var root = document.getElementById('w-pdump');
      if (!root) return;
      var svg = root.querySelector('svg');
      var bAttach = document.getElementById('pd-attach');
      var selFilter = document.getElementById('pd-filter');
      var rngWriter = document.getElementById('pd-writer');
      var outWriter = document.getElementById('pd-writer-o');
      var st = {
        rx: document.getElementById('pd-rx'), acc: document.getElementById('pd-acc'),
        filt: document.getElementById('pd-filt'), full: document.getElementById('pd-full'),
        epb: document.getElementById('pd-epb')
      };
      var RING = 8, PATH_Y = 112, CB_X = 230, CB2_X = 345;

      /* static drawing */
      S.rect(svg, 8, 30, 470, 270, 'svg-box c7');
      S.text(svg, 20, 48, 'PRIMARY (testpmd), forwarding lcore', 'svg-label bold small');
      S.rect(svg, 490, 30, 262, 270, 'svg-box c7');
      S.text(svg, 502, 48, 'SECONDARY (dpdk-dumpcap)', 'svg-label bold small');
      S.box(svg, 20, 92, 70, 40, 'RX', 'c4');
      S.box(svg, 400, 92, 66, 40, 'TX', 'c4');
      S.arrow(svg, 90, PATH_Y, 398, PATH_Y, 'c3');
      /* dumpcap always asks for RTE_PDUMP_FLAG_RXTX: one callback on the RX
       * queue and one on the TX queue, so a forwarded packet is checked twice */
      var cb = S.group(svg, 'svg-fade');
      var cbRect = S.rect(cb, CB_X - 54, 56, 108, 40, 'svg-box c5 dashed', { rx: 4 });
      var cbTxt = S.text(cb, CB_X, 70, 'no RX callback', 'svg-label small center');
      var cbTxtB = S.text(cb, CB_X, 87, '', 'svg-label small center');
      var cb2Rect = S.rect(cb, CB2_X - 54, 56, 108, 40, 'svg-box c5 dashed', { rx: 4 });
      var cb2Txt = S.text(cb, CB2_X, 70, 'no TX callback', 'svg-label small center');
      var cb2TxtB = S.text(cb, CB2_X, 87, '', 'svg-label small center');
      function setCb(on) {
        cbRect.setAttribute('class', 'svg-box c5' + (on ? '' : ' dashed'));
        cb2Rect.setAttribute('class', 'svg-box c5' + (on ? '' : ' dashed'));
        cbTxt.textContent = on ? 'pdump_rx()' : 'no RX callback';
        cb2Txt.textContent = on ? 'pdump_tx()' : 'no TX callback';
        cbTxtB.textContent = on ? 'BPF, copy dir=in' : '';
        cb2TxtB.textContent = on ? 'BPF, copy dir=out' : '';
      }
      /* status caption sits below the ring, clear of the falling copies */
      var cbSub = S.text(svg, 20, 268, '', 'svg-label small');
      /* ring in shared memory */
      S.text(svg, 330, 196, 'ring "dumpcap-<pid>" (shared hugepage memory)', 'svg-label small center');
      var slots = [];
      for (var i = 0; i < RING; i++) slots.push(S.rect(svg, 200 + i * 34, 206, 30, 26, 'svg-slot', { rx: 3 }));
      S.arrow(svg, 472, 219, 520, 219, 'c5');
      S.box(svg, 522, 200, 96, 38, 'writer loop', 'c1');
      S.text(svg, 620, 256, 'rte_pcapng_write_packets()', 'svg-label mono small center', { style: 'font-size:10.5px' });
      /* file */
      S.text(svg, 502, 72, 'capture.pcapng', 'svg-label mono small');
      var fileG = S.group(svg);
      var fileMore = S.text(svg, 740, 72, '', 'svg-label small muted', { 'text-anchor': 'end' });
      /* IPC lane */
      var ipc = S.group(svg, 'svg-fade');
      var ipcPath = S.arrow(ipc, 488, 22, 330, 22, 'c6 dashed');
      var ipcTxt = S.text(ipc, 404, 14, '', 'svg-label small center mono');
      var ipcDot = S.el('circle', { r: 5, cx: 488, cy: 22, 'class': 'svg-fill-c6' }, ipc);
      var pktLayer = S.group(svg);

      var state;
      function reset() {
        S.clear(pktLayer); S.clear(fileG);
        state = { attached: false, phase: 'off', ipcT: 0, spawnT: 0, seq: 0, pkts: [], copies: [], ring: 0,
          drainT: 0, blocks: [], c: { rx: 0, acc: 0, filt: 0, full: 0, epb: 0 } };
        show(ipc, false);
        setCb(false);
        cbSub.textContent = 'rx_burst() / tx_burst() run no extra code';
        bAttach.textContent = 'Attach dpdk-dumpcap';
        drawRing(); counters();
      }
      function counters() {
        st.rx.textContent = CourseJS.fmt(state.c.rx);
        st.acc.textContent = CourseJS.fmt(state.c.acc);
        st.filt.textContent = CourseJS.fmt(state.c.filt);
        st.full.textContent = CourseJS.fmt(state.c.full);
        st.epb.textContent = CourseJS.fmt(state.c.epb);
      }
      function drawRing() {
        slots.forEach(function (s, k) { s.setAttribute('class', 'svg-slot' + (k < state.ring ? ' full' : '')); });
      }
      function addBlock(kind) {
        state.blocks.push(kind);
        var max = 40, n = state.blocks.length;
        if (n > max) { fileMore.textContent = '+' + (n - max) + ' more'; return; }
        var k = n - 1, col = k % 8, row = Math.floor(k / 8);
        var cls = kind === 'EPB' ? 'c3' : kind === 'ISB' ? 'c4' : 'c6';
        var b = S.group(fileG, 'svg-fade');
        S.rect(b, 502 + col * 30, 80 + row * 22, 28, 18, 'svg-box ' + cls, { rx: 2 });
        S.text(b, 516 + col * 30, 89 + row * 22, kind, 'svg-label center', { style: 'font-size:9px' });
      }
      function matches(seq) {
        var f = selFilter.value;
        if (f === '100') return true;
        if (f === '0') return false;
        return seq % 8 === 3;   /* udp src port 1003 */
      }
      function toggleAttach() {
        if (state.phase === 'off') {
          /* every dumpcap run creates a NEW file: SHB + IDB first */
          if (state.blocks.length) {
            S.clear(fileG); state.blocks = []; fileMore.textContent = '';
            state.c.acc = 0; state.c.filt = 0; state.c.full = 0; state.c.epb = 0;
          }
          state.phase = 'enabling'; state.ipcT = 0; show(ipc, true);
          ipcTxt.textContent = 'enable {ring*, mp*, bpf*, snaplen}';
          bAttach.textContent = 'Detach (Ctrl-C)';
          if (!anim.running) anim.play();
        } else if (state.phase === 'on') {
          /* Ctrl-C: dumpcap leaves its write loop at once, then sends disable */
          state.phase = 'disabling'; state.ipcT = 0; show(ipc, true);
          ipcTxt.textContent = 'disable';
          cbSub.textContent = 'Ctrl-C: writer loop stopped; disable request sent';
        }
      }
      bAttach.addEventListener('click', toggleAttach);
      CourseJS.bindRange('#pd-writer', '#pd-writer-o', function (v) { return v + ' pkt/s'; });

      var anim = new CourseJS.Animator({
        root: root, autoplay: 'visible',
        onReset: function () { reset(); },
        onFrame: function (dt) {
          if (!state) return;
          /* IPC message travelling secondary -> primary */
          if (state.phase === 'enabling' || state.phase === 'disabling') {
            state.ipcT += dt;
            var f = Math.min(state.ipcT / 1.2, 1);
            ipcDot.setAttribute('cx', 488 - 158 * f);
            if (f >= 1) {
              show(ipc, false); ipcDot.setAttribute('cx', 488);
              if (state.phase === 'enabling') {
                state.phase = 'on';
                setCb(true);
                cbSub.textContent = 'RX + TX callbacks added (dumpcap always uses RXTX)';
                if (!state.blocks.length) { addBlock('SHB'); addBlock('IDB'); }
              } else {
                state.phase = 'off';
                setCb(false);
                /* nothing is written after the ISB: copies still in flight or
                 * in the ring are discarded when dumpcap frees ring and pool */
                state.copies.forEach(function (c) { c.remove(); });
                state.copies = []; state.ring = 0; drawRing();
                cbSub.textContent = 'callbacks removed; ISB written, file closed; ring freed';
                addBlock('ISB');
                bAttach.textContent = 'Attach dpdk-dumpcap';
              }
            }
          }
          /* spawn packets */
          state.spawnT += dt;
          if (state.spawnT > 0.45) {
            state.spawnT = 0;
            var p = S.packet(pktLayer, 104, PATH_Y, 22, 14, null, String(1000 + state.seq % 8).slice(-1));
            p.seq = state.seq++; p.checkedRx = false; p.checkedTx = false;
            state.pkts.push(p);
          }
          /* move packets */
          state.pkts = state.pkts.filter(function (p) {
            var x = p._x + 120 * dt;
            /* the same work runs twice: in the RX callback (dir=in) and,
             * when the packet is sent, in the TX callback (dir=out) */
            [[CB_X, 'checkedRx', 'i'], [CB2_X, 'checkedTx', 'o']].forEach(function (k) {
              if (p[k[1]] || x < k[0]) return;
              p[k[1]] = true;
              if (k[1] === 'checkedRx') state.c.rx++;
              if (state.phase !== 'on' && state.phase !== 'disabling') return;
              if (matches(p.seq)) {
                var c = S.packet(pktLayer, k[0], PATH_Y + 18, 18, 12, 'c5', k[2]);
                c.tx = 200 + 34 * Math.min(state.ring, RING - 1) + 15;
                state.copies.push(c);
              } else {
                state.c.filt++;
                p.body.setAttribute('class', 'svg-packet c1');
              }
            });
            if (x > 430) { p.remove(); return false; }
            S.moveTo(p, x, PATH_Y);
            return true;
          });
          /* copies fall into the ring */
          state.copies = state.copies.filter(function (c) {
            var y = c._y + 90 * dt;
            var x = c._x + (c.tx - c._x) * Math.min(1, dt * 3);
            if (y >= 219) {
              if (state.ring < RING) { state.ring++; state.c.acc++; }
              else { state.c.full++; state.c.acc++; }
              c.remove(); drawRing(); return false;
            }
            S.moveTo(c, x, y);
            return true;
          });
          /* writer drains the ring */
          var rate = parseFloat(rngWriter.value);
          state.drainT += dt;
          /* only the running write loop drains (it stops at Ctrl-C) */
          if (state.phase === 'on' && state.ring > 0 && state.drainT >= 1 / rate) {
            state.drainT = 0;
            state.ring--; state.c.epb++; addBlock('EPB'); drawRing();
          }
          if (state.ring === 0) state.drainT = Math.min(state.drainT, 1 / rate);
          counters();
        }
      });
      /* show "attempted" copies that hit a full ring as accepted+ringfull, as in
       * lib/pdump: accepted counts copies, ringfull counts the ones dropped. */
    })();

    /* ================================================================
     * W4. Capture cost explorer (measured data from capture_cost.sh)
     * ================================================================ */
    (function () {
      var root = document.getElementById('w-cost');
      if (!root || !window.CH16_COST) return;
      var D = window.CH16_COST;
      var svg = root.querySelector('svg');
      var selFrame = document.getElementById('cc-frame');
      var selPhase = document.getElementById('cc-phase');
      var guess = document.getElementById('cc-guess');
      var guessO = document.getElementById('cc-guess-o');
      var bReveal = document.getElementById('cc-reveal');
      var out = document.getElementById('cc-out');
      var revealed = {};

      function rows() { return D.filter(function (r) { return String(r.frame) === selFrame.value; }); }
      function fillPhases() {
        selPhase.innerHTML = '';
        rows().forEach(function (r, i) {
          var o = document.createElement('option'); o.value = i; o.textContent = r.phase; selPhase.appendChild(o);
        });
        selPhase.value = rows().length > 2 ? 2 : 0;
      }
      function key() { return selFrame.value + '|' + selPhase.value; }

      function draw() {
        var R = rows(), sel = parseInt(selPhase.value, 10) || 0, r = R[sel], base = R[0];
        if (!r) return;
        var k = key(), isRev = revealed[k] || sel === 0;
        S.clear(svg);
        var narrow = (root.clientWidth || 700) < 560;
        var W = narrow ? 400 : 700, top = 26, rowH = narrow ? 44 : 30, left = narrow ? 10 : 230;
        var maxV = Math.max.apply(null, R.map(function (x) { return x.max; })) * 1.05;
        var span = W - left - 56, by = narrow ? 18 : 3;   /* bar offset inside a row */
        svg.setAttribute('viewBox', '0 0 ' + W + ' ' + (top + R.length * rowH + 10));
        S.text(svg, 10, 14, narrow ? 'Mpps: bar = median, whisker = min..max (5 samples)' :
          'primary forwarding rate, Mpps: bar = median, whisker = min..max of 5 one-second samples', 'svg-label small muted');
        R.forEach(function (x, i) {
          var y = top + i * rowH, hidden = !(revealed[selFrame.value + '|' + i] || i === 0 || x.phase.indexOf('again') >= 0);
          var isSel = i === sel, cy = y + by + 9;
          if (narrow) S.text(svg, left, y + 10, x.phase, 'svg-label small' + (isSel ? ' bold' : ''));
          else S.text(svg, left - 8, cy, x.phase, 'svg-label small' + (isSel ? ' bold' : ''), { 'text-anchor': 'end', 'dominant-baseline': 'middle' });
          var w = span * x.med / maxV;
          if (hidden) {
            S.rect(svg, left, y + by, span, 18, 'svg-box ghost', { rx: 3 });
            S.text(svg, left + 8, cy, isSel ? 'your guess: ' + guess.value + ' Mpps (press Reveal)' : '?', 'svg-label small muted', { 'dominant-baseline': 'middle' });
            if (isSel) {
              var gw = span * Math.min(parseFloat(guess.value), maxV) / maxV;
              S.line(svg, left + gw, y + by - 3, left + gw, y + by + 21, 'svg-line', { style: 'stroke:var(--accent);stroke-width:3' });
            }
            return;
          }
          S.rect(svg, left, y + by, Math.max(2, w), 18, 'svg-box ' + (i === 0 || x.phase.indexOf('again') >= 0 ? 'c2' : 'c4'), { rx: 3, style: isSel ? 'stroke-width:3' : '' });
          var x1 = left + span * x.min / maxV, x2 = left + span * x.max / maxV;
          S.line(svg, x1, cy, x2, cy, 'svg-line', { style: 'stroke:var(--text);stroke-width:1.5' });
          S.text(svg, left + Math.max(2, w) + 6, cy, x.med.toFixed(2), 'svg-label small mono', { 'dominant-baseline': 'middle' });
        });

        if (!isRev) {
          out.innerHTML = 'Move the slider to your guess for <strong>' + r.phase + '</strong> (' + r.frame +
            '-byte frames; the baseline is ' + base.med.toFixed(1) + ' Mpps), then press <em>Reveal</em>.';
          bReveal.disabled = false;
          return;
        }
        bReveal.disabled = true;
        var nsBase = 1000 / base.med, ns = 1000 / r.med;
        var txt = '<strong>' + r.phase + '</strong>: median <strong>' + r.med.toFixed(2) + ' Mpps</strong> (min ' + r.min.toFixed(2) +
          ', max ' + r.max.toFixed(2) + ') = ' + ns.toFixed(1) + ' ns per packet on the forwarding lcore';
        if (sel > 0 && r.phase.indexOf('again') < 0) {
          txt += ', i.e. <strong>+' + (ns - nsBase).toFixed(1) + ' ns</strong> over the baseline (' + nsBase.toFixed(1) + ' ns).';
          if (r.recv !== '-' && r.recv) {
            var dr = parseInt(r.drop, 10), rc = parseInt(r.recv, 10);
            txt += ' The pdump callbacks examined ' + CourseJS.fmt(rc) + ' packets (accepted + filtered, RX and TX together: every' +
              ' forwarded packet is examined twice; dumpcap prints this number as "received", but it is not what dumpcap received). ' +
              (dr === 0 ? 'pdump dropped no copies.' :
              'pdump dropped ' + CourseJS.fmt(dr) + ' copies (' + (100 * dr / rc).toFixed(2) + ' % of the packets examined): the capture ring was full or the pool empty.');
          }
          if (revealed[k] && guessed[k] != null) {
            var err = Math.abs(guessed[k] - r.med) / r.med * 100;
            txt += ' Your guess was ' + guessed[k] + ' Mpps (' + err.toFixed(0) + ' % off).';
          }
        } else txt += '.';
        out.innerHTML = txt;
      }
      var guessed = {};
      bReveal.addEventListener('click', function () {
        guessed[key()] = parseFloat(guess.value);
        revealed[key()] = true; draw();
      });
      selFrame.addEventListener('change', function () { fillPhases(); draw(); });
      selPhase.addEventListener('change', draw);
      fillPhases();
      CourseJS.bindRange('#cc-guess', '#cc-guess-o', function (v) { return v + ' Mpps'; }, draw);
      draw();
      CourseJS.onThemeChange && CourseJS.onThemeChange(draw);
      var lastNarrow = null;
      window.addEventListener('resize', function () {
        var n = root.clientWidth < 560;
        if (n !== lastNarrow) { lastNarrow = n; draw(); }
      });
    })();
  });
})();
