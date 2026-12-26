/* AURVY Kernel Control: Native BakaSU / KernelSU WebUI Controller */
(function () {
  "use strict";

  const CONFIG_PATH = "/data/adb/aurvy/config.env";
  const POLL_INTERVAL_MS = 3000;

  let cbSeq = 0;
  let sampleMode = false;
  let pollingActive = true;
  let pollTimer = null;
  let currentView = "overview";
  let lastTriggerEl = null;
  let currentState = null;

  /* Sample snapshot matching real Infinix X6882 (MT6789) telemetry schema.
   * Shown ONLY when the user explicitly clicks "Inspect sample snapshot"
   * outside BakaSU WebView, with a persistent disclosure banner. */
  const SAMPLE_STATE = {
    identity: {
      name: "AurvyKernelGoBrrrr",
      release: "5.10.272-AurvyKernelGoBrrrr-sample",
      variant: "BakaSU+SUSFS",
      profile: "prod",
      kmi: "android12-5.10",
      features:
        "bore=1 rcu_lazy=1 bbr3=1 blk_wbt=1 wq_pe=1 touch_boost=1 charge_ctrl=1 wl_blocker=1 vm_tuning=1 damon_tune=1 net_tuning=1 futex_waitv=1 o3=1 cortex_tune=1 arm64_ce=1 ksu=1 susfs=1 kunit=0",
    },
    cpuidle: "teo",
    clocks: [
      { label: "CPU policy0 (0-5)", cur: "1200 MHz", range: "500-2550 MHz", gov: "reflex" },
      { label: "CPU policy6 (6-7)", cur: "1500 MHz", range: "725-2650 MHz", gov: "reflex" },
      { label: "GPU 13000000.mali", cur: "390 MHz", range: "390-1100 MHz", gov: "simple_ondemand" },
    ],
    socTempMc: 45800,
    batTempMc: 40000,
    zramAlgo: "lz4",
    zramOrigBytes: 1664090112,
    zramCompBytes: 573372320,
    zramMemBytes: 628674560,
    psiMem: "avg10=0.00 avg60=0.08",
    damonEnabled: false,
    damonReclaimedBytes: 0,
    suspendOk: 12,
    suspendFail: 0,
    charge: {
      enabled: false,
      bypass: false,
      bypass_min_pct: 15,
      control_supported: true,
      control_method: "input_current_limit",
      control_supply: "mtk-master-charger",
      state_limited: false,
      enforce_count: 0,
      stop_pct: 100,
      resume_pct: 95,
      max_temp_decideg: 450,
      battery_capacity: 74,
      battery_temp_decideg: 365,
      battery_status: "Charging",
      battery_voltage_uv: 4120000,
      battery_current_ua: 1450000,
    },
    touch: {
      enabled: true,
      thermal_aware: true,
      boost_big_cluster: true,
      min_freq_pct: 55,
      duration_ms: 80,
      cooldown_ms: 40,
      effective_little_pct: 55,
      effective_big_pct: 55,
      boost_count: 417,
      thermal_throttled_count: 0,
    },
    sys: {
      swappiness: 100,
      tcp: "bbr3",
      tcpAvail: ["bbr3", "bbr", "cubic", "westwood", "veno"],
      io: "adios",
      ioAvail: ["adios", "kyber", "bfq", "mq-deadline", "none"],
      bore: true,
      rcuLazy: true,
      wqPe: true,
    },
    wakelock: {
      enabled: false,
      blocked_count: 0,
      blocklist_entries: 0,
      rejected_protected: 0,
      blocklist: [],
      top: [
        { name: "PowerManagerService.WakeLocks", active: 1, count: 84, totalMs: 42100, preventMs: 18500, isProtected: 1, blocked: 0 },
        { name: "wlan_rx_wake", active: 0, count: 214, totalMs: 19400, preventMs: 11200, isProtected: 0, blocked: 0 },
        { name: "NETLINK", active: 0, count: 162, totalMs: 7300, preventMs: 4100, isProtected: 0, blocked: 0 },
        { name: "alarmtimer.0.auto", active: 0, count: 19, totalMs: 2800, preventMs: 1900, isProtected: 1, blocked: 0 },
      ],
    },
  };

  /* DOM references */
  const $ = (id) => document.getElementById(id);

  function hasKsuBridge() {
    return typeof window.ksu !== "undefined" && typeof window.ksu.exec === "function";
  }

  function execRoot(command) {
    return new Promise((resolve, reject) => {
      if (!hasKsuBridge()) {
        reject(new Error("BakaSU / KernelSU WebView bridge unavailable"));
        return;
      }
      const cbName = `aurvy_exec_${Date.now()}_${cbSeq++}`;
      window[cbName] = (errno, stdout, stderr) => {
        delete window[cbName];
        resolve({ errno: Number(errno), stdout: String(stdout || ""), stderr: String(stderr || "") });
      };
      try {
        window.ksu.exec(command, "{}", cbName);
      } catch (err) {
        delete window[cbName];
        reject(err);
      }
    });
  }

  function showToast(message, tone = "ok") {
    const toastEl = $("status-toast");
    toastEl.textContent = message;
    toastEl.dataset.tone = tone;
    toastEl.hidden = false;
    if (hasKsuBridge() && typeof window.ksu.toast === "function") {
      try {
        window.ksu.toast(message);
      } catch (_) {}
    }
    clearTimeout(showToast._timer);
    showToast._timer = setTimeout(() => {
      toastEl.hidden = true;
    }, 3600);
  }

  function setConnState(state, label) {
    const badge = $("conn-badge");
    badge.dataset.state = state;
    $("conn-text").textContent = label;
  }

  function setTheme(theme) {
    const next = theme === "light" ? "light" : "dark";
    document.documentElement.dataset.theme = next;
    try {
      localStorage.setItem("aurvy_theme", next);
    } catch (_) {}
    const btn = $("theme-toggle-btn");
    const isLight = next === "light";
    btn.setAttribute("aria-pressed", String(isLight));
    btn.setAttribute("aria-label", isLight ? "Switch to dark theme" : "Switch to light theme");
    const icon = $("theme-icon");
    if (isLight) {
      icon.innerHTML = '<path d="M14.5 12.8A6 6 0 017.2 5.5a6 6 0 107.3 7.3z"/>';
    } else {
      icon.innerHTML =
        '<circle cx="10" cy="10" r="3.5"/><path d="M10 2.5v2M10 15.5v2M2.5 10h2M15.5 10h2M4.7 4.7l1.4 1.4M13.9 13.9l1.4 1.4M15.3 4.7l-1.4 1.4M6.1 13.9l-1.4 1.4"/>';
    }
  }

  /* Single batched shell script to read all live sysfs nodes in one fast roundtrip */
  const TELEMETRY_SCRIPT = `
r() { [ -r "$1" ] && cat "$1" 2>/dev/null; }
echo "===IDENTITY==="
echo "name=$(r /sys/kernel/aurvy/name)"
echo "release=$(r /sys/kernel/aurvy/release || uname -r)"
echo "variant=$(r /sys/kernel/aurvy/variant)"
echo "profile=$(r /sys/kernel/aurvy/profile)"
echo "kmi=$(r /sys/kernel/aurvy/kmi_generation)"
echo "features=$(r /sys/kernel/aurvy/features)"
echo "cpuidle=$(r /sys/devices/system/cpu/cpuidle/current_governor)"
echo "===CLOCKS==="
for p in /sys/devices/system/cpu/cpufreq/policy*; do
  [ -d "$p" ] || continue
  echo "cpu|$(basename "$p")|$(r "$p/related_cpus")|$(r "$p/scaling_cur_freq")|$(r "$p/cpuinfo_min_freq")|$(r "$p/cpuinfo_max_freq")|$(r "$p/scaling_governor")"
done
for d in /sys/class/devfreq/*mali*; do
  [ -d "$d" ] || continue
  echo "gpu|$(basename "$d")|$(r "$d/cur_freq")|$(r "$d/min_freq")|$(r "$d/max_freq")|$(r "$d/governor")"
done
echo "===THERMAL==="
for z in /sys/class/thermal/thermal_zone*; do
  [ -d "$z" ] || continue
  t=$(r "$z/type")
  case "$t" in
    soc_max|battery|cpu_big1|gpu1) echo "$t=$(r "$z/temp")" ;;
  esac
done
echo "===CHARGE==="
r /sys/kernel/aurvy_charge/status
echo "===TOUCH==="
for k in enabled thermal_aware boost_big_cluster min_freq_pct duration_ms cooldown_ms effective_little_pct effective_big_pct boost_count thermal_throttled_count; do
  echo "$k=$(r /sys/module/aurvy_touch_boost/parameters/$k)"
done
echo "===MEMSYS==="
echo "zram_algo=$(r /sys/block/zram0/comp_algorithm)"
echo "zram_stat=$(r /sys/block/zram0/mm_stat)"
echo "psi_mem=$(r /proc/pressure/memory | tr '\n' ' ')"
echo "swappiness=$(r /proc/sys/vm/swappiness)"
echo "damon_enabled=$(r /sys/module/damon_reclaim/parameters/enabled)"
echo "damon_reclaimed=$(r /sys/module/damon_reclaim/parameters/bytes_reclaimed_regions)"
echo "tcp=$(r /proc/sys/net/ipv4/tcp_congestion_control)"
echo "tcp_avail=$(r /proc/sys/net/ipv4/tcp_available_congestion_control)"
echo "io=$(r /sys/block/sda/queue/scheduler || r /sys/block/mmcblk0/queue/scheduler)"
echo "bore=$(r /proc/sys/kernel/sched_bore)"
echo "rcu_lazy=$(r /sys/module/rcutree/parameters/rcu_lazy_enable)"
echo "wq_pe=$(r /sys/module/workqueue/parameters/power_efficient)"
echo "suspend_ok=$(r /sys/power/suspend_stats/success)"
echo "suspend_fail=$(r /sys/power/suspend_stats/fail)"
echo "===WLSTATS==="
r /sys/kernel/aurvy_wakelock/stats
echo "blocklist=$(r /sys/kernel/aurvy_wakelock/blocklist)"
echo "===WLTOP==="
r /sys/kernel/aurvy_wakelock/top
`.trim();

  function parseSections(raw) {
    const sections = {};
    let cur = "";
    for (const line of raw.split(/\r?\n/)) {
      const m = line.match(/^===([A-Z]+)===$/);
      if (m) {
        cur = m[1];
        sections[cur] = [];
      } else if (cur) {
        sections[cur].push(line);
      }
    }
    return sections;
  }

  function parseKv(lines) {
    const out = {};
    for (const line of lines || []) {
      const idx = line.indexOf("=");
      if (idx > 0) {
        out[line.slice(0, idx).trim()] = line.slice(idx + 1).trim();
      }
    }
    return out;
  }

  function parseBool(v) {
    return v === "1" || v === "Y" || v === "y" || v === "true";
  }

  function parseBracketed(str) {
    const tokens = (str || "").trim().split(/\s+/).filter(Boolean);
    let active = "";
    const avail = [];
    for (const tok of tokens) {
      if (tok.startsWith("[") && tok.endsWith("]")) {
        const clean = tok.slice(1, -1);
        active = clean;
        avail.push(clean);
      } else {
        avail.push(tok);
      }
    }
    return { active, avail };
  }

  function parseTelemetry(raw) {
    const sec = parseSections(raw);
    const id = parseKv(sec.IDENTITY);
    const th = parseKv(sec.THERMAL);
    const ch = parseKv(sec.CHARGE);
    const tb = parseKv(sec.TOUCH);
    const ms = parseKv(sec.MEMSYS);
    const wl = parseKv(sec.WLSTATS);

    const clocks = [];
    for (const line of sec.CLOCKS || []) {
      const p = line.split("|");
      if (p[0] === "cpu" && p.length >= 7) {
        const cpus = p[2].trim().replace(/\s+/g, ",");
        const curM = Math.round((Number(p[3]) || 0) / 1000);
        const minM = Math.round((Number(p[4]) || 0) / 1000);
        const maxM = Math.round((Number(p[5]) || 0) / 1000);
        clocks.push({
          label: `CPU ${p[1]} (${cpus})`,
          cur: `${curM} MHz`,
          range: `${minM}-${maxM} MHz`,
          gov: p[6] || "-",
        });
      } else if (p[0] === "gpu" && p.length >= 6) {
        const curM = Math.round((Number(p[2]) || 0) / 1e6);
        const minM = Math.round((Number(p[3]) || 0) / 1e6);
        const maxM = Math.round((Number(p[4]) || 0) / 1e6);
        clocks.push({
          label: `GPU ${p[1]}`,
          cur: `${curM} MHz`,
          range: `${minM}-${maxM} MHz`,
          gov: p[5] || "-",
        });
      }
    }

    const zramParts = (ms.zram_stat || "").trim().split(/\s+/);
    const zramAlgo = parseBracketed(ms.zram_algo).active || "-";
    const ioParsed = parseBracketed(ms.io);
    const psiMatch = (ms.psi_mem || "").match(/avg10=([\d.]+)\s+avg60=([\d.]+)/);

    const top = [];
    for (const line of sec.WLTOP || []) {
      if (!line || line.startsWith("name\t")) continue;
      const cols = line.split("\t");
      if (cols.length >= 7) {
        top.push({
          name: cols[0],
          active: Number(cols[1]) || 0,
          count: Number(cols[2]) || 0,
          totalMs: Number(cols[3]) || 0,
          preventMs: Number(cols[4]) || 0,
          isProtected: Number(cols[5]) || 0,
          blocked: Number(cols[6]) || 0,
        });
      }
    }

    const blocklist = (wl.blocklist || "")
      .split(";")
      .map((s) => s.trim())
      .filter(Boolean);

    return {
      identity: {
        name: id.name || "AurvyKernel",
        release: id.release || "-",
        variant: id.variant || "-",
        profile: id.profile || "-",
        kmi: id.kmi || "-",
        features: id.features || "",
      },
      cpuidle: id.cpuidle || "-",
      clocks,
      socTempMc: Number(th.soc_max || th.cpu_big1 || 0),
      batTempMc: Number(th.battery || (Number(ch.battery_temp_decideg || 0) * 100)),
      zramAlgo,
      zramOrigBytes: Number(zramParts[0]) || 0,
      zramCompBytes: Number(zramParts[1]) || 0,
      zramMemBytes: Number(zramParts[2]) || 0,
      psiMem: psiMatch ? `avg10=${psiMatch[1]} avg60=${psiMatch[2]}` : "-",
      damonEnabled: parseBool(ms.damon_enabled),
      damonReclaimedBytes: Number(ms.damon_reclaimed) || 0,
      suspendOk: Number(ms.suspend_ok) || 0,
      suspendFail: Number(ms.suspend_fail) || 0,
      charge: {
        enabled: parseBool(ch.enabled),
        bypass: parseBool(ch.bypass),
        bypass_min_pct: Number(ch.bypass_min_pct) || 15,
        control_supported: parseBool(ch.control_supported),
        control_method: ch.control_method || "unsupported",
        control_supply: ch.control_supply || "none",
        state_limited: parseBool(ch.state_limited),
        enforce_count: Number(ch.enforce_count) || 0,
        stop_pct: Number(ch.stop_pct) || 100,
        resume_pct: Number(ch.resume_pct) || 95,
        max_temp_decideg: Number(ch.max_temp_decideg) || 450,
        battery_capacity: Number(ch.battery_capacity) || 0,
        battery_temp_decideg: Number(ch.battery_temp_decideg) || 0,
        battery_status: ch.battery_status || "Unknown",
        battery_voltage_uv: Number(ch.battery_voltage_uv) || 0,
        battery_current_ua: Number(ch.battery_current_ua) || 0,
      },
      touch: {
        enabled: parseBool(tb.enabled),
        thermal_aware: parseBool(tb.thermal_aware),
        boost_big_cluster: parseBool(tb.boost_big_cluster),
        min_freq_pct: Number(tb.min_freq_pct) || 55,
        duration_ms: Number(tb.duration_ms) || 80,
        cooldown_ms: Number(tb.cooldown_ms) || 40,
        effective_little_pct: Number(tb.effective_little_pct) || 0,
        effective_big_pct: Number(tb.effective_big_pct) || 0,
        boost_count: Number(tb.boost_count) || 0,
        thermal_throttled_count: Number(tb.thermal_throttled_count) || 0,
      },
      sys: {
        swappiness: Number(ms.swappiness) || 100,
        tcp: ms.tcp || "bbr3",
        tcpAvail: (ms.tcp_avail || "bbr3 cubic").trim().split(/\s+/).filter(Boolean),
        io: ioParsed.active || "adios",
        ioAvail: ioParsed.avail.length ? ioParsed.avail : ["adios", "kyber", "bfq", "mq-deadline"],
        bore: parseBool(ms.bore),
        rcuLazy: parseBool(ms.rcu_lazy),
        wqPe: parseBool(ms.wq_pe),
      },
      wakelock: {
        enabled: parseBool(wl.enabled),
        blocked_count: Number(wl.blocked_count) || 0,
        blocklist_entries: Number(wl.blocklist_entries) || blocklist.length,
        rejected_protected: Number(wl.rejected_protected) || 0,
        blocklist,
        top,
      },
    };
  }

  function fmtTempC(mc) {
    if (!mc) return "-";
    return `${(mc / 1000).toFixed(1)}°C`;
  }

  function fmtDurationMs(ms) {
    if (ms >= 60000) return `${(ms / 60000).toFixed(1)} min`;
    if (ms >= 1000) return `${(ms / 1000).toFixed(1)} s`;
    return `${ms} ms`;
  }

  function populateSelect(selectEl, options, currentVal) {
    const list = Array.from(new Set([...(options || []), currentVal].filter(Boolean)));
    const prevKey = selectEl.dataset.optKey || "";
    const nextKey = list.join("|");
    if (prevKey !== nextKey) {
      selectEl.innerHTML = "";
      for (const opt of list) {
        const el = document.createElement("option");
        el.value = opt;
        el.textContent = opt;
        selectEl.appendChild(el);
      }
      selectEl.dataset.optKey = nextKey;
    }
    if (document.activeElement !== selectEl) {
      selectEl.value = currentVal;
    }
  }

  function setInputIfIdle(id, value) {
    const el = $(id);
    if (el && document.activeElement !== el) {
      el.value = String(value);
    }
  }

  function renderState(s) {
    currentState = s;

    /* Hide loading/error states, reveal active tab panel */
    $("state-loading").hidden = true;
    $("state-offline").hidden = true;
    $("sample-banner").hidden = !sampleMode;
    showActivePanel();

    /* Overview */
    $("rail-kmi").textContent = s.identity.kmi;
    $("ov-release").textContent = s.identity.release;
    $("ov-variant").textContent = s.identity.variant;
    $("ov-profile").textContent = `profile: ${s.identity.profile}`;
    $("ov-kmi").textContent = s.identity.kmi;
    $("ov-soc-temp").textContent = fmtTempC(s.socTempMc);
    $("ov-bat-temp").textContent = fmtTempC(s.batTempMc);
    const heatPct = Math.max(4, Math.min(100, Math.round(((s.socTempMc / 1000) - 25) / 55 * 100)));
    $("ov-thermal-bar").style.width = `${heatPct}%`;

    $("ov-cpuidle").textContent = `cpuidle: ${s.cpuidle}`;
    const clocksList = $("ov-clocks-list");
    clocksList.innerHTML = "";
    if (!s.clocks.length) {
      $("ov-clocks-empty").hidden = false;
    } else {
      $("ov-clocks-empty").hidden = true;
      for (const c of s.clocks) {
        const row = document.createElement("div");
        row.className = "readout-row";
        const dt = document.createElement("dt");
        dt.textContent = `${c.label} (${c.gov})`;
        const dd = document.createElement("dd");
        dd.className = "mono";
        dd.textContent = `${c.cur} / ${c.range}`;
        row.append(dt, dd);
        clocksList.appendChild(row);
      }
    }

    $("ov-zram-algo").textContent = `zram: ${s.zramAlgo}`;
    if (s.zramCompBytes > 0) {
      const ratio = (s.zramOrigBytes / s.zramCompBytes).toFixed(2);
      const savedMb = ((s.zramOrigBytes - s.zramMemBytes) / 1048576).toFixed(1);
      $("ov-zram-saved").textContent = `${savedMb} MiB (${ratio}x)`;
    } else {
      $("ov-zram-saved").textContent = "0 MiB (idle)";
    }
    $("ov-psi-mem").textContent = s.psiMem;
    const damonMb = (s.damonReclaimedBytes / 1048576).toFixed(1);
    $("ov-damon-state").textContent = s.damonEnabled
      ? `Active (${damonMb} MiB reclaimed)`
      : `Standby (opt-in off)`;
    $("ov-suspend").textContent = `${s.suspendOk} ok / ${s.suspendFail} fail`;
    $("ov-stack-summary").textContent =
      `${s.sys.rcuLazy ? "RCU_LAZY" : "RCU_STD"} / ${s.sys.bore ? "BORE" : "CFS"} / ${s.sys.tcp} / ${s.sys.io}`;

    const featList = $("ov-feature-list");
    featList.innerHTML = "";
    const pairs = (s.identity.features || "").trim().split(/\s+/).filter(Boolean);
    let activeCount = 0;
    for (const pair of pairs) {
      const [k, v] = pair.split("=");
      if (!k) continue;
      const on = v === "1";
      if (on) activeCount++;
      const li = document.createElement("li");
      li.className = "flag-item mono";
      li.dataset.active = on ? "1" : "0";
      const nameSpan = document.createElement("span");
      nameSpan.textContent = k;
      const stateSpan = document.createElement("span");
      stateSpan.className = "flag-state";
      stateSpan.textContent = on ? "ON" : "OFF";
      li.append(nameSpan, stateSpan);
      featList.appendChild(li);
    }
    $("ov-feature-count").textContent = `${activeCount} of ${pairs.length} enabled`;

    /* Power */
    const ch = s.charge;
    $("pwr-bypass-toggle").checked = ch.bypass;
    $("pwr-bypass-toggle").disabled = !ch.control_supported;
    $("pwr-bypass-state").textContent = ch.bypass ? (ch.state_limited ? "Bypassing" : "Floor guard") : "Off";

    $("pwr-limit-toggle").checked = ch.enabled;
    $("pwr-limit-toggle").disabled = !ch.control_supported;
    $("pwr-limit-state").textContent = ch.enabled ? "Active" : "Stock";
    $("save-charge-btn").disabled = !ch.control_supported;
    $("pwr-unsupported-note").hidden = ch.control_supported;

    $("pwr-cap-status").textContent = `${ch.battery_capacity}% (${ch.battery_status})`;
    $("pwr-temp").textContent = `${(ch.battery_temp_decideg / 10).toFixed(1)}°C`;
    $("pwr-vi").textContent = `${(ch.battery_voltage_uv / 1e6).toFixed(2)}V / ${(ch.battery_current_ua / 1000).toFixed(0)} mA`;
    $("pwr-method").textContent = ch.control_supported
      ? `${ch.control_supply} (${ch.control_method})`
      : "Telemetry only";
    $("pwr-enforce-meta").textContent = `Re-enforcements: ${ch.enforce_count}`;

    setInputIfIdle("pwr-stop-pct", ch.stop_pct);
    setInputIfIdle("pwr-resume-pct", ch.resume_pct);
    setInputIfIdle("pwr-max-temp", (ch.max_temp_decideg / 10).toFixed(1));
    setInputIfIdle("pwr-bypass-min", ch.bypass_min_pct);

    /* Tuning */
    const tb = s.touch;
    $("tb-enabled").checked = tb.enabled;
    $("tb-thermal").checked = tb.thermal_aware;
    $("tb-big").checked = tb.boost_big_cluster;
    setInputIfIdle("tb-pct", tb.min_freq_pct);
    setInputIfIdle("tb-dur", tb.duration_ms);
    setInputIfIdle("tb-cd", tb.cooldown_ms);
    $("tb-live-pct").textContent = `eff L:${tb.effective_little_pct}% B:${tb.effective_big_pct}%`;
    $("tb-stats-meta").textContent = `Boosts: ${tb.boost_count} | Thermal scaled: ${tb.thermal_throttled_count}`;

    populateSelect($("sys-swappiness"), ["60", "100", "130"], String(s.sys.swappiness));
    populateSelect($("sys-tcp"), s.sys.tcpAvail, s.sys.tcp);
    populateSelect($("sys-io"), s.sys.ioAvail, s.sys.io);
    $("sys-damon").checked = s.damonEnabled;
    $("sys-bore").checked = s.sys.bore;
    $("sys-rcu").checked = s.sys.rcuLazy;
    $("sys-wq").checked = s.sys.wqPe;

    /* Wakelocks */
    const wl = s.wakelock;
    $("wl-enabled-toggle").checked = wl.enabled;
    $("wl-enabled-state").textContent = wl.enabled ? "Blocking" : "Audit only";
    $("wl-stats-bar").textContent =
      `Blocked events: ${wl.blocked_count} | Active blocklist: ${wl.blocklist_entries} | Protected rejections: ${wl.rejected_protected}`;

    const tbody = $("wl-table-body");
    tbody.innerHTML = "";
    if (!wl.top.length) {
      $("wl-table-wrap").hidden = true;
      $("wl-empty").hidden = false;
    } else {
      $("wl-table-wrap").hidden = false;
      $("wl-empty").hidden = true;
      for (const item of wl.top) {
        const tr = document.createElement("tr");

        const tdName = document.createElement("td");
        const nameSpan = document.createElement("span");
        nameSpan.className = "ws-name mono";
        nameSpan.textContent = item.name;
        tdName.appendChild(nameSpan);
        if (item.active) {
          const activeTag = document.createElement("span");
          activeTag.className = "ws-active-tag";
          activeTag.textContent = "ACTIVE";
          tdName.appendChild(activeTag);
        }

        const tdPrev = document.createElement("td");
        tdPrev.className = "mono";
        tdPrev.textContent = fmtDurationMs(item.preventMs);

        const tdTot = document.createElement("td");
        tdTot.className = "mono";
        tdTot.textContent = `${fmtDurationMs(item.totalMs)} (${item.count})`;

        const tdAct = document.createElement("td");
        if (item.isProtected) {
          const span = document.createElement("span");
          span.className = "protected-label";
          span.textContent = "Protected";
          tdAct.appendChild(span);
        } else {
          const isBlocked = wl.blocklist.includes(item.name) || item.blocked === 1;
          const btn = document.createElement("button");
          btn.type = "button";
          btn.className = isBlocked ? "btn-danger btn-compact" : "btn-secondary btn-compact";
          btn.textContent = isBlocked ? "Unblock" : "Block";
          btn.addEventListener("click", () => toggleWakelockEntry(item.name, !isBlocked));
          tdAct.appendChild(btn);
        }

        tr.append(tdName, tdPrev, tdTot, tdAct);
        tbody.appendChild(tr);
      }
    }

    const now = new Date().toLocaleTimeString([], { hour12: false });
    $("footer-sync").textContent = sampleMode
      ? `Sample preview updated: ${now}`
      : `Last live sync: ${now}`;
  }

  function showActivePanel() {
    for (const panel of document.querySelectorAll(".view-panel")) {
      panel.hidden = panel.id !== `panel-${currentView}`;
    }
  }

  function switchView(viewName) {
    currentView = viewName;
    for (const tab of document.querySelectorAll(".nav-btn[data-view]")) {
      const selected = tab.dataset.view === viewName;
      tab.classList.toggle("is-active", selected);
      tab.setAttribute("aria-selected", String(selected));
    }
    if (currentState) {
      showActivePanel();
    }
  }

  async function refreshTelemetry(manual = false) {
    if (sampleMode) {
      setConnState("sample", "Sample");
      renderState(SAMPLE_STATE);
      if (manual) showToast("Sample snapshot refreshed.");
      return;
    }

    if (!hasKsuBridge()) {
      $("state-loading").hidden = true;
      for (const p of document.querySelectorAll(".view-panel")) p.hidden = true;
      $("state-offline").hidden = false;
      setConnState("error", "No bridge");
      return;
    }

    try {
      const res = await execRoot(TELEMETRY_SCRIPT);
      if (res.errno !== 0 && !res.stdout) {
        throw new Error(res.stderr || `Shell exit ${res.errno}`);
      }
      const parsed = parseTelemetry(res.stdout);
      setConnState(pollingActive ? "live" : "paused", pollingActive ? "Live" : "Paused");
      renderState(parsed);
      if (manual) showToast("Telemetry synced from kernel.");
    } catch (err) {
      $("state-loading").hidden = true;
      if (!currentState) {
        $("offline-title").textContent = "Failed to read kernel sysfs";
        $("offline-reason").textContent = String(err.message || err);
        $("state-offline").hidden = false;
      }
      setConnState("error", "Read error");
      showToast(`Telemetry read failed: ${err.message || err}`, "error");
    }
  }

  function sanitizeVal(v) {
    return String(v).replace(/[^a-zA-Z0-9 _.;:-]/g, "");
  }

  async function persistConfigAndApply(writes, configUpdates, successMsg) {
    if (sampleMode) {
      renderState(SAMPLE_STATE);
      showToast(`${successMsg} (sample preview only)`);
      return true;
    }

    const lines = ["mkdir -p /data/adb/aurvy"];
    for (const [path, val] of writes) {
      const clean = sanitizeVal(val);
      lines.push(`[ -w '${path}' ] && printf '%s' '${clean}' > '${path}'`);
    }
    for (const [key, val] of Object.entries(configUpdates)) {
      const cleanK = sanitizeVal(key);
      const cleanV = sanitizeVal(val);
      lines.push(
        `touch '${CONFIG_PATH}'; grep -v '^${cleanK}=' '${CONFIG_PATH}' > '${CONFIG_PATH}.tmp' 2>/dev/null || true; printf '%s=%s\\n' '${cleanK}' '${cleanV}' >> '${CONFIG_PATH}.tmp'; mv '${CONFIG_PATH}.tmp' '${CONFIG_PATH}'`
      );
    }

    try {
      const res = await execRoot(lines.join("\n"));
      if (res.errno !== 0) {
        throw new Error(res.stderr || `Exit ${res.errno}`);
      }
      showToast(successMsg);
      await refreshTelemetry(false);
      return true;
    } catch (err) {
      showToast(`Write failed: ${err.message || err}`, "error");
      return false;
    }
  }

  async function toggleWakelockEntry(name, add) {
    if (!currentState) return;
    const set = new Set(currentState.wakelock.blocklist);
    if (add) set.add(name);
    else set.delete(name);
    const nextList = Array.from(set);
    const joined = nextList.join(";");

    if (sampleMode) {
      SAMPLE_STATE.wakelock.blocklist = nextList;
      SAMPLE_STATE.wakelock.blocklist_entries = nextList.length;
      for (const row of SAMPLE_STATE.wakelock.top) {
        row.blocked = set.has(row.name) ? 1 : 0;
      }
      renderState(SAMPLE_STATE);
      showToast(`${add ? "Added" : "Removed"} ${name} (sample preview only)`);
      return;
    }

    await persistConfigAndApply(
      [["/sys/kernel/aurvy_wakelock/blocklist", joined]],
      { wl_blocklist: joined },
      `${add ? "Blocked" : "Unblocked"} ${name} and saved to boot config.`
    );
  }

  function startPolling() {
    stopPolling();
    if (!pollingActive) return;
    pollTimer = setInterval(() => {
      if (!document.hidden && !sampleMode) {
        refreshTelemetry(false);
      }
    }, POLL_INTERVAL_MS);
  }

  function stopPolling() {
    if (pollTimer) {
      clearInterval(pollTimer);
      pollTimer = null;
    }
  }

  function wireEvents() {
    /* Tabs + Arrow key navigation */
    const tabBtns = Array.from(document.querySelectorAll(".nav-btn[data-view]"));
    tabBtns.forEach((btn, idx) => {
      btn.addEventListener("click", () => switchView(btn.dataset.view));
      btn.addEventListener("keydown", (e) => {
        let next = -1;
        if (e.key === "ArrowRight" || e.key === "ArrowDown") next = (idx + 1) % tabBtns.length;
        if (e.key === "ArrowLeft" || e.key === "ArrowUp") next = (idx - 1 + tabBtns.length) % tabBtns.length;
        if (e.key === "Home") next = 0;
        if (e.key === "End") next = tabBtns.length - 1;
        if (next >= 0) {
          e.preventDefault();
          tabBtns[next].focus();
          switchView(tabBtns[next].dataset.view);
        }
      });
    });

    /* Desktop rail collapse */
    $("rail-collapse-btn").addEventListener("click", () => {
      const shell = $("app-shell");
      const collapsed = shell.classList.toggle("is-collapsed");
      const btn = $("rail-collapse-btn");
      btn.setAttribute("aria-expanded", String(!collapsed));
      btn.setAttribute("aria-label", collapsed ? "Expand navigation rail" : "Collapse navigation rail");
    });

    /* Theme toggle */
    $("theme-toggle-btn").addEventListener("click", () => {
      const cur = document.documentElement.dataset.theme;
      setTheme(cur === "light" ? "dark" : "light");
    });

    /* Live poll pause/resume */
    $("poll-toggle-btn").addEventListener("click", () => {
      pollingActive = !pollingActive;
      const btn = $("poll-toggle-btn");
      btn.setAttribute("aria-pressed", String(pollingActive));
      btn.setAttribute("aria-label", pollingActive ? "Pause live telemetry polling" : "Resume live telemetry polling");
      $("poll-toggle-label").textContent = pollingActive ? "Pause" : "Resume";
      if (pollingActive) {
        startPolling();
        if (!sampleMode && hasKsuBridge()) setConnState("live", "Live");
      } else {
        stopPolling();
        if (!sampleMode && hasKsuBridge()) setConnState("paused", "Paused");
      }
    });

    /* Manual refresh */
    $("refresh-btn").addEventListener("click", () => refreshTelemetry(true));

    /* Offline error actions */
    $("retry-live-btn").addEventListener("click", () => {
      sampleMode = false;
      $("state-offline").hidden = true;
      $("state-loading").hidden = false;
      refreshTelemetry(true);
    });
    $("enter-sample-btn").addEventListener("click", () => {
      sampleMode = true;
      refreshTelemetry(false);
    });
    $("exit-sample-btn").addEventListener("click", () => {
      sampleMode = false;
      currentState = null;
      $("sample-banner").hidden = true;
      $("state-loading").hidden = false;
      refreshTelemetry(false);
    });

    /* Gaming Bypass quick toggle */
    $("pwr-bypass-toggle").addEventListener("change", async (e) => {
      const on = e.target.checked;
      if (sampleMode) {
        SAMPLE_STATE.charge.bypass = on;
        SAMPLE_STATE.charge.state_limited = on;
        SAMPLE_STATE.charge.battery_current_ua = on ? 0 : 1450000;
        SAMPLE_STATE.charge.battery_status = on ? "Not charging" : "Charging";
      }
      await persistConfigAndApply(
        [["/sys/module/aurvy_charge_ctrl/parameters/bypass", on ? "1" : "0"]],
        { charge_bypass: on ? "1" : "0" },
        on ? "Gaming bypass enabled (battery idle)." : "Gaming bypass disabled."
      );
    });

    /* Charge Limit master toggle */
    $("pwr-limit-toggle").addEventListener("change", async (e) => {
      const on = e.target.checked;
      if (sampleMode) SAMPLE_STATE.charge.enabled = on;
      await persistConfigAndApply(
        [["/sys/module/aurvy_charge_ctrl/parameters/enabled", on ? "1" : "0"]],
        { charge_enabled: on ? "1" : "0" },
        on ? "Charge cutoff & thermal guard enabled." : "Restored stock charging limit."
      );
    });

    /* Charge policy form submit with strict validation */
    $("charge-form").addEventListener("submit", async (e) => {
      e.preventDefault();
      const errEl = $("charge-form-error");
      const stop = parseInt($("pwr-stop-pct").value, 10);
      const resume = parseInt($("pwr-resume-pct").value, 10);
      const maxTempC = parseFloat($("pwr-max-temp").value);
      const bypassMin = parseInt($("pwr-bypass-min").value, 10);

      if (Number.isNaN(stop) || stop < 50 || stop > 100) {
        errEl.textContent = "Stop charging % must be between 50 and 100.";
        errEl.hidden = false;
        return;
      }
      if (Number.isNaN(resume) || resume < 10 || resume >= stop) {
        errEl.textContent = "Resume hysteresis % must be between 10 and strictly below stop %.";
        errEl.hidden = false;
        return;
      }
      if (Number.isNaN(maxTempC) || maxTempC < 38 || maxTempC > 48) {
        errEl.textContent = "Thermal pause limit must be between 38.0°C and 48.0°C.";
        errEl.hidden = false;
        return;
      }
      if (Number.isNaN(bypassMin) || bypassMin < 10 || bypassMin > 50) {
        errEl.textContent = "Bypass safety floor must be between 10% and 50%.";
        errEl.hidden = false;
        return;
      }
      errEl.hidden = true;

      const decideg = Math.round(maxTempC * 10);
      const enabled = $("pwr-limit-toggle").checked ? "1" : "0";
      if (sampleMode) {
        SAMPLE_STATE.charge.stop_pct = stop;
        SAMPLE_STATE.charge.resume_pct = resume;
        SAMPLE_STATE.charge.max_temp_decideg = decideg;
        SAMPLE_STATE.charge.bypass_min_pct = bypassMin;
        SAMPLE_STATE.charge.enabled = enabled === "1";
      }

      await persistConfigAndApply(
        [
          ["/sys/module/aurvy_charge_ctrl/parameters/stop_pct", stop],
          ["/sys/module/aurvy_charge_ctrl/parameters/resume_pct", resume],
          ["/sys/module/aurvy_charge_ctrl/parameters/max_temp_decideg", decideg],
          ["/sys/module/aurvy_charge_ctrl/parameters/bypass_min_pct", bypassMin],
          ["/sys/module/aurvy_charge_ctrl/parameters/enabled", enabled],
        ],
        {
          charge_stop_pct: stop,
          charge_resume_pct: resume,
          charge_max_temp: decideg,
          charge_bypass_min: bypassMin,
          charge_enabled: enabled,
        },
        `Power policy saved (stop ${stop}%, resume ${resume}%, max ${maxTempC.toFixed(1)}°C).`
      );
    });

    /* Touch Response Engine v2 form */
    $("touch-form").addEventListener("submit", async (e) => {
      e.preventDefault();
      const errEl = $("touch-form-error");
      const pct = parseInt($("tb-pct").value, 10);
      const dur = parseInt($("tb-dur").value, 10);
      const cd = parseInt($("tb-cd").value, 10);

      if (Number.isNaN(pct) || pct < 0 || pct > 85) {
        errEl.textContent = "Boost floor must be between 0% and 85%.";
        errEl.hidden = false;
        return;
      }
      if (Number.isNaN(dur) || dur < 20 || dur > 500) {
        errEl.textContent = "Duration must be between 20 ms and 500 ms.";
        errEl.hidden = false;
        return;
      }
      if (Number.isNaN(cd) || cd < 0 || cd > 250) {
        errEl.textContent = "Cooldown must be between 0 ms and 250 ms.";
        errEl.hidden = false;
        return;
      }
      errEl.hidden = true;

      const en = $("tb-enabled").checked ? "Y" : "N";
      const th = $("tb-thermal").checked ? "Y" : "N";
      const big = $("tb-big").checked ? "Y" : "N";

      if (sampleMode) {
        SAMPLE_STATE.touch.enabled = en === "Y";
        SAMPLE_STATE.touch.thermal_aware = th === "Y";
        SAMPLE_STATE.touch.boost_big_cluster = big === "Y";
        SAMPLE_STATE.touch.min_freq_pct = pct;
        SAMPLE_STATE.touch.duration_ms = dur;
        SAMPLE_STATE.touch.cooldown_ms = cd;
        SAMPLE_STATE.touch.effective_little_pct = pct;
        SAMPLE_STATE.touch.effective_big_pct = big === "Y" ? pct : 0;
      }

      await persistConfigAndApply(
        [
          ["/sys/module/aurvy_touch_boost/parameters/enabled", en],
          ["/sys/module/aurvy_touch_boost/parameters/thermal_aware", th],
          ["/sys/module/aurvy_touch_boost/parameters/boost_big_cluster", big],
          ["/sys/module/aurvy_touch_boost/parameters/min_freq_pct", pct],
          ["/sys/module/aurvy_touch_boost/parameters/duration_ms", dur],
          ["/sys/module/aurvy_touch_boost/parameters/cooldown_ms", cd],
        ],
        {
          touch_enabled: en,
          touch_thermal_aware: th,
          touch_big_cluster: big,
          touch_min_freq_pct: pct,
          touch_duration_ms: dur,
          touch_cooldown_ms: cd,
        },
        `Touch boost updated (${pct}% floor, ${dur} ms, thermal ${th === "Y" ? "on" : "off"}).`
      );
    });

    /* System Tuning form */
    $("sys-form").addEventListener("submit", async (e) => {
      e.preventDefault();
      const swap = $("sys-swappiness").value;
      const tcp = $("sys-tcp").value;
      const io = $("sys-io").value;
      const damon = $("sys-damon").checked ? "Y" : "N";
      const bore = $("sys-bore").checked ? "1" : "0";
      const rcu = $("sys-rcu").checked ? "Y" : "N";
      const wq = $("sys-wq").checked ? "Y" : "N";

      if (sampleMode) {
        SAMPLE_STATE.sys.swappiness = Number(swap);
        SAMPLE_STATE.sys.tcp = tcp;
        SAMPLE_STATE.sys.io = io;
        SAMPLE_STATE.damonEnabled = damon === "Y";
        SAMPLE_STATE.sys.bore = bore === "1";
        SAMPLE_STATE.sys.rcuLazy = rcu === "Y";
        SAMPLE_STATE.sys.wqPe = wq === "Y";
      }

      await persistConfigAndApply(
        [
          ["/proc/sys/vm/swappiness", swap],
          ["/proc/sys/net/ipv4/tcp_congestion_control", tcp],
          ["/sys/block/sda/queue/scheduler", io],
          ["/sys/block/mmcblk0/queue/scheduler", io],
          ["/sys/module/damon_reclaim/parameters/enabled", damon],
          ["/proc/sys/kernel/sched_bore", bore],
          ["/sys/module/rcutree/parameters/rcu_lazy_enable", rcu],
          ["/sys/module/workqueue/parameters/power_efficient", wq],
        ],
        {
          vm_swappiness: swap,
          tcp_cong: tcp,
          io_sched: io,
          damon_enabled: damon,
          sched_bore: bore,
          rcu_lazy: rcu,
          wq_pe: wq,
        },
        `Profile saved (swappiness ${swap}, ${tcp}, ${io}, DAMON ${damon === "Y" ? "on" : "off"}).`
      );
    });

    /* Wakelock blocker toggle */
    $("wl-enabled-toggle").addEventListener("change", async (e) => {
      const on = e.target.checked;
      if (sampleMode) SAMPLE_STATE.wakelock.enabled = on;
      await persistConfigAndApply(
        [["/sys/kernel/aurvy_wakelock/enabled", on ? "1" : "0"]],
        { wl_enabled: on ? "1" : "0" },
        on ? "Wakelock safe blocker enabled." : "Wakelock blocker set to audit-only mode."
      );
    });

    /* Reset Confirmation Dialog (Escape + focus return) */
    const dialog = $("reset-dialog");
    $("open-reset-dialog-btn").addEventListener("click", (e) => {
      lastTriggerEl = e.currentTarget;
      dialog.showModal();
    });
    $("reset-cancel-btn").addEventListener("click", () => {
      dialog.close();
    });
    dialog.addEventListener("close", () => {
      if (lastTriggerEl) lastTriggerEl.focus();
    });
    dialog.addEventListener("click", (e) => {
      if (e.target === dialog) dialog.close();
    });
    $("reset-confirm-btn").addEventListener("click", async () => {
      dialog.close();
      if (sampleMode) {
        SAMPLE_STATE.charge.enabled = false;
        SAMPLE_STATE.charge.bypass = false;
        SAMPLE_STATE.charge.stop_pct = 100;
        SAMPLE_STATE.charge.resume_pct = 95;
        SAMPLE_STATE.touch.min_freq_pct = 55;
        SAMPLE_STATE.touch.duration_ms = 80;
        SAMPLE_STATE.sys.swappiness = 100;
        SAMPLE_STATE.sys.tcp = "bbr3";
        SAMPLE_STATE.sys.io = "adios";
        SAMPLE_STATE.damonEnabled = false;
        SAMPLE_STATE.wakelock.enabled = false;
        SAMPLE_STATE.wakelock.blocklist = [];
        SAMPLE_STATE.wakelock.blocklist_entries = 0;
        renderState(SAMPLE_STATE);
        showToast("Sample preview reset to AURVY defaults.");
        return;
      }

      const resetCmd = [
        `rm -f '${CONFIG_PATH}'`,
        "printf '0' > /sys/module/aurvy_charge_ctrl/parameters/bypass 2>/dev/null || true",
        "printf '0' > /sys/module/aurvy_charge_ctrl/parameters/enabled 2>/dev/null || true",
        "printf '100' > /sys/module/aurvy_charge_ctrl/parameters/stop_pct 2>/dev/null || true",
        "printf '95' > /sys/module/aurvy_charge_ctrl/parameters/resume_pct 2>/dev/null || true",
        "printf 'Y' > /sys/module/aurvy_touch_boost/parameters/enabled 2>/dev/null || true",
        "printf 'Y' > /sys/module/aurvy_touch_boost/parameters/thermal_aware 2>/dev/null || true",
        "printf '55' > /sys/module/aurvy_touch_boost/parameters/min_freq_pct 2>/dev/null || true",
        "printf '80' > /sys/module/aurvy_touch_boost/parameters/duration_ms 2>/dev/null || true",
        "printf '100' > /proc/sys/vm/swappiness 2>/dev/null || true",
        "printf 'N' > /sys/module/damon_reclaim/parameters/enabled 2>/dev/null || true",
        "printf 'bbr3' > /proc/sys/net/ipv4/tcp_congestion_control 2>/dev/null || true",
        "printf 'adios' > /sys/block/sda/queue/scheduler 2>/dev/null || true",
        "printf 'adios' > /sys/block/mmcblk0/queue/scheduler 2>/dev/null || true",
        "printf '1' > /proc/sys/kernel/sched_bore 2>/dev/null || true",
        "printf 'Y' > /sys/module/rcutree/parameters/rcu_lazy_enable 2>/dev/null || true",
        "printf 'Y' > /sys/module/workqueue/parameters/power_efficient 2>/dev/null || true",
        "printf '0' > /sys/kernel/aurvy_wakelock/enabled 2>/dev/null || true",
        "printf '' > /sys/kernel/aurvy_wakelock/blocklist 2>/dev/null || true",
      ].join("\n");

      try {
        await execRoot(resetCmd);
        showToast("Boot profile removed and AURVY kernel defaults restored.");
        await refreshTelemetry(false);
      } catch (err) {
        showToast(`Reset failed: ${err.message || err}`, "error");
      }
    });
  }

  function init() {
    if (hasKsuBridge() && typeof window.ksu.enableEdgeToEdge === "function") {
      try {
        window.ksu.enableEdgeToEdge(true);
      } catch (_) {}
    }

    let savedTheme = "dark";
    try {
      savedTheme = localStorage.getItem("aurvy_theme") || "dark";
    } catch (_) {}
    setTheme(savedTheme);
    wireEvents();
    refreshTelemetry(false);
    startPolling();
  }

  document.addEventListener("DOMContentLoaded", init);
})();
