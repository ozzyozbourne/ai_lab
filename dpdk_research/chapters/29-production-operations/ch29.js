/* Chapter 29 widgets: kernel command-line builder, permission-path explorer,
   fuzzing loop, golden-signals chart, restart-budget chart, LTS timeline,
   sample-app atlas. Needs ../../assets/course.js loaded first. */
(function () {
  'use strict';
  var CJ = window.CourseJS, S = CJ.svg, $ = CJ.$, $$ = CJ.$$;

  function esc(s) { return String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;'); }
  function jsonData(id) {
    var el = document.getElementById(id);
    try { return el ? JSON.parse(el.textContent) : []; } catch (e) { console.error(id, e); return []; }
  }
  function guard(name, fn) { try { fn(); } catch (e) { console.error('ch29 widget ' + name + ':', e); } }

  /* list of ints -> "1-3,5" */
  function ranges(list) {
    var a = list.slice().sort(function (x, y) { return x - y; }), out = [], i = 0;
    while (i < a.length) {
      var j = i;
      while (j + 1 < a.length && a[j + 1] === a[j] + 1) j++;
      out.push(j > i ? a[i] + '-' + a[j] : String(a[i]));
      i = j + 1;
    }
    return out.join(',');
  }

  /* ================================================== 1. kernel cmdline */
  function cmdline() {
    var root = $('#w-cmdline'); if (!root) return;
    var el = {
      sockets: $('#kc-sockets'), cores: $('#kc-cores'), smt: $('#kc-smt'), ram: $('#kc-ram'),
      psz: $('#kc-psz'), pages: $('#kc-pages'), iommu: $('#kc-iommu'),
      grid: $('#kc-grid'), out: $('#kc-out'), warn: $('#kc-warn'), explain: $('#kc-explain')
    };
    var chosen = {};           /* cpu id -> true */
    var shapeKey = '';

    function shape() {
      return { s: +el.sockets.value, c: +el.cores.value, t: el.smt.value === '1' ? 2 : 1 };
    }
    /* Common Linux numbering on x86: all first threads (socket by socket),
       then all second threads. Sibling of cpu i is i + sockets*cores. */
    function cpuId(sh, sock, core, thr) { return thr * sh.s * sh.c + sock * sh.c + core; }

    function defaultChoice(sh) {
      chosen = {};
      for (var core = 2; core < sh.c; core++)
        for (var t = 0; t < sh.t; t++) chosen[cpuId(sh, 0, core, t)] = true;
    }

    function drawGrid(sh) {
      S.clear(el.grid);
      for (var sock = 0; sock < sh.s; sock++) {
        for (var t = 0; t < sh.t; t++) {
          var row = document.createElement('div'); row.className = 'cpu-row';
          var lab = document.createElement('span'); lab.className = 'row-label';
          lab.textContent = 'socket ' + sock + (sh.t > 1 ? (t ? ' thr 1' : ' thr 0') : '');
          row.appendChild(lab);
          for (var core = 0; core < sh.c; core++) {
            var id = cpuId(sh, sock, core, t);
            var b = document.createElement('button');
            b.type = 'button'; b.className = 'cpu' + (t ? ' sib' : '');
            b.textContent = id; b.dataset.cpu = id;
            b.title = 'CPU ' + id + ': socket ' + sock + ', core ' + core + (sh.t > 1 ? ', thread ' + t : '');
            b.setAttribute('aria-pressed', chosen[id] ? 'true' : 'false');
            row.appendChild(b);
          }
          el.grid.appendChild(row);
        }
      }
    }

    function update() {
      var sh = shape(), key = sh.s + 'x' + sh.c + 'x' + sh.t;
      if (key !== shapeKey) { shapeKey = key; defaultChoice(sh); drawGrid(sh); }
      var n = sh.s * sh.c * sh.t, iso = [], house = [];
      for (var i = 0; i < n; i++) (chosen[i] ? iso : house).push(i);
      var ram = Math.max(1, +el.ram.value || 0), pages = Math.max(0, Math.floor(+el.pages.value || 0));
      var psz = el.psz.value, pgGiB = psz === '1G' ? 1 : 2 / 1024, hugeGiB = pages * pgGiB;
      var parts = [], expl = [], warn = [];

      /* NIC/DPDK node: the socket of the isolated lcores if they are all on
         one socket, else node 0. With several nodes a plain hugepages=N is
         split evenly by the kernel, so emit the per-node form instead. */
      var socks = {};
      iso.forEach(function (id) { socks[Math.floor((id % (sh.s * sh.c)) / sh.c)] = 1; });
      var sockList = Object.keys(socks), nicNode = sockList.length === 1 ? +sockList[0] : 0;
      var hp = String(pages);
      if (sh.s > 1) {
        var per = [];
        for (var nd = 0; nd < sh.s; nd++) per.push(nd + ':' + (nd === nicNode ? pages : 0));
        hp = per.join(',');
      }
      parts.push('default_hugepagesz=' + psz + ' hugepagesz=' + psz + ' hugepages=' + hp);
      expl.push('<code>default_hugepagesz=' + psz + ' hugepagesz=' + psz + ' hugepages=' + hp + '</code>: reserve ' +
        CJ.fmt(hugeGiB, hugeGiB < 10 ? 2 : 0) + ' GiB at boot, before memory fragments' +
        (sh.s > 1 ? ', all on node ' + nicNode + ' (the node of the isolated lcores, which must also be the NIC\'s node). This is the per-node format (kernel 5.18+, Documentation/admin-guide/kernel-parameters.txt). A plain <code>hugepages=' + pages + '</code> would be spread over the ' + sh.s + ' NUMA nodes, leaving only about ' + Math.floor(pages / sh.s) + ' on the NIC\'s node.' : '.'));
      if (iso.length) {
        var r = ranges(iso);
        parts.push('isolcpus=' + r + ' nohz_full=' + r + ' rcu_nocbs=' + r);
        parts.push('irqaffinity=' + ranges(house));
        expl.push('<code>isolcpus=' + r + '</code>: the scheduler puts no ordinary tasks on these CPUs. Your lcores (<code>-l</code>) go here.');
        expl.push('<code>nohz_full=' + r + ' rcu_nocbs=' + r + '</code>: no periodic tick and no RCU callbacks on them (less jitter; needs CONFIG_NO_HZ_FULL).');
        expl.push('<code>irqaffinity=' + ranges(house) + '</code>: device interrupts go to the housekeeping CPUs. Tell irqbalance the same, or turn it off.');
      }
      if (el.iommu.value === 'intel') { parts.push('intel_iommu=on iommu=pt'); expl.push('<code>intel_iommu=on iommu=pt</code>: IOMMU on for vfio-pci DMA isolation; pass-through mode keeps kernel drivers fast.'); }
      else if (el.iommu.value === 'amd') { parts.push('iommu=pt'); expl.push('<code>iommu=pt</code>: AMD-Vi is on by default when the BIOS enables it; pass-through mode for host devices.'); }
      else if (el.iommu.value === 'noiommu') {
        expl.push('No kernel parameter: load vfio with <code>modprobe vfio enable_unsafe_noiommu_mode=1</code>. The process can DMA anywhere.');
        warn.push('No-IOMMU mode: a user-space driver (or a bug in it) can read and write all of memory through the NIC. One trust domain only.');
      } else expl.push('No IOMMU: only AF_XDP, AF_PACKET or bifurcated drivers (mlx5) are available, no vfio-pci.');

      /* warnings */
      if (!iso.length) warn.push('No CPU is isolated: lcores share their CPUs with the OS and you get jitter.');
      if (chosen[0]) warn.push('CPU 0 is isolated. Keep it for the OS, interrupts and the main lcore.');
      if (!house.length) warn.push('Every CPU is isolated: nothing is left for the OS.');
      if (sh.t > 1) {
        var bad = [];
        for (var s2 = 0; s2 < sh.s; s2++) for (var c2 = 0; c2 < sh.c; c2++) {
          var a = cpuId(sh, s2, c2, 0), b2 = cpuId(sh, s2, c2, 1);
          if (!!chosen[a] !== !!chosen[b2]) bad.push(a + '/' + b2);
        }
        if (bad.length) warn.push('Hyper-thread siblings split (' + bad.slice(0, 4).join(', ') + (bad.length > 4 ? ', ...' : '') +
          '): the non-isolated sibling runs other tasks on the same core.');
      }
      if (sockList.length > 1) warn.push('Isolated CPUs on more than one socket: lcores on the NIC\'s remote socket cross the interconnect for every packet (ch4). Fine only if each socket has its own NIC.');
      if (hugeGiB > ram * 0.75) warn.push('Hugepages take ' + Math.round(hugeGiB / ram * 100) + '% of RAM. The kernel may run out of memory or refuse the reservation.');
      else if (sh.s > 1 && hugeGiB / sh.s > ram / sh.s * 0.75) warn.push('Per NUMA node, hugepages take more than 75% of the node\'s memory.');
      if (psz === '2M' && hugeGiB >= 16) warn.push(CJ.fmt(pages) + ' 2 MB pages means ' + CJ.fmt(pages) + ' files to create and map at every start (section 12). 1 GB pages need far fewer.');
      if (sh.s > 1 && pages > 0) warn.push('Hugepages use the per-node form (all ' + pages + ' on node ' + nicNode + '). Do not shorten it to hugepages=' + pages + ': the kernel would split that evenly, about ' + Math.floor(pages / sh.s) + ' per node. Needs kernel 5.18+; on older kernels reserve per node through /sys/devices/system/node/node' + nicNode + '/hugepages/.');
      if (pages === 0) warn.push('No hugepages reserved: only --no-huge or runtime reservation (which fragmentation can defeat) remains.');

      el.out.textContent = parts.join(' ');
      el.warn.innerHTML = warn.length ? warn.map(function (w) { return '<li>' + esc(w) + '</li>'; }).join('')
        : '<li class="ok">No conflicts found.</li>';
      el.explain.innerHTML = expl.map(function (x) { return '<li>' + x + '</li>'; }).join('');
    }

    el.grid.addEventListener('click', function (e) {
      var b = e.target.closest('.cpu'); if (!b) return;
      var id = +b.dataset.cpu;
      if (chosen[id]) delete chosen[id]; else chosen[id] = true;
      b.setAttribute('aria-pressed', chosen[id] ? 'true' : 'false');
      update();
    });
    ['sockets', 'cores', 'smt', 'ram', 'psz', 'pages', 'iommu'].forEach(function (k) {
      el[k].addEventListener('input', update); el[k].addEventListener('change', update);
    });
    update();
  }

  /* ================================================== 2. permission paths */
  function perm() {
    var root = $('#w-perm'); if (!root) return;
    var stepsEl = $('#pp-steps'), verdict = $('#pp-verdict');
    function val(n) { var x = root.querySelector('input[name="' + n + '"]:checked'); return x ? x.value : ''; }

    function render() {
      var u = val('pp-user'), mem = val('pp-mem'), run = val('pp-run'), dev = val('pp-dev'), lock = val('pp-lock');
      var root_ = u === 'root', steps = [], failed = false;
      function add(st, title, msg, src) {
        if (failed && st !== 'skip') st = 'skip';
        steps.push({ st: st, title: title, msg: msg, src: src });
        if (st === 'fail') failed = true;
      }
      /* 1. runtime directory */
      if (root_) add('pass', 'Runtime directory: /var/run/dpdk/&lt;prefix&gt;', 'Root uses /var/run unless RUNTIME_DIRECTORY is set. XDG_RUNTIME_DIR is ignored.', 'lib/eal/unix/eal_filesystem.c');
      else if (run === 'bad') add('fail', 'Runtime directory', "EAL: Error creating '/run/dpdk/ch29-nr': Permission denied\nEAL: Cannot create runtime directory\nEAL: Error parsing command line arguments.", 'captured: nonroot.sh case 2');
      else add('pass', 'Runtime directory: $RUNTIME_DIRECTORY, $XDG_RUNTIME_DIR or /tmp', 'Created 0700, owned by the service user.', 'nonroot.sh cases 3-5');
      /* 2. memory */
      if (mem === 'shared' && !root_) add('fail', 'Hugepage files in /dev/hugepages', "EAL: get_seg_fd(): open '/dev/hugepages/ch29-nrmap_0_0' failed: Permission denied\nEAL: Couldn't get fd on hugepage file\nEAL: Cannot init memory", 'captured: nonroot.sh case 1');
      else if (mem === 'shared') add('pass', 'Hugepage files in /dev/hugepages', 'Root may create files in the shared mount. They outlive a crash: clean them in ExecStartPre.', 'section 5');
      else if (mem === 'owned') add('pass', 'Hugepage files in a hugetlbfs owned by the service (--huge-dir)', 'mount -t hugetlbfs -o uid=...,mode=0700,size=... ; files are -rw------- and owned by the service.', 'captured: nonroot.sh case 5');
      else if (mem === 'inmem') add('pass', 'memfd hugepages (--in-memory)', 'No hugetlbfs files. The runtime directory still gets the telemetry socket. No secondary processes.', 'captured: nonroot.sh case 4');
      else add('pass', 'Anonymous 4 KB pages (--no-huge)', 'Works anywhere. Slower (TLB misses, more page faults). Not for production data planes.', 'captured: nonroot.sh case 3');
      /* 3. IOVA */
      if (dev === 'vdev') add(root_ ? 'pass' : 'pass', 'IOVA mode', root_ ? 'Root can read /proc/self/pagemap, so IOVA as PA is possible.' : 'No /proc/self/pagemap access without CAP_SYS_ADMIN: the EAL picks IOVA as VA (shown as "IOVA: VA").', 'lib/eal/linux/eal.c');
      else add('pass', 'IOVA mode: VA', 'With vfio-pci the IOMMU translates, so physical addresses are never needed.', 'lib/eal/linux/eal_vfio.c');
      /* 4. VFIO device files */
      if (dev === 'vdev') add('skip', 'VFIO device files', 'No PCI device: nothing to open (--no-pci or --vdev only).', '');
      else if (dev === 'vfio-bad' && !root_) add('fail', 'Open /dev/vfio/vfio and /dev/vfio/42', 'EAL: Failed to open VFIO group 42\n(the group file is root-only; give it to the service group with a udev rule)', 'lib/eal/linux/eal_vfio_group.c (message from the source, not captured: no IOMMU groups on this VM)');
      else add('pass', 'Open /dev/vfio/vfio and /dev/vfio/42', root_ ? 'Root may open them.' : 'udev rule: SUBSYSTEM=="vfio", GROUP="dpdk", MODE="0660"', 'doc/guides/linux_gsg/enable_func.rst');
      /* 5. DMA mapping, locked memory */
      if (dev === 'vdev') add('skip', 'DMA mapping (locked memory)', 'No VFIO: nothing is pinned for DMA.', '');
      else if (lock === 'small' && !root_) add('fail', 'DMA-map every memory segment (pins pages)', 'EAL: Cannot set up DMA remapping, error 12 (Cannot allocate memory)\n(pinned pages count against RLIMIT_MEMLOCK: 8 MiB here)', 'lib/eal/linux/eal_vfio_group.c (message from the source, not captured)');
      else add('pass', 'DMA-map every memory segment (pins pages)', root_ ? 'Root has CAP_IPC_LOCK, so the locked-memory limit does not apply.' : 'LimitMEMLOCK=infinity covers all pinned memory.', 'section 5');
      /* 6. sockets */
      add('pass', 'Telemetry and multi-process sockets', 'Created with the process umask. Only the same uid can connect unless you grant a group (section 8).', 'captured: perms.sh');

      stepsEl.innerHTML = steps.map(function (s) {
        var mark = s.st === 'pass' ? '&#10003;' : s.st === 'fail' ? '&#10007;' : '&ndash;';
        return '<li class="' + s.st + '"><span class="st">' + mark + '</span><span><strong>' + s.title + '</strong>' +
          (s.msg ? '<span class="msg">' + esc(s.msg).replace(/\n/g, '<br>') + '</span>' : '') +
          (s.src ? '<span class="src">' + esc(s.src) + '</span>' : '') + '</span></li>';
      }).join('');
      if (failed) verdict.innerHTML = '<strong style="color:var(--pitfall)">rte_eal_init() fails.</strong> Steps after the first failure never run.';
      else if (root_) verdict.innerHTML = '<strong style="color:var(--tip)">Starts.</strong> But as root: a parser bug becomes a root compromise. Try the unprivileged column.';
      else verdict.innerHTML = '<strong style="color:var(--tip)">Starts as an unprivileged user.</strong>' + (mem === 'nohuge' ? ' (With --no-huge: fine for CI, too slow for production.)' : '');
    }
    root.addEventListener('change', render);
    render();
  }

  /* ================================================== 3. fuzzing loop */
  function fuzz() {
    var root = $('#w-fuzz'); if (!root) return;
    var svg = root.querySelector('svg');
    var st = { exec: $('#fz-exec'), paths: $('#fz-paths'), pool: $('#fz-pool'), crash: $('#fz-crash') };
    var bugBox = $('#fz-bug'), no2seg = $('#fz-no2seg'), crashSeed = false;
    function nSeeds() { return bugBox.checked && no2seg.checked ? 10 : 11; }
    /* layout */
    var N = {
      corpus: [20, 90, 110, 70, 'corpus/', 'c2'],
      mutate: [180, 90, 110, 70, 'mutate', 'c5'],
      parse: [340, 90, 130, 70, 'parse_pkt()', 'c1'],
      cov: [530, 20, 130, 60, 'new path?', 'c7'],
      san: [530, 160, 130, 60, 'ASan/UBSan', 'c4']
    };
    var g = S.group(svg), dots = S.group(svg), msg;
    Object.keys(N).forEach(function (k) {
      var n = N[k];
      S.rect(g, n[0], n[1], n[2], n[3], 'svg-box ' + n[5]);
      S.text(g, n[0] + n[2] / 2, n[1] + 20, n[4], 'svg-label center bold');
    });
    S.text(g, 405, 128, 'sanitizer-checked', 'svg-label center small');
    S.text(g, 595, 198, 'crash.bin -> regress/', 'svg-label center small');
    S.arrow(g, 130, 140, 176, 140, 'c2'); S.arrow(g, 290, 140, 336, 140, 'c5');
    S.arrow(g, 470, 110, 528, 60, 'c7'); S.arrow(g, 470, 145, 528, 185, 'c4');
    S.curve(g, 560, 20, 75, 88, 60, 'c2');
    S.text(g, 300, 16, 'yes: keep it', 'svg-label small center');
    S.text(g, 640, 100, 'no: drop', 'svg-label small center');
    msg = S.text(svg, 340, 242, '', 'svg-label small center');

    var live = [], spawnT = 0, crashed = false, paths = 0, exec = 0, pool = 0, crashes = 0;
    function setStats() {
      st.exec.textContent = CJ.fmt(exec); st.paths.textContent = paths; st.pool.textContent = pool; st.crash.textContent = crashes;
    }
    /* positions along a route: list of points */
    function route(kind) {
      var p = [[75, 145], [235, 145], [405, 145]];
      if (kind === 'new') return p.concat([[560, 64], [595, 22], [420, 8], [75, 92], [75, 128]]);
      if (kind === 'crash') return p.concat([[560, 210], [595, 212]]);
      return p.concat([[560, 64], [625, 64], [660, 100]]);
    }
    function lenOf(r) { var L = 0; for (var i = 1; i < r.length; i++) L += Math.hypot(r[i][0] - r[i - 1][0], r[i][1] - r[i - 1][1]); return L; }
    function at(r, d) {
      for (var i = 1; i < r.length; i++) {
        var seg = Math.hypot(r[i][0] - r[i - 1][0], r[i][1] - r[i - 1][1]);
        if (d <= seg) { var t = d / seg; return [CJ.lerp(r[i - 1][0], r[i][0], t), CJ.lerp(r[i - 1][1], r[i][1], t)]; }
        d -= seg;
      }
      return r[r.length - 1];
    }
    function spawn() {
      exec++;
      var kind = 'old';
      /* New paths get rarer as coverage saturates (the fixed parser reached 80). */
      if (paths < 80 && Math.random() < 0.6 * Math.exp(-(paths - 11) / 14)) kind = 'new';
      /* Replay first: the 11 seeds go through unmutated. With the BUG, the
         9th seed, udp4_2seg (a VALID UDP packet split over 2 mbuf segments),
         crashes during replay, as in the captured run (section 9). Without
         that seed, the mutator has to find a crashing input. */
      var seedCrash = bugBox.checked && !no2seg.checked && exec === 9;
      if (exec <= nSeeds()) kind = seedCrash ? 'crash' : 'old';
      else if (bugBox.checked && no2seg.checked && Math.random() < 0.08) kind = 'crash';
      if (seedCrash) crashSeed = true;
      var r = route(kind);
      var c = S.el('circle', { r: 6, 'class': kind === 'new' ? 'svg-fill-c2' : kind === 'crash' ? 'svg-fill-c4' : 'svg-fill-c7', cx: r[0][0], cy: r[0][1] }, dots);
      live.push({ el: c, r: r, L: lenOf(r), d: 0, kind: kind });
    }
    var anim = new CJ.Animator({
      root: root, autoplay: false,
      onReset: function () {
        S.clear(dots); live = []; spawnT = 0; crashed = false; crashSeed = false; exec = 0; paths = nSeeds(); pool = nSeeds(); crashes = 0;
        no2seg.disabled = !bugBox.checked;
        msg.textContent = nSeeds() + ' seeds in the corpus, ' + nSeeds() + ' paths known (as in code/corpus). Press Play: they are replayed first, then mutated.'; setStats();
      },
      onFrame: function (dt) {
        if (crashed) return;
        spawnT += dt;
        if (spawnT > 0.45) { spawnT = 0; spawn(); setStats(); }
        for (var i = live.length - 1; i >= 0; i--) {
          var o = live[i]; o.d += dt * 260;
          var p = at(o.r, o.d);
          o.el.setAttribute('cx', p[0]); o.el.setAttribute('cy', p[1]);
          if (o.d >= o.L) {
            if (o.kind === 'new') { paths++; pool++; msg.textContent = 'New branch combination: input added to the corpus (' + pool + ').'; }
            if (o.kind === 'crash') {
              crashes++; crashed = true;
              msg.textContent = crashSeed
                ? 'Crash on replay of seed 9, udp4_2seg: a VALID 2-segment packet, no mutation needed. Saved to crash.bin -> regress/.'
                : 'heap-buffer-overflow after mutation: input saved to crash.bin. Minimise it, add it to regress/, fix the parser.';
              setStats(); anim.pause(); return;
            }
            o.el.remove(); live.splice(i, 1);
          }
        }
        if (exec > 0 && !bugBox.checked && paths >= 30 && msg.textContent.indexOf('saturat') < 0 && Math.random() < 0.002)
          msg.textContent = 'Coverage saturating: new paths are rare now. Better seeds help more than more time (exercise 3).';
        setStats();
      }
    });
    bugBox.addEventListener('change', function () { anim.reset(); });
    no2seg.addEventListener('change', function () { anim.reset(); });
  }

  /* ================================================== 4. golden signals */
  function signals() {
    var root = $('#w-sig'); if (!root) return;
    var rows = jsonData('data-rates');       /* [t, rx, missed, nombuf, txerr, pool%, busy%, alerts] */
    if (!rows.length) return;
    var svg = root.querySelector('svg');
    var X0 = 60, X1 = 640, Y0 = 20, Y1 = 170;
    var maxRx = Math.max.apply(null, rows.map(function (r) { return r[1]; })) || 1;
    var maxNb = 1000;
    function x(t) { return X0 + (t - 1) / (rows.length - 1 || 1) * (X1 - X0); }
    function y(p) { return Y1 - p / 100 * (Y1 - Y0); }
    var axes = S.group(svg);
    [0, 25, 50, 75, 100].forEach(function (p) {
      S.line(axes, X0, y(p), X1, y(p), 'svg-grid');
      S.text(axes, X0 - 6, y(p) + 4, p + '%', 'svg-label small', { 'text-anchor': 'end' });
    });
    rows.forEach(function (r) { S.text(axes, x(r[0]), Y1 + 16, 't=' + r[0].toFixed(0) + ' s', 'svg-label small', { 'text-anchor': 'middle' }); });
    var series = [
      { name: 'pool in use %', cls: 'c2', f: function (r) { return r[5]; } },
      { name: 'rx pps (% of ' + CJ.fmt(maxRx) + ')', cls: 'c1', f: function (r) { return r[1] / maxRx * 100; } },
      { name: 'rx_nombuf/s (% of 1000)', cls: 'c4', f: function (r) { return Math.min(100, r[3] / maxNb * 100); } },
      { name: 'busy %', cls: 'c5', f: function (r) { return r[6]; } }
    ];
    var leg = S.group(svg);
    series.forEach(function (s, k) {
      var lx = 60 + (k % 2) * 300, ly = 205 + Math.floor(k / 2) * 16;
      S.line(leg, lx, ly - 4, lx + 20, ly - 4, 'svg-stroke-' + s.cls, { 'stroke-width': 3 });
      S.text(leg, lx + 26, ly, s.name, 'svg-label small');
    });
    var plot = S.group(svg), alertT = S.text(svg, X1, 12, '', 'svg-label small bold', { 'text-anchor': 'end' });

    function draw(n) {
      S.clear(plot);
      var shown = rows.slice(0, n);
      series.forEach(function (s) {
        if (shown.length > 1) S.path(plot, shown.map(function (r, i) { return (i ? 'L' : 'M') + x(r[0]) + ',' + y(s.f(r)); }).join(' '),
          'svg-stroke-' + s.cls, { fill: 'none', 'stroke-width': 2.5 });
        shown.forEach(function (r) { S.el('circle', { cx: x(r[0]), cy: y(s.f(r)), r: 3.5, 'class': 'svg-fill-' + s.cls }, plot); });
      });
      var last = shown[shown.length - 1];
      alertT.textContent = last[7] === '-' ? 'alerts: none' : 'alerts: ' + last[7];
      alertT.setAttribute('class', 'svg-label small bold');
      alertT.style.fill = last[7] === '-' ? 'var(--tip)' : 'var(--pitfall)';
    }
    function cap(r) {
      return '<strong>t=' + r[0].toFixed(0) + ' s</strong>: rx ' + CJ.fmt(r[1]) + ' pps, rx_nombuf ' + CJ.fmt(r[3]) + '/s, pool ' +
        r[5].toFixed(1) + '% in use, busy ' + r[6].toFixed(1) + '%. Alerts: ' + (r[7] === '-' ? 'none' : '<code>' + esc(r[7]) + '</code>');
    }
    var steps = rows.map(function (r, i) {
      var s = { caption: cap(r), run: function (ctx, cur) { if (cur) draw(i + 1); } };
      if (i === 3) s.predict = {
        question: 'The pool went 25% &rarr; 50% &rarr; 74% in use, and no packet is lost yet. What fires at t=4?',
        options: ['Nothing yet: no counter shows a problem', 'pool in use', 'rx_nombuf/s'],
        answer: 1, explain: 'At 98.1% the pool-pressure ratio crosses 90%. That is the early warning: rx_nombuf only starts once the pool is empty.'
      };
      if (i === 4) s.predict = {
        question: 'The pool is full of leaked mbufs. What happens to rx pps and the busy ratio at t=5?',
        options: ['Both stay the same', 'rx collapses, busy drops toward 0% (the core spins on failed allocations)', 'busy rises to 100%'],
        answer: 1, explain: 'Each poll fails to allocate (rx_nombuf ~1000/s at one poll per ms) and does no work, so busy cycles fall although top still shows the core at 100%.'
      };
      return s;
    });
    new CJ.Stepper(root, { steps: steps, interval: 1500 });
  }

  /* ================================================== 5. restart budget chart */
  function budget() {
    var svg = $('#budget-chart'); if (!svg) return;
    var rows = jsonData('data-budget');      /* [mode, m, med, min, max, pmed, pmin, pmax] */
    if (!rows.length) return;
    var L = 210, R = 690, top = 20, h = 22, gap = 6, maxMs = 130;
    function x(ms) { return L + ms / maxMs * (R - L); }
    var cls = { '--no-huge': 'c7', 'hugepages': 'c2', 'hugepages --in-memory': 'c1' };
    [0, 25, 50, 75, 100, 125].forEach(function (ms) {
      S.line(svg, x(ms), top - 6, x(ms), top + rows.length * (h + gap), 'svg-grid');
      S.text(svg, x(ms), top + rows.length * (h + gap) + 14, ms + ' ms', 'svg-label small', { 'text-anchor': 'middle' });
    });
    rows.forEach(function (r, i) {
      var yy = top + i * (h + gap), c = cls[r[0]] || 'c7';
      S.text(svg, L - 8, yy + h / 2 + 4, r[0] + ', -m ' + r[1], 'svg-label small', { 'text-anchor': 'end' });
      S.el('rect', { x: x(0), y: yy, width: x(100) - x(0), height: h, rx: 3, 'class': 'svg-box ' + c, style: 'stroke-width:1' }, svg);
      S.el('rect', { x: x(100), y: yy, width: Math.max(1, x(r[2]) - x(100)), height: h, rx: 2, 'class': 'svg-fill-' + c }, svg);
      S.line(svg, x(r[3]), yy + h / 2, x(r[4]), yy + h / 2, 'svg-line', { style: 'stroke:var(--text);stroke-width:1.5' });
      S.line(svg, x(r[3]), yy + 5, x(r[3]), yy + h - 5, 'svg-line', { style: 'stroke:var(--text);stroke-width:1.5' });
      S.line(svg, x(r[4]), yy + 5, x(r[4]), yy + h - 5, 'svg-line', { style: 'stroke:var(--text);stroke-width:1.5' });
      S.text(svg, x(r[4]) + 6, yy + h / 2 + 4, r[2].toFixed(1) + ' ms', 'svg-label small');
    });
    S.text(svg, x(50), top + rows.length * (h + gap) + 32, 'TSC calibration sleep (100 ms)', 'svg-label small muted', { 'text-anchor': 'middle' });
  }

  /* ================================================== 6. LTS timeline */
  function releases() {
    var root = $('#w-rel'); if (!root) return;
    var svg = root.querySelector('svg'), btns = $('#rel-btns'), detail = $('#rel-detail');
    /* LTS = every November release; ABI major = YY + 1 for X.11 since 20.11 (ABI 21).
       Support window: nominally 3 years (doc/guides/contributing/stable.rst). */
    var lts = [20, 21, 22, 23, 24, 25, 26].map(function (y) { return { y: y, name: y + '.11', abi: y + 1 }; });
    var TODAY = 2026 + 11 / 12;   /* course date: December 2026 */
    var Y0 = 2020.5, Y1 = 2030.2, L = 70, R = 670;
    function x(t) { return L + (t - Y0) / (Y1 - Y0) * (R - L); }
    for (var yr = 2021; yr <= 2030; yr++) {
      S.line(svg, x(yr), 10, x(yr), 200, 'svg-grid');
      S.text(svg, x(yr), 218, String(yr), 'svg-label small', { 'text-anchor': 'middle' });
    }
    var bars = [];
    lts.forEach(function (r, i) {
      var start = 2000 + r.y + 10.5 / 12, end = start + 3, yy = 14 + i * 26;
      var g = S.group(svg, null, { style: 'cursor:pointer' });
      var active = end > TODAY;
      g.rect = S.rect(g, x(start), yy, x(end) - x(start), 18, 'svg-box ' + (active ? 'c2' : 'c7'), { rx: 4 });
      S.text(g, L - 6, yy + 13, r.name, 'svg-label small bold', { 'text-anchor': 'end' });
      S.text(g, x(start) + 6, yy + 13, 'ABI ' + r.abi + (active ? '' : ' (window over)'), 'svg-label small');
      g.addEventListener('click', function () { pick(i); });
      bars.push(g);
    });
    S.line(svg, x(TODAY), 6, x(TODAY), 200, 'svg-line', { style: 'stroke:var(--accent);stroke-width:2;stroke-dasharray:4 3' });
    S.text(svg, x(TODAY) + 4, 200, 'today', 'svg-label small', { style: 'fill:var(--accent)' });

    lts.forEach(function (r, i) {
      var b = document.createElement('button'); b.type = 'button'; b.className = 'btn small'; b.textContent = r.name;
      b.addEventListener('click', function () { pick(i); });
      btns.appendChild(b);
    });
    /* Every release from 20.11 on, from the file names in doc/guides/rel_notes/
       (release_YY_MM.rst): 21.x had four releases (.02/.05/.08/.11), the later
       years three (.03/.07/.11). */
    var RELS = ['20.11', '21.02', '21.05', '21.08', '21.11', '22.03', '22.07', '22.11',
      '23.03', '23.07', '23.11', '24.03', '24.07', '24.11', '25.03', '25.07', '25.11',
      '26.03', '26.07', '26.11'];
    function pick(i) {
      var r = lts[i], start = 2000 + r.y;
      var between = RELS.slice(RELS.indexOf(r.name) + 1), n = between.length;
      $$('button', btns).forEach(function (b, k) { b.setAttribute('aria-pressed', k === i ? 'true' : 'false'); });
      bars.forEach(function (g, k) { g.rect.classList.toggle('svg-highlight', k === i); });
      var html = '<p><strong>' + r.name + '</strong>: ABI ' + r.abi + ', libraries <code>.so.' + r.abi + '</code>, PMDs in <code>dpdk/pmds-' + r.abi + '.0</code>. ' +
        'Nominal support: November ' + start + ' to November ' + (start + 3) + ' (3 years, <span class="src-path">doc/guides/contributing/stable.rst</span>; check dpdk.org for the actual end date).</p>';
      if (r.y === 26) html += '<p>The current LTS and this course\'s release. Stable updates 26.11.1, 26.11.2, ... keep ABI 27: install them without rebuilding a shared-linked app.</p>';
      else {
        html += '<p>Moving from ' + r.name + ' to 26.11 crosses <strong>' + (26 - r.y) + ' ABI version' + (26 - r.y > 1 ? 's' : '') + '</strong> (' + r.abi + ' &rarr; 27): rebuild everything, and read the release notes of the <strong>' + n + ' releases</strong> in between (' +
          between[0] + ' to 26.11' + (n <= 8 ? ': ' + between.join(', ') : '') + ').</p>';
        html += '<ol><li>For each: "API Changes", "ABI Changes", "Removed Items" in <code>doc/guides/rel_notes/</code>.</li>' +
          '<li>Build with <code>-Werror</code>, without <code>ALLOW_EXPERIMENTAL_API</code>, to list the experimental APIs you use.</li>' +
          '<li>grep for the 26.11 removals (section 13 checklist).</li>' +
          '<li>Golden pcaps, fuzz regressions, ASan build, performance baseline, then a canary.</li></ol>';
      }
      detail.innerHTML = html;
    }
    pick(lts.length - 1);
  }

  /* ================================================== 7. atlas */
  function atlas() {
    var root = $('#w-atlas'); if (!root) return;
    var rows = jsonData('data-atlas');
    var q = $('#at-q'), kind = $('#at-kind'), ch = $('#at-ch'), run = $('#at-run'), body = $('#at-body'), count = $('#at-count');
    var chs = {};
    rows.forEach(function (r) { if (r.chapter != null) chs[r.chapter] = 1; });
    Object.keys(chs).map(Number).sort(function (a, b) { return a - b; }).forEach(function (c) {
      var o = document.createElement('option'); o.value = c; o.textContent = 'ch' + c; ch.appendChild(o);
    });
    function chLink(n) { return 'ch' + n; }
    function render() {
      var t = q.value.trim().toLowerCase(), k = kind.value, c = ch.value, rn = run.value, n = 0, html = [];
      rows.forEach(function (r) {
        if (k && r.kind !== k) return;
        if (c && String(r.chapter) !== c) return;
        if (rn && (r.runnable ? '1' : '0') !== rn) return;
        if (t && (r.name + ' ' + r['class'] + ' ' + r.note + ' ' + r.path).toLowerCase().indexOf(t) < 0) return;
        n++;
        html.push('<tr><td><code>' + esc(r.name) + '</code><br><span class="small muted">' + esc(r.path) + (r.built ? '' : ' (not built)') + '</span></td><td>' + r.kind +
          '</td><td>' + (r.chapter != null ? chLink(r.chapter) : '') + '</td><td>' + esc(r['class']) +
          '</td><td class="' + (r.runnable ? 'yes">yes' : 'no">no') + '</td><td>' +
          (r.ran_in && r.ran_in.length ? r.ran_in.map(function (x) { return 'ch' + x; }).join(', ') : '<span class="muted">&ndash;</span>') +
          '</td><td>' + esc(r.note || '') + '</td></tr>');
      });
      body.innerHTML = html.join('') || '<tr><td colspan="7">No match.</td></tr>';
      count.textContent = n + ' of ' + rows.length;
    }
    [q, kind, ch, run].forEach(function (e) { e.addEventListener('input', render); e.addEventListener('change', render); });
    render();
  }

  CJ.ready(function () {
    guard('cmdline', cmdline);
    guard('perm', perm);
    guard('fuzz', fuzz);
    guard('signals', signals);
    guard('budget', budget);
    guard('releases', releases);
    guard('atlas', atlas);
  });
})();
