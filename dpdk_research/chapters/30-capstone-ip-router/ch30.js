/* ch30.js: interactive widgets for chapter 30 (capstone IP router).
   Depends on ../../assets/course.js (window.CourseJS). No network access. */
(function () {
  'use strict';
  var CJ = window.CourseJS, S = CJ.svg;
  /* measured numbers, injected by build_page.py from code/expected_output.txt */
  var D = window.CH30_DATA || {};
  function num(v, d) { return (typeof v === 'number' && isFinite(v)) ? v : d; }

  function hex4(v) { return '0x' + ('0000' + (v & 0xffff).toString(16)).slice(-4); }
  function ipStr(a) { return [a >>> 24, (a >>> 16) & 255, (a >>> 8) & 255, a & 255].join('.'); }
  function ipNum(s) { return s.split('.').reduce(function (a, b) { return (a * 256 + (+b)) >>> 0; }, 0); }
  function add1c(a, b) { var s = a + b; return (s & 0xffff) + (s >>> 16); }
  function cksum(words) { var s = 0; words.forEach(function (w) { s = add1c(s, w); }); return (~s) & 0xffff; }
  function sum1c(words) { var s = 0; words.forEach(function (w) { s = add1c(s, w); }); return s & 0xffff; }
  /* RFC 1624 eqn 3: HC' = ~(~HC + ~m + m') */
  function rfc1624(hc, m, m2) { var s = add1c(add1c((~hc) & 0xffff, (~m) & 0xffff), m2); s = add1c(s & 0xffff, s >>> 16); return (~s) & 0xffff; }

  /* ================================================================
     1. Which chapter powers this line
     ================================================================ */
  var CH = {
    6: 'Mempools: one pool sized for every ring, cache and parked packet',
    7: 'rte_mbuf: mtod, data_len vs pkt_len, freeing on every exit path',
    8: 'ethdev: rx_burst/tx_burst, queue ownership per lcore',
    9: 'Virtual devices: net_af_packet, net_tap and their devargs',
    10: 'lib/net: Ethernet/ARP/IPv4 headers, byte order, checksums',
    11: 'EAL services: rte_timer, the cmdline shell',
    13: 'Observability: per-lcore counters exported through telemetry',
    14: 'Concurrency: atomics with explicit ordering, RCU QSBR',
    15: 'Scale-out: one queue per lcore, flow affinity',
    17: 'rte_hash: lock-free readers (RW_CONCURRENCY_LF)',
    18: 'LPM: longest-prefix match, next-hop index',
    19: 'Offloads: checksums, rte_eth_tx_prepare()',
    21: 'QoS: srTCM meters for policing',
    22: 'Performance: unlikely(), batching, cycles per packet'
  };
  var BLOCKS = [
    { code: 'eth = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);\net = rte_be_to_cpu_16(eth->ether_type);', ch: [7, 10],
      t: 'Find the headers', d: 'The frame starts at the mbuf data pointer. EtherType is big-endian on the wire, so it is converted once and compared with host-order constants.' },
    { code: 'if (unlikely(!same(eth->dst, my_mac[wire]) && !multicast(eth->dst)))\n    { l2_other++; free(m); return; }', ch: [10, 22],
      t: 'L2 check', d: 'Promiscuous mode delivers every frame; a router must only route frames sent to its own MAC. unlikely() keeps the hot path straight.' },
    { code: 'if (et == RTE_ETHER_TYPE_ARP) {\n    create = tip == my_ip[wire] && on_link(sip, wire);\n    neigh_learn(sip, sha, create); punt(C_ARP); }', ch: [10, 17, 18, 14],
      t: 'ARP: glean and punt', d: 'Any ARP may refresh a known neighbour; a new entry is created only for ARP addressed to the router whose sender is in a connected subnet of this port (an LPM lookup). The table is bounded and never ages, so this keeps floods from filling it. Readers are lock-free; the MAC is published with one atomic 64-bit store. The kernel answers.' },
    { code: 'rte_raw_cksum(ip, ihl) != 0xffff  -> bad_ip++', ch: [10],
      t: 'Validate the IPv4 header', d: 'RFC 1812 checks: version, IHL, total length within the frame, and the header checksum (a valid header sums to 0xFFFF in one\'s complement).' },
    { code: 'if (is_for_me(ip->dst_addr)) punt(ICMP or OTHER);', ch: [14, 9],
      t: 'For me? Punt to the tap', d: 'Router addresses are read with relaxed atomic loads (the shell may change them). Punted frames go to the tap port, whose kernel side owns the address.' },
    { code: 'if (unlikely(multicast(eth->dst))) { l2_mcast_drop++; free(m); return; }', ch: [10, 22],
      t: 'No routing of L2 broadcasts', d: 'RFC 1812: a unicast IP packet that arrived as a link-layer broadcast or multicast is not forwarded. It is dropped and counted.' },
    { code: 'if (ip->time_to_live <= 1) icmp_error(11, 0);', ch: [10, 21],
      t: 'TTL expiry', d: 'Builds an ICMP time-exceeded message from the offending header plus 8 bytes, rate-limited by an srTCM meter.' },
    { code: 'if (rte_lpm_lookup(lpm, dst, &nhid)) icmp_error(3, 0);\nnh = nh_tbl[nhid];', ch: [18, 14],
      t: 'Longest-prefix match', d: 'tbl24 answers most lookups in one memory access. The 24-bit result is an index into nh_tbl[], whose slots are recycled only after an RCU grace period.' },
    { code: 'ip->time_to_live--;\nip->hdr_checksum = cap_cksum_adjust(hc, old_w, new_w);', ch: [10, 19],
      t: 'TTL-- and RFC 1624', d: 'Patch the checksum for the one 16-bit word that changed instead of summing the header again. No offload needed: it is three additions.' },
    { code: 'if (!neigh_lookup(nhip, &mac)) { pend_add(...); return; }', ch: [17, 11],
      t: 'Neighbour lookup / park', d: 'A miss parks the packet (bounded per next hop) and sends ARP; pend_check() flushes or times out from the main loop, using TSC time.' },
    { code: 'eth->dst_addr = mac; eth->src_addr = my_mac[nh.port];\ntx_enqueue(wk, nh.port, m); st.fwd++;', ch: [8, 15, 13],
      t: 'Rewrite and transmit', d: 'Packets are buffered per output port and sent in bursts on this lcore\'s own queue. Counters are per lcore and summed only by the telemetry callback.' }
  ];

  function initPowers() {
    var root = CJ.$('#w-powers'); if (!root) return;
    var code = CJ.$('.pw-code', root), panel = CJ.$('.pw-panel', root), filt = CJ.$('.pw-filters', root);
    var els = [], filter = null;
    function show(i) {
      var b = BLOCKS[i];
      els.forEach(function (e, k) { e.classList.toggle('on', k === i); });
      panel.innerHTML = '<h4>' + b.t + '</h4><p>' + b.d + '</p><ul>' + b.ch.map(function (c) {
        return '<li><a href="../' + chDir(c) + '/index.html"><strong>ch' + c + '</strong></a>: ' + CH[c] + '</li>';
      }).join('') + '</ul>';
    }
    function applyFilter() {
      els.forEach(function (e, k) { e.classList.toggle('dim', filter != null && BLOCKS[k].ch.indexOf(filter) < 0); });
      CJ.$$('.pw-tag', root).forEach(function (t) { t.classList.toggle('on', +t.dataset.ch === filter); });
    }
    BLOCKS.forEach(function (b, i) {
      var e = document.createElement('button'); e.type = 'button'; e.className = 'pw-blk'; e.setAttribute('role', 'listitem');
      e.textContent = b.code;
      var tags = document.createElement('span'); tags.className = 'pw-tags';
      b.ch.forEach(function (c) {
        var t = document.createElement('span'); t.className = 'pw-tag'; t.dataset.ch = c; t.textContent = 'ch' + c;
        tags.appendChild(t);
      });
      e.appendChild(tags);
      e.addEventListener('click', function (ev) {
        var tg = ev.target.closest('.pw-tag');
        if (tg) { filter = filter === +tg.dataset.ch ? null : +tg.dataset.ch; applyFilter(); }
        show(i);
      });
      code.appendChild(e); els.push(e);
    });
    var all = {};
    BLOCKS.forEach(function (b) { b.ch.forEach(function (c) { all[c] = 1; }); });
    Object.keys(all).map(Number).sort(function (a, b) { return a - b; }).forEach(function (c) {
      var t = document.createElement('button'); t.type = 'button'; t.className = 'pw-tag'; t.dataset.ch = c; t.textContent = 'ch' + c;
      t.title = CH[c];
      t.addEventListener('click', function () { filter = filter === c ? null : c; applyFilter(); });
      filt.appendChild(t);
    });
    show(0);
  }
  var DIRS = ['', '01-why-kernel-bypass', '02-build-and-first-app', '03-eal-fundamentals', '04-memory-hugepages', '05-rings', '06-mempools',
    '07-mbufs', '08-ethdev-first-port', '09-virtual-devices-testpmd', '10-packet-headers-l2fwd', '11-eal-services-timers',
    '12-port-control-stats-events', '13-observability-debugging', '14-concurrency-atomics-rcu', '15-scale-out-rss-pipelines',
    '16-multi-process-capture', '17-hash-exact-match', '18-lpm-fib-acl', '19-offloads-gso-gro-frag', '20-rte-flow-steering',
    '21-qos-meter-sched', '22-performance-engineering'];
  function chDir(c) { return DIRS[c]; }

  /* ================================================================
     2. Forwarding step-through (predict, then step)
     ================================================================ */
  function initFwd() {
    var root = CJ.$('#w-fwd'); if (!root) return;
    var svg = CJ.$('svg', root);
    var selTtl = CJ.$('#fw-ttl'), selDst = CJ.$('#fw-dst'), chkN = CJ.$('#fw-neigh');
    var stepper = null;

    function build() {
      CJ.$$(':scope > .controls, :scope > .stepper-caption, :scope > .predict', root).forEach(function (e) { e.remove(); });
      /* Destroy the old stepper: it removes its keydown listener from
         #w-fwd, so arrow keys never drive a stale stepper. */
      if (stepper) { if (stepper.destroy) stepper.destroy(); else stepper.pause(); stepper = null; }
      var ttl = +selTtl.value, dstS = selDst.value, known = chkN.checked;
      var src = ipNum('10.30.1.2'), dst = ipNum(dstS);
      var w = [0x4500, 0x0030, 0x1234, 0x4000, (ttl << 8) | 17, 0, src >>> 16, src & 0xffff, dst >>> 16, dst & 0xffff];
      var hc = cksum(w); w[5] = hc;
      var oldW = (ttl << 8) | 17, newW = ((ttl - 1) << 8) | 17;
      var hc2 = rfc1624(hc, oldW, newW);
      var full = cksum([0x4500, 0x0030, 0x1234, 0x4000, newW, 0, src >>> 16, src & 0xffff, dst >>> 16, dst & 0xffff]);
      var route = dstS === '10.30.2.2' ? 1 : (dstS === '10.30.99.1' ? 2 : -1);
      var nhip = route === 2 ? '10.30.2.2' : dstS;

      var steps = [];
      function hl(ctx, keys, on) { keys.forEach(function (k) { var r = ctx.data.R[k]; if (r) r.classList.toggle('svg-highlight', !!on); }); }
      function setV(ctx, k, v, cls) { var t = ctx.data.V[k]; t.textContent = v; if (cls) t.setAttribute('class', 'svg-label mono small ' + cls); }
      function out(ctx, line1, line2, cls) {
        ctx.data.out.rect.setAttribute('class', 'svg-box ' + (cls || 'c7'));
        ctx.data.o1.textContent = line1; ctx.data.o2.textContent = line2 || '';
      }

      steps.push({ caption: 'A UDP datagram from ns1 (10.30.1.2) arrives on <strong>wire port 0</strong>. Its Ethernet destination is the router\'s port-0 MAC, because ns1 resolved its default gateway 10.30.1.1 by ARP, and the kernel answered through the tap with that MAC.',
        run: function (ctx, cur) { hl(ctx, ['dmac', 'smac'], cur); out(ctx, 'rx_burst(port 0, queue 0)', 'route_one(wk, wire 0, m)', 'c3'); } });
      steps.push({ caption: 'L2 check: the destination MAC is ours, and EtherType 0x0800 means IPv4 (not ARP, not something to punt).',
        run: function (ctx, cur) { hl(ctx, ['dmac', 'et'], cur); setV(ctx, 'dmac', 'mac(ch30a)  = ours', 'c2t'); } });
      steps.push({ caption: 'Validation: version 4, IHL 5 (20 bytes), total length 48 fits the frame, and the one\'s-complement sum of all ten header words including the checksum is <code>' + hex4(sum1c(w)) + '</code>, so the header is intact. Not one of the router\'s addresses, so it is transit traffic.',
        run: function (ctx, cur) { hl(ctx, ['ttl', 'ck', 'sip', 'dip'], cur); ctx.data.calc.textContent = 'sum(10 header words) = ' + hex4(sum1c(w)) + '  -> valid'; } });
      if (ttl <= 1) {
        steps.push({ caption: 'TTL is ' + ttl + '. Leaving with TTL 0 is not allowed, so the packet dies here. The router builds an ICMP <strong>time exceeded</strong> (type 11, code 0) containing the original IP header plus its first 8 bytes, and sends it back out of port 0 to 10.30.1.2, if the error meter has tokens. The original mbuf is freed; <code>ttl_exceeded++</code>.',
          predict: { question: 'TTL on arrival is 1. What does the router do?', options: ['Forward it with TTL 0', 'Drop it and send ICMP time exceeded to 10.30.1.2', 'Drop it silently'], answer: 1,
            explain: 'RFC 1812: a router must not forward a packet whose TTL would reach 0, and should send ICMP type 11 code 0 to the source (rate-limited). This is what traceroute relies on.' },
          run: function (ctx, cur) { hl(ctx, ['ttl'], cur); setV(ctx, 'ttl', ttl + '  -> expired', 'c4t'); out(ctx, 'ICMP 11/0 -> 10.30.1.2 via port 0', 'ttl_exceeded++, mbuf freed', 'c4'); } });
      } else {
        steps.push({ caption: 'TTL is ' + ttl + ', greater than 1: the packet may be forwarded. Next, the routing table.',
          run: function (ctx, cur) { hl(ctx, ['ttl'], cur); } });
        if (route < 0) {
          steps.push({ caption: '<code>rte_lpm_lookup(10.30.77.7)</code> finds no prefix that covers the address (there is no default route in this table). The router sends ICMP <strong>destination unreachable, net unreachable</strong> (type 3, code 0) to the source and frees the packet; <code>no_route++</code>.',
            predict: { question: 'Which LPM entry matches 10.30.77.7?', options: ['10.30.1.0/24', '10.30.99.0/24', 'none of them'], answer: 2,
              explain: '10.30.77.7 is in none of the three /24 prefixes. Without a default route (0.0.0.0/0) the lookup returns -ENOENT.' },
            run: function (ctx, cur) { hl(ctx, ['dip'], cur); ctx.data.lpmMiss.textContent = 'lookup 10.30.77.7: -ENOENT'; out(ctx, 'ICMP 3/0 -> 10.30.1.2 via port 0', 'no_route++, mbuf freed', 'c4'); } });
        } else {
          steps.push({ caption: '<code>rte_lpm_lookup(' + dstS + ')</code> returns next-hop index <strong>' + (route === 1 ? 1 : 2) + '</strong>: <code>nh_tbl[' + (route === 1 ? 1 : 2) + ']</code> = port 1, ' + (route === 1 ? 'gateway 0 (directly connected: the next hop is the destination itself).' : 'gateway 10.30.2.2 (a route the kernel learned; the next hop is ns2).'),
            predict: { question: 'Which LPM entry matches ' + dstS + '?', options: ['10.30.1.0/24 (nh 0)', '10.30.2.0/24 (nh 1)', '10.30.99.0/24 (nh 2)', 'none'], answer: route,
              explain: route === 1 ? '10.30.2.2 is inside 10.30.2.0/24, a connected route on tap1 mirrored into the LPM as next hop 1 (port 1, no gateway).' : '10.30.99.1 is inside 10.30.99.0/24, which was added in the kernel with "via 10.30.2.2" and mirrored over netlink.' },
            run: function (ctx, cur) { hl(ctx, ['dip', 'lpm' + route], cur); } });
          steps.push({ caption: 'TTL&minus;&minus;. TTL is the high byte of the 16-bit word it shares with the protocol (17 = UDP), so that word goes from <code>' + hex4(oldW) + '</code> to <code>' + hex4(newW) + '</code>. RFC 1624: <code>HC\' = ~(~HC + ~m + m\')</code> = <code>~(~' + hex4(hc) + ' + ~' + hex4(oldW) + ' + ' + hex4(newW) + ')</code> = <strong><code>' + hex4(hc2) + '</code></strong>. Summing the whole header again gives ' + hex4(full) + ': the same.',
            predict: { question: 'The checksum was ' + hex4(hc) + '. TTL drops by one. What is the new checksum?', options: [hex4(hc2), hex4((hc - 0x0100) & 0xffff), hex4(hc)], answer: 0,
              explain: 'The word value dropped by 0x0100, so its one\'s-complement sum dropped by 0x0100 and the checksum (its complement) rises by 0x0100, with an end-around carry if it overflows.' },
            run: function (ctx, cur) {
              hl(ctx, ['ttl', 'ck'], cur); setV(ctx, 'ttl', (ttl - 1) + '  (word ' + hex4(newW) + ')', 'c2t'); setV(ctx, 'ck', hex4(hc2) + '  (was ' + hex4(hc) + ')', 'c2t');
              ctx.data.calc.textContent = '~(~' + hex4(hc) + ' + ~' + hex4(oldW) + ' + ' + hex4(newW) + ') = ' + hex4(hc2);
            } });
          if (known) {
            steps.push({ caption: 'Neighbour lookup for the next hop ' + nhip + ': the hash has its MAC (learned from ns2\'s ARP). The Ethernet header is rewritten: destination = mac(ch30d), source = the router\'s port-1 MAC.',
              run: function (ctx, cur) { hl(ctx, ['nb1', 'dmac', 'smac'], cur); setV(ctx, 'dmac', 'mac(ch30d)  (ns2)', 'c2t'); setV(ctx, 'smac', 'mac(ch30c)  (router port 1)', 'c2t'); } });
            steps.push({ caption: 'The packet is buffered for port 1 on this lcore\'s Tx queue and leaves in the next burst; <code>fwd++</code>. Nothing else in the packet was touched: the UDP checksum covers neither TTL nor MACs.',
              run: function (ctx, cur) { out(ctx, 'tx_burst(port 1) -> ns2', 'fwd++ (TTL ' + (ttl - 1) + ', ck ' + hex4(hc2) + ')', 'c2'); } });
          } else {
            steps.push({ caption: 'Neighbour lookup for ' + nhip + ' misses: nobody has told us its MAC yet. The packet is <strong>parked</strong> in this lcore\'s pending table (at most 4 per next hop), and an ARP request "who has ' + nhip + '?" goes out of port 1 at once; <code>pend_queued++</code>.',
              predict: { question: 'No MAC is known for ' + nhip + '. What does route_one() do with the packet?', options: ['Send it to the broadcast MAC', 'Park it and send an ARP request', 'Punt it to the kernel'], answer: 1,
                explain: 'Our policy: park up to 4 packets per next hop, ARP immediately, re-ARP every 250 ms, give up after 1 s with ICMP host unreachable. Broadcasting data would be a serious bug.' },
              run: function (ctx, cur) { hl(ctx, ['nb1'], cur); ctx.data.nbv.textContent = '(missing)'; out(ctx, 'parked in pend[], ARP who-has ' + nhip, 'pend_queued++', 'c5'); } });
            steps.push({ caption: 'ns2 answers the ARP. The reply is gleaned into the neighbour hash (and punted, so the kernel learns too). On the next pass <code>pend_check()</code> finds the MAC, rewrites the parked packet and sends it; <code>pend_flushed++</code>. Had nobody answered within 1 s, the sender would get ICMP 3/1 (host unreachable).',
              run: function (ctx, cur) { hl(ctx, ['nb1', 'dmac', 'smac'], cur); ctx.data.nbv.textContent = 'mac(ch30d), port 1'; setV(ctx, 'dmac', 'mac(ch30d)  (ns2)', 'c2t'); setV(ctx, 'smac', 'mac(ch30c)  (router port 1)', 'c2t'); out(ctx, 'tx_burst(port 1) -> ns2', 'pend_flushed++, fwd++', 'c2'); } });
          }
        }
      }

      stepper = new CJ.Stepper(root, {
        steps: steps, interval: 2600,
        reset: function (ctx) {
          S.clear(svg);
          var R = ctx.data.R = {}, V = ctx.data.V = {};
          S.text(svg, 10, 18, 'packet (IPv4 + UDP, 48 bytes)', 'svg-label small bold');
          var rows = [['dmac', 'eth dst', 'mac(ch30a)'], ['smac', 'eth src', 'mac(ch30b)  (ns1)'], ['et', 'ether_type', '0x0800 (IPv4)'],
            ['ttl', 'TTL | proto', ttl + ' | 17  (word ' + hex4(oldW) + ')'], ['ck', 'hdr_checksum', hex4(hc)], ['sip', 'src', '10.30.1.2'], ['dip', 'dst', dstS]];
          rows.forEach(function (r, i) {
            var y = 28 + i * 30;
            R[r[0]] = S.rect(svg, 10, y, 270, 26, 'svg-box c3', { rx: 4 });
            S.text(svg, 18, y + 17, r[1], 'svg-label small muted');
            V[r[0]] = S.text(svg, 104, y + 17, r[2], 'svg-label mono small');
          });
          ctx.data.calc = S.text(svg, 10, 254, '', 'svg-label mono small');
          S.text(svg, 300, 18, 'LPM (mirrored from the kernel)', 'svg-label small bold');
          [['10.30.1.0/24', 'nh 0: port 0, direct'], ['10.30.2.0/24', 'nh 1: port 1, direct'], ['10.30.99.0/24', 'nh 2: p1 via 10.30.2.2']].forEach(function (r, i) {
            var y = 28 + i * 30;
            R['lpm' + i] = S.rect(svg, 300, y, 220, 26, 'svg-box c2', { rx: 4 });
            S.text(svg, 308, y + 17, r[0], 'svg-label mono small');
            S.text(svg, 404, y + 17, r[1], 'svg-label small');
          });
          ctx.data.lpmMiss = S.text(svg, 300, 134, '', 'svg-label mono small c4t');
          S.text(svg, 540, 18, 'neighbour hash', 'svg-label small bold');
          R.nb0 = S.rect(svg, 540, 28, 170, 26, 'svg-box c5', { rx: 4 });
          S.text(svg, 548, 45, '10.30.1.2', 'svg-label mono small'); S.text(svg, 616, 45, 'mac(ch30b), p0', 'svg-label small');
          R.nb1 = S.rect(svg, 540, 58, 170, 26, 'svg-box c5' + (known ? '' : ' dashed'), { rx: 4 });
          S.text(svg, 548, 75, '10.30.2.2', 'svg-label mono small');
          ctx.data.nbv = S.text(svg, 616, 75, known ? 'mac(ch30d), p1' : '(not learned)', 'svg-label small');
          var o = ctx.data.out = S.group(svg);
          o.rect = S.rect(o, 300, 200, 410, 56, 'svg-box c7');
          ctx.data.o1 = S.text(o, 312, 222, '', 'svg-label small bold');
          ctx.data.o2 = S.text(o, 312, 242, '', 'svg-label mono small');
          S.text(svg, 300, 190, 'result', 'svg-label small bold');
          S.text(svg, 10, 290, 'mac(x) = the MAC of veth x; ns1 = ch30b, router wires = ch30a/ch30c, ns2 = ch30d', 'svg-label small muted');
        }
      });
    }
    [selTtl, selDst, chkN].forEach(function (e) { e.addEventListener('change', build); });
    build();
  }

  /* ================================================================
     3. Exception path animation
     ================================================================ */
  function initExc() {
    var root = CJ.$('#w-exc'); if (!root) return;
    var svg = CJ.$('svg', root);
    var P = { ns1: [60, 90], p0: [200, 90], lc: [360, 90], p1: [520, 90], ns2: [660, 90], t0: [250, 190], k: [360, 255], t1: [470, 190] };
    function draw() {
      S.clear(svg);
      S.box(svg, 10, 66, 100, 48, 'ns1', 'c7');
      S.box(svg, 610, 66, 100, 48, 'ns2', 'c7');
      S.box(svg, 160, 70, 80, 40, 'wire 0', 'c4');
      S.box(svg, 480, 70, 80, 40, 'wire 1', 'c4');
      S.box(svg, 290, 62, 140, 56, 'data lcore', 'c1');
      S.box(svg, 205, 172, 90, 36, 'ch30tap0', 'c6');
      S.box(svg, 425, 172, 90, 36, 'ch30tap1', 'c6');
      S.box(svg, 260, 236, 200, 38, 'kernel (ch30nsr)', 'c6');
      S.line(svg, 110, 90, 160, 90); S.line(svg, 240, 90, 290, 90); S.line(svg, 430, 90, 480, 90); S.line(svg, 560, 90, 610, 90);
      S.line(svg, 330, 118, 260, 172); S.line(svg, 390, 118, 460, 172); S.line(svg, 250, 208, 300, 236); S.line(svg, 470, 208, 420, 236);
      S.text(svg, 360, 30, 'fast path: wire <-> lcore <-> wire', 'svg-label small center muted');
      S.text(svg, 160, 150, 'punt / inject', 'svg-label small center muted');
      layer = S.group(svg);
    }
    var layer, pkts = [], counters = { fwd: 0, punt: 0, inj: 0, icmp: 0 }, lastUser = -1e9, demoIdx = 0, demoNext = 0.5;
    var KIND = {
      arp: { lab: 'ARP', path: ['ns1', 'p0', 'lc', 't0', 'k'], at: { lc: 'punt' }, reply: { lab: 'ARP', path: ['k', 't0', 'lc', 'p0', 'ns1'], at: { lc: 'inj' } },
        note: 'ARP for 10.30.1.1: the lcore gleans ns1\'s MAC into the neighbour hash, then punts the frame (class arp) to ch30tap0. The kernel owns 10.30.1.1 and answers with the tap\'s MAC, which equals the wire\'s; the lcore injects the reply unchanged on wire 0.' },
      ping: { lab: 'ICMP', path: ['ns1', 'p0', 'lc', 't0', 'k'], at: { lc: 'punt' }, reply: { lab: 'ICMP', path: ['k', 't0', 'lc', 'p0', 'ns1'], at: { lc: 'inj' } },
        note: 'Ping to the router: IPv4 addressed to one of our IPs, class icmp. The kernel\'s echo reply comes back through the tap and is injected.' },
      tcp: { lab: 'SYN', path: ['ns1', 'p0', 'lc', 't0', 'k'], at: { lc: 'punt' }, reply: { lab: 'ACK', path: ['k', 't0', 'lc', 'p0', 'ns1'], at: { lc: 'inj' } },
        note: 'TCP to the router: class other. The kernel\'s TCP stack does the handshake; DPDK never parses TCP. (T1b measured a ' + num(D.tcp_ms, 3) + ' ms connect through this path.)' },
      udp: { lab: 'UDP', path: ['ns1', 'p0', 'lc', 'p1', 'ns2'], at: { lc: 'fwd' },
        note: 'Transit: validate, LPM, TTL-- with RFC 1624, MAC rewrite, out of wire 1. The kernel never sees it.' },
      ttl1: { lab: 'TTL1', path: ['ns1', 'p0', 'lc'], at: {}, reply: { lab: '11/0', path: ['lc', 'p0', 'ns1'], at: { p0: 'icmp' }, cls: 'c4' },
        note: 'TTL 1: dies in the lcore, which itself builds ICMP time exceeded (rate-limited) and sends it back to the source. The kernel is not involved.' },
      noroute: { lab: 'UDP', path: ['ns1', 'p0', 'lc'], at: {}, reply: { lab: '3/0', path: ['lc', 'p0', 'ns1'], at: { p0: 'icmp' }, cls: 'c4' },
        note: '10.30.77.7: the LPM has no covering prefix, so the lcore sends ICMP net unreachable back to ns1.' }
    };
    var order = ['udp', 'arp', 'ping', 'udp', 'ttl1', 'tcp', 'noroute'];
    function spawn(spec, cls) {
      var pts = spec.path.map(function (k) { return P[k]; });
      var g = S.packet(layer, pts[0][0], pts[0][1], 34, 16, cls || spec.cls || (spec.lab === 'UDP' ? '' : 'c5'), spec.lab);
      g.setAttribute('class', '');
      pkts.push({ g: g, pts: pts, keys: spec.path, seg: 0, u: 0, spec: spec });
    }
    function send(kind, user) {
      var k = KIND[kind]; if (!k) return;
      spawn(k, kind === 'udp' ? '' : (k.lab === 'ARP' ? 'c2' : (kind === 'ttl1' || kind === 'noroute' ? '' : 'c5')));
      CJ.$('#ex-note').textContent = k.note;
      if (user) lastUser = anim.t;
    }
    function bump(c) {
      counters[c]++;
      var id = { fwd: 'ex-fwd', punt: 'ex-punt', inj: 'ex-inj', icmp: 'ex-icmp' }[c];
      CJ.$('#' + id).textContent = counters[c];
    }
    var anim = new CJ.Animator({
      root: root, autoplay: 'visible',
      onReset: function () {
        draw(); pkts = []; counters = { fwd: 0, punt: 0, inj: 0, icmp: 0 }; demoNext = 0.5; demoIdx = 0; lastUser = -1e9;
        ['ex-fwd', 'ex-punt', 'ex-inj', 'ex-icmp'].forEach(function (id) { var e = CJ.$('#' + id); if (e) e.textContent = '0'; });
        var n = CJ.$('#ex-note'); if (n) n.textContent = 'Pick a packet to send from ns1, or press Play to watch a demo sequence.';
      },
      onFrame: function (dt, t) {
        if (t >= demoNext && t - lastUser > 6) { send(order[demoIdx++ % order.length], false); demoNext = t + 2.6; }
        var keep = [];
        pkts.forEach(function (p) {
          var a = p.pts[p.seg], b = p.pts[p.seg + 1];
          var len = Math.hypot(b[0] - a[0], b[1] - a[1]) || 1;
          p.u += dt * 170 / len;
          while (p.u >= 1 && p.seg < p.pts.length - 1) {
            p.u -= 1; p.seg++;
            var key = p.keys[p.seg];
            if (p.spec.at[key]) bump(p.spec.at[key]);
            if (p.seg === p.pts.length - 1) break;
            a = p.pts[p.seg]; b = p.pts[p.seg + 1];
          }
          if (p.seg >= p.pts.length - 1) {
            p.g.remove();
            if (p.spec.reply) spawn(p.spec.reply, p.spec.reply.cls || (p.spec.reply.lab === 'ARP' ? 'c2' : 'c5'));
            return;
          }
          a = p.pts[p.seg]; b = p.pts[p.seg + 1];
          S.moveTo(p.g, a[0] + (b[0] - a[0]) * p.u, a[1] + (b[1] - a[1]) * p.u);
          keep.push(p);
        });
        pkts = keep.concat(pkts.filter(function (p) { return keep.indexOf(p) < 0 && p.seg < p.pts.length - 1; }));
      }
    });
    CJ.$$('.ex-btns button[data-kind]', root).forEach(function (b) {
      b.addEventListener('click', function () { send(b.dataset.kind, true); if (!anim.running) anim.play(); });
    });
  }

  /* ================================================================
     4. Control-plane sync stepper (netlink -> LPM under RCU)
     ================================================================ */
  function initSync() {
    var root = CJ.$('#w-sync'); if (!root) return;
    function draw(ctx) {
      var svg = ctx.svg, d = ctx.data; S.clear(svg);
      S.text(svg, 10, 18, 'kernel (ch30nsr)', 'svg-label small bold');
      d.kr = S.rect(svg, 10, 26, 200, 90, 'svg-box c6');
      d.k1 = S.text(svg, 18, 46, '10.30.1.0/24 dev ch30tap0', 'svg-label mono small');
      d.k2 = S.text(svg, 18, 66, '10.30.2.0/24 dev ch30tap1', 'svg-label mono small');
      d.k3 = S.text(svg, 18, 86, '', 'svg-label mono small');
      d.cmd = S.text(svg, 18, 106, '', 'svg-label mono small c1t');
      d.msgR = S.rect(svg, 10, 140, 200, 70, 'svg-box c7 dashed');
      S.text(svg, 18, 156, 'netlink message', 'svg-label small bold');
      d.m1 = S.text(svg, 18, 176, '', 'svg-label mono small');
      d.m2 = S.text(svg, 18, 196, '', 'svg-label mono small');
      d.thr = S.box(svg, 250, 140, 120, 70, 'nl_sync thread', 'c2');
      d.ta = S.arrow(svg, 210, 175, 248, 175, 'c2');
      d.ta.style.opacity = 0.25;
      S.text(svg, 400, 18, 'rte_lpm', 'svg-label small bold');
      d.lpm = [];
      for (var i = 0; i < 3; i++) {
        var y = 26 + i * 28;
        var r = S.rect(svg, 400, y, 150, 24, 'svg-box c2', { rx: 4 });
        var t = S.text(svg, 408, y + 16, '', 'svg-label mono small');
        d.lpm.push({ r: r, t: t });
      }
      d.lpm[0].t.textContent = '10.30.1.0/24 -> 0'; d.lpm[1].t.textContent = '10.30.2.0/24 -> 1';
      d.lpm[2].r.style.opacity = 0.3;
      S.text(svg, 570, 18, 'nh_tbl[]', 'svg-label small bold');
      d.nh = [];
      for (i = 0; i < 3; i++) {
        y = 26 + i * 28;
        r = S.rect(svg, 570, y, 140, 24, 'svg-box c5', { rx: 4 });
        t = S.text(svg, 578, y + 16, '', 'svg-label mono small');
        d.nh.push({ r: r, t: t });
      }
      d.nh[0].t.textContent = '0: port 0, direct'; d.nh[1].t.textContent = '1: port 1, direct'; d.nh[2].t.textContent = '2: free';
      d.nh[2].r.style.opacity = 0.4;
      S.text(svg, 400, 128, 'data lcores (RCU readers)', 'svg-label small bold');
      d.lc = [];
      for (i = 0; i < 2; i++) {
        var g = S.box(svg, 400 + i * 160, 140, 150, 44, 'lcore ' + (i + 1), 'c1');
        var q = S.text(svg, 475 + i * 160, 200, 'quiescent states: 0', 'svg-label small center');
        var h = S.text(svg, 475 + i * 160, 220, '', 'svg-label mono small center');
        d.lc.push({ g: g, q: q, h: h, n: 0 });
      }
      d.note = S.text(svg, 10, 248, '', 'svg-label small');
    }
    function qs(d, i, k) { d.lc[i].n += k; d.lc[i].q.textContent = 'quiescent states: ' + d.lc[i].n; }
    var steps = [
      { caption: 'Start: the kernel has two connected routes (one per tap address). At startup the sync thread subscribed to <code>RTMGRP_IPV4_ROUTE</code> and dumped the table, so the LPM mirrors them as next hops 0 and 1. Both lcores keep reporting quiescent states, once per loop.',
        run: function (ctx) { qs(ctx.data, 0, 5); qs(ctx.data, 1, 5); } },
      { caption: 'An administrator (or a routing daemon) runs <code>ip route add 10.30.99.0/24 via 10.30.2.2</code>. The kernel validates it: the gateway is on ch30tap1\'s subnet, so the output interface is ch30tap1.',
        run: function (ctx, cur) { var d = ctx.data; d.k3.textContent = '10.30.99.0/24 via 10.30.2.2'; d.cmd.textContent = cur ? '# ip route add ...' : ''; if (cur) d.kr.classList.add('svg-highlight'); } },
      { caption: 'The kernel multicasts <code>RTM_NEWROUTE</code> to every subscriber. Attributes: <code>RTA_DST</code>, <code>rtm_dst_len</code> 24, <code>RTA_GATEWAY</code>, <code>RTA_OIF</code> = ifindex of ch30tap1. <code>nl_handle()</code> keeps only main-table unicast routes whose OIF is one of our taps, and maps tap1 back to wire port 1.',
        run: function (ctx, cur) { var d = ctx.data; d.m1.textContent = 'RTM_NEWROUTE 10.30.99.0/24'; d.m2.textContent = 'gw 10.30.2.2 oif ch30tap1'; d.ta.style.opacity = 1; if (cur) d.msgR.classList.add('svg-highlight'); } },
      { caption: 'The thread (the only writer) takes a free next-hop slot, fills it <em>first</em> (port 1, gateway 10.30.2.2), issues a release fence, and only then calls <code>rte_lpm_add(lpm, 10.30.99.0, 24, 2)</code>. Program order alone is not enough: some LPM stores are relaxed, so on Arm a reader could otherwise see index 2 before the slot\'s contents. With the fence (and the reader\'s address dependency nhid &rarr; nh_tbl[nhid]) a reader that sees index 2 finds a complete entry on every CPU. lcore 1 now routes a packet to 10.30.99.1 using nh 2.',
        run: function (ctx, cur) {
          var d = ctx.data; d.nh[2].t.textContent = '2: p1 via 10.30.2.2'; d.nh[2].r.style.opacity = 1;
          d.lpm[2].t.textContent = '10.30.99.0/24 -> 2'; d.lpm[2].r.style.opacity = 1;
          if (cur) { d.nh[2].r.classList.add('svg-highlight'); d.lpm[2].r.classList.add('svg-highlight'); }
          qs(d, 0, 3); qs(d, 1, 3); d.lc[0].h.textContent = 'holds nh 2 (pkt to 10.30.99.1)';
        } },
      { caption: '<code>ip route del 10.30.99.0/24</code>: <code>RTM_DELROUTE</code> arrives and the thread calls <code>rte_lpm_delete()</code>. New lookups miss now. But lcore 1 read index 2 a moment ago and is still in the middle of that packet.',
        predict: { question: 'The route is gone from the LPM. May the thread reuse slot 2 for another route right now?', options: ['Yes, the LPM no longer points to it', 'No, a reader may still hold index 2', 'Only if lcore 2 is idle'], answer: 1,
          explain: 'Removing the pointer stops new readers, not readers already holding it. If slot 2 were overwritten now, lcore 1 could send its packet to the new route\'s port and gateway.' },
        run: function (ctx, cur) {
          var d = ctx.data; d.k3.textContent = ''; d.cmd.textContent = cur ? '# ip route del 10.30.99.0/24' : '';
          d.m1.textContent = 'RTM_DELROUTE 10.30.99.0/24'; d.m2.textContent = 'oif ch30tap1'; d.ta.style.opacity = 1;
          d.lpm[2].t.textContent = '(deleted)'; d.lpm[2].r.style.opacity = 0.3;
          if (cur) { d.lpm[2].r.classList.add('svg-highlight'); d.lc[0].g.rect.classList.add('svg-highlight'); }
          d.nh[2].t.textContent = '2: may be in use';
        } },
      { caption: '<code>rte_rcu_qsbr_synchronize()</code>: the thread notes the current token and waits until every registered reader has reported a quiescent state after it. lcore 2 reports one at once; lcore 1 finishes its packet, ends its loop iteration and reports too. Measured here: ' + num(D.grace_us, 0.8) + ' microseconds, because both lcores poll without sleeping.',
        run: function (ctx, cur) {
          var d = ctx.data; d.lpm[2].t.textContent = '(deleted)'; d.lpm[2].r.style.opacity = 0.3;
          qs(d, 0, 1); qs(d, 1, 1); d.lc[0].h.textContent = 'done with nh 2'; if (cur) d.thr.rect.classList.add('svg-highlight');
          d.note.textContent = 'grace period: both readers passed a quiescent state after the delete';
        } },
      { caption: 'Now no reader can hold index 2, so the slot is marked free and can be reused. <code>rte_lpm_rcu_qsbr_add()</code> does the same internally for the LPM\'s own tbl8 groups (defer queue mode). No data lcore ever took a lock.',
        run: function (ctx, cur) { var d = ctx.data; d.nh[2].t.textContent = '2: free'; d.nh[2].r.style.opacity = 0.4; if (cur) d.nh[2].r.classList.add('svg-highlight'); d.lc[0].h.textContent = ''; } }
    ];
    new CJ.Stepper(root, { steps: steps, interval: 3000, reset: function (ctx) { draw(ctx); ctx.data.lc.forEach(function (l) { l.n = 0; }); } });
  }

  /* ================================================================
     5. CoPP cost model (built from the measured rounds)
     CoPP off: the af_packet ring overflowed in every round, so the
     lcore was saturated and COFF (cycles per received + punted frame)
     is a real measurement. CoPP on: the lcore kept up with everything
     the flooder sent, so RMAX is only a LOWER bound on its capacity and
     AUB = avail / RMAX only an UPPER bound on the cost per frame. The
     model therefore never predicts ring drops with CoPP on: above RMAX
     it says "not measured".
     ================================================================ */
  function initCopp() {
    var root = CJ.$('#w-copp'); if (!root) return;
    var svg = CJ.$('svg', root);
    var rate = CJ.$('#cp-rate'), cir = CJ.$('#cp-cir'), on = CJ.$('#cp-on');
    var HZ = num(D.hz, 2.7e9), POLL = num(D.tap_on, 11.1) / 100, ARPB = 42;
    var AVAIL = HZ * (1 - POLL);
    var RMAX = num(D.on_rmax, 1.2e6), AUB = AVAIL / RMAX;
    var COFF = AVAIL / num(D.off_rx, 6e5);
    var ON_K = Math.round(num(D.on_flood_med, 1.23e6) / 1000), OFF_K = Math.round(num(D.off_flood_med, 1.59e6) / 1000);
    cir.min = 420; cir.max = 420000; cir.step = 6; cir.value = 6000;
    rate.value = ON_K;
    function model() {
      var F = +rate.value * 1000;
      if (!on.checked) {             /* measured at saturation: a real capacity */
        var R = Math.min(F, AVAIL / COFF);
        return { F: F, R: R, P: R, miss: F - R, rxc: R * COFF, pc: 0, free: AVAIL - R * COFF, known: true, bound: false };
      }
      var P = Math.min(F, +cir.value / ARPB);
      var rxc = (F - P) * AUB, pc = P * COFF, used = rxc + pc;
      if (F <= RMAX && used <= AVAIL)
        return { F: F, R: F, P: P, miss: 0, rxc: rxc, pc: pc, free: AVAIL - used, known: true, bound: true };
      return { F: F, R: NaN, P: P, miss: NaN, rxc: Math.min(rxc, AVAIL - Math.min(pc, AVAIL)), pc: Math.min(pc, AVAIL), free: NaN, known: false, bound: true };
    }
    function render() {
      var m = model();
      CJ.$('#cp-rate-o').textContent = CJ.fmt(+rate.value) + ' kpps';
      CJ.$('#cp-cir-o').textContent = CJ.fmt(+cir.value) + ' B/s';
      cir.disabled = !on.checked;
      S.clear(svg);
      S.text(svg, 10, 18, 'data lcore, 2.7 GHz: where the cycles go (model' + (m.bound ? '; CoPP-on costs are upper bounds' : '') + ')', 'svg-label small bold');
      var x = 10, W = 700;
      var segs = [['tap polling', HZ * POLL, 'c6', ''],
        [on.checked ? 'receive + meter (at most)' : 'receive + punt + inject', m.rxc, 'c3', m.known ? '' : ' dashed'],
        ['punt to tap + inject reply', m.pc, 'c4', ''],
        [m.known ? (m.bound ? 'free (at least)' : 'free') : 'not measured', m.known ? Math.max(0, m.free) : Math.max(0, AVAIL - m.rxc - m.pc), 'c7', m.known ? '' : ' dashed']];
      segs.forEach(function (s) {
        var w = W * s[1] / HZ; if (w < 0.5) return;
        S.rect(svg, x, 30, w, 44, 'svg-box ' + s[2] + s[3], { rx: 0 });
        if (w > 70) S.text(svg, x + w / 2, 52, Math.round(100 * s[1] / HZ) + '%', 'svg-label small center bold');
        x += w;
      });
      segs.forEach(function (s, i) {
        var lx = 10 + i * 178;
        S.rect(svg, lx, 86, 12, 12, 'svg-box ' + s[2], { rx: 2 });
        S.text(svg, lx + 18, 96, s[0], 'svg-label small');
      });
      S.text(svg, 10, 128, 'flood offered vs taken (frames/s)', 'svg-label small bold');
      if (m.known) {
        var mx = Math.max(m.F, 1);
        S.rect(svg, 10, 138, 700 * m.R / mx, 22, 'svg-box c3', { rx: 0 });
        if (m.miss > 0) S.rect(svg, 10 + 700 * m.R / mx, 138, 700 * m.miss / mx, 22, 'svg-box c4 dashed', { rx: 0 });
        S.text(svg, 14, 178, 'received by the lcore: ' + CJ.fmt(Math.round(m.R / 1000)) + 'k/s', 'svg-label small');
        S.text(svg, 706, 178, m.miss > 0 ? 'dropped in the af_packet ring (imissed): ' + CJ.fmt(Math.round(m.miss / 1000)) + 'k/s' : 'no ring drops', 'svg-label small ' + (m.miss > 0 ? 'c4t' : 'c2t'), { 'text-anchor': 'end' });
      } else {
        var wk = 700 * Math.min(1, RMAX / m.F);
        S.rect(svg, 10, 138, wk, 22, 'svg-box c3', { rx: 0 });
        S.rect(svg, 10 + wk, 138, 700 - wk, 22, 'svg-box c7 dashed', { rx: 0 });
        S.text(svg, 14, 178, 'kept up in the test: up to ' + CJ.fmt(Math.round(RMAX / 1000)) + 'k/s', 'svg-label small');
        S.text(svg, 706, 178, 'beyond that: not measured', 'svg-label small muted', { 'text-anchor': 'end' });
      }
      S.text(svg, 10, 202, 'punted to the kernel: ' + CJ.fmt(Math.round(m.P)) + '/s', 'svg-label small muted');
      CJ.$('#cp-rx').textContent = m.known ? CJ.fmt(Math.round(m.R)) : '?';
      var mi = CJ.$('#cp-miss'); mi.textContent = m.known ? CJ.fmt(Math.round(m.miss)) : '?'; mi.classList.toggle('bad', m.known && m.miss > 0);
      CJ.$('#cp-punt').textContent = CJ.fmt(Math.round(m.P));
      CJ.$('#cp-left').textContent = m.known ? (m.bound ? '≥ ' : '') + Math.round(100 * Math.max(0, m.free) / HZ) : '?';
      var note;
      if (!m.known) note = 'Past the measured range. With CoPP on, the test never offered more than ' + CJ.fmt(Math.round(RMAX / 1000)) + 'k frames/s and the lcore received all of it, so its real capacity is unknown: the model cannot say whether the ring would overflow here. Finding out needs a faster flood (several flooder processes).';
      else if (m.miss > 0) note = 'The lcore cannot keep up: every frame is punted and answered (about ' + CJ.fmt(Math.round(COFF)) + ' cycles each, measured at saturation), so the kernel drops ' + CJ.fmt(Math.round(m.miss / 1000)) + 'k frames/s at the socket ring, and any innocent traffic sharing that ring is dropped with them.';
      else if (m.bound) note = 'Within the measured range: the lcore received everything up to ' + CJ.fmt(Math.round(RMAX / 1000)) + 'k frames/s with CoPP on. The flooder, not the lcore, was the limit, so ' + CJ.fmt(Math.round(AUB)) + ' cycles per frame is an upper bound and the free time shown is a lower bound.';
      else note = 'The lcore keeps up: about ' + Math.round(100 * m.free / HZ) + '% of its time is still free.';
      if (on.checked && Math.abs(+rate.value - ON_K) <= 20 && +cir.value === 6000) note += ' Measured at this point (CoPP on, medians): ' + CJ.fmt(Math.round(num(D.on_rx_med, 0))) + ' received, ' + CJ.fmt(Math.round(num(D.on_imissed_med, 0))) + ' imissed, ' + CJ.fmt(Math.round(num(D.on_punt_med, 0))) + ' punted per 1 s round, stream ' + CJ.fmt(Math.round(num(D.on_stream_med, 0))) + '/1000.';
      if (!on.checked && Math.abs(+rate.value - OFF_K) <= 20) note += ' Measured at this point (CoPP off, medians): ' + CJ.fmt(Math.round(num(D.off_rx_med, 0))) + ' received, ' + CJ.fmt(Math.round(num(D.off_imissed_med, 0))) + ' imissed, stream ' + CJ.fmt(Math.round(num(D.off_stream_med, 0))) + '/1000.';
      CJ.$('#cp-note').textContent = note;
    }
    [rate, cir, on].forEach(function (e) { e.addEventListener('input', render); e.addEventListener('change', render); });
    render();
  }

  /* ================================================================
     6. Kernel-coexistence decision helper
     ================================================================ */
  function initChoose() {
    var root = CJ.$('#w-choose'); if (!root) return;
    var Q = [
      ['nic', 'What is the data-plane port?', [['mlx5', 'Mellanox/NVIDIA ConnectX (bifurcated driver)'], ['phys', 'Another physical NIC bound to vfio-pci'], ['virt', 'A Linux netdev I may not take over (veth, cloud vNIC)']]],
      ['vol', 'How much traffic must reach the kernel?', [['low', 'Little: ARP, ICMP, SSH, routing protocols'], ['high', 'A lot: whole applications stay in the kernel']]],
      ['vh', 'Is /dev/vhost-net available?', [['yes', 'Yes'], ['no', 'No (as on this VM)']]]
    ];
    var qd = CJ.$('.ch-q', root), ad = CJ.$('.ch-a', root);
    Q.forEach(function (q, i) {
      var fs = document.createElement('fieldset');
      fs.innerHTML = '<legend>' + q[1] + '</legend>' + q[2].map(function (o, k) {
        return '<label><input type="radio" name="ch30-' + q[0] + '" value="' + o[0] + '"' + (k === 0 ? ' checked' : '') + '> ' + o[1] + '</label>';
      }).join('');
      qd.appendChild(fs);
    });
    function val(n) { var e = qd.querySelector('input[name="ch30-' + n + '"]:checked'); return e ? e.value : null; }
    function upd() {
      var nic = val('nic'), vol = val('vol'), vh = val('vh'), main, alt;
      if (nic === 'mlx5') {
        main = '<strong>Bifurcated driver with rte_flow.</strong> The kernel keeps the netdev; rules steer the traffic you want into DPDK queues (with <code>rte_flow_isolate()</code> so nothing else arrives). No exception path to build at all.';
        alt = 'Also possible: a tap or virtio_user exception path, if you prefer the NIC fully in DPDK.';
      } else if (nic === 'virt') {
        main = '<strong>AF_XDP</strong> (net_af_xdp). An XDP program redirects only the traffic DPDK wants; the rest goes up the normal stack untouched. Use <code>xdp_prog=</code> to load your own filter, <code>busy_budget=</code> for busy polling, <code>use_cni=</code> in Kubernetes with the AF_XDP device plugin.';
        alt = 'af_packet (this chapter) works too, but only copies: you must keep the kernel off the interface yourself (tc drop) and every frame costs a copy.';
      } else if (vol === 'high' && vh === 'yes') {
        main = '<strong>virtio_user with vhost-net</strong> as the exception path. The kernel side is serviced by vhost-net threads, much cheaper per packet than tap read()/write() syscalls in your lcore.';
        alt = 'A tap is simpler but each punted packet is a syscall on the data lcore (' + Math.round(num(D.tap_on, 11)) + '% of it just for polling, as measured in section 9).';
      } else {
        main = '<strong>Tap exception path</strong> (this chapter): portable, needs no special kernel module. Police the punt path (CoPP) and poll the tap less often than the wires.';
        alt = vh === 'yes' ? 'With more punted traffic, switch to virtio_user + vhost-net.' : 'Add <code>persist</code> if kernel-side configuration must survive application restarts; <code>remote=</code> to mirror a kernel interface\'s MAC and traffic.';
      }
      ad.innerHTML = main + '<div class="alt">' + alt + '</div>';
    }
    qd.addEventListener('change', upd);
    upd();
  }

  /* On a phone the step-through SVGs are wider than the screen and scroll
     sideways inside the widget. Follow the highlighted boxes so the caption
     never talks about a box the reader cannot see. */
  function followHighlight(sel) {
    var root = CJ.$(sel); if (!root || !window.MutationObserver) return;
    var body = CJ.$('.widget-body', root), svg = CJ.$('svg', root);
    if (!body || !svg) return;
    var pending = false;
    function scroll() {
      pending = false;
      if (body.scrollWidth <= body.clientWidth + 2) return;
      var hs = svg.querySelectorAll('.svg-highlight');
      if (!hs.length) return;
      var br = body.getBoundingClientRect(), lo = Infinity, hi = -Infinity;
      Array.prototype.forEach.call(hs, function (h) {
        var r = h.getBoundingClientRect();
        lo = Math.min(lo, r.left - br.left + body.scrollLeft);
        hi = Math.max(hi, r.right - br.left + body.scrollLeft);
      });
      var w = body.clientWidth, target = (hi - lo <= w) ? (lo + hi - w) / 2 : lo - 8;
      body.scrollTo({ left: Math.max(0, target), behavior: 'smooth' });
    }
    new MutationObserver(function () {
      if (!pending) { pending = true; requestAnimationFrame(scroll); }
    }).observe(svg, { subtree: true, attributes: true, attributeFilter: ['class'], childList: true });
  }

  CJ.ready(function () {
    [initPowers, initFwd, initExc, initSync, initCopp, initChoose].forEach(function (f) {
      try { f(); } catch (e) { console.error(e); }
    });
    ['#w-fwd', '#w-sync'].forEach(followHighlight);
  });
})();
