#!/system/bin/sh
# AURVY Kernel benchmark, run as root on the phone.
#
# Game benchmark: open your game, start this, unplug the cable and play. It turns
# one feature off and on in rounds (OFF ON ON OFF OFF ON ON OFF) and compares them.
#   sh aurvy_bench.sh game [read|mem|gpu|touch|ddr|cass|bore|none] [minutes]
#        gpu = minimum GPU speed (GPU_PCT, default 60% of the top speed)
#        read = read 128 KB instead of up to 1 MB around a missing piece of a file
#        mem = swap out idle apps earlier, so the game's files stay in memory
#        none = only record. Default: gpu, 8 minutes
#        gpu, touch and ddr add heat, so they stop early when the phone is hot.
#        Raw numbers for a closer look are saved next to the result (.why, .log).
#   sh aurvy_bench.sh show [file]   print the last result
#   sh aurvy_bench.sh stop          stop early and put the setting back
#
# System snapshot (memory, storage, network, temperatures):
#   sh aurvy_bench.sh [app_package_name]
#   Frame times here cover normal apps only. Use "game" for games.

DIR=/data/local/tmp/aurvy_bench
GED=/sys/kernel/ged/hal
GPUFREQ=/proc/gpufreqv2
BATT=/sys/class/power_supply/battery

die() { echo "$1"; exit 1; }

# First line of a file in V, without starting a process. Empty if unreadable.
# Android's read takes one byte at a time, but /proc/sys only answers once: 100 became 1.
rd() { V=; case "$1" in /proc/sys/*) V=$(cat "$1") ;; *) read -r V < "$1" ;; esac 2>/dev/null; }

zone() {
    for z in /sys/class/thermal/thermal_zone*; do
        rd "$z/type"
        [ "$V" = "$1" ] && { echo "$z/temp"; return; }
    done
}

# Sets NODE, OFF, ON and WHAT for one feature. LOAD: it raises speeds.
knob() {
    NODE='' OFF='' ON='' WHAT='' LOAD='' K=$1
    case "$K" in
        gpu)
            NODE=$GED/custom_boost_gpu_freq
            rd "$NODE"; OFF=$V
            # Slowest step that still reaches the wanted share of the top speed.
            set -- $(awk -v pct="${GPU_PCT:-60}" '/freq/ {
                gsub(/[^0-9]+/, " ")
                if (!max) max = $2
                if ($2 * 100 >= max * pct) { i = $1 + 0; f = $2 }
            } END { if (f) print i, int(f / 1000) }' $GPUFREQ/gpu_working_opp_table 2>/dev/null)
            ON=$1 WHAT="GPU minimum $2 MHz" LOAD=1 ;;
        touch) NODE=/sys/module/aurvy_touch_boost/parameters/enabled OFF=N ON=Y WHAT="Touch boost" LOAD=1 ;;
        cass) NODE=/proc/sys/kernel/sched_cass OFF=0 ON=1 WHAT="CASS" ;;
        bore) NODE=/proc/sys/kernel/sched_burst_penalty_scale OFF=0 ON=1280 WHAT="BORE" ;;
        ddr) NODE=/sys/module/aurvy_devfreq_boost/parameters/boost_ddr OFF=N ON=Y WHAT="DRAM boost" LOAD=1 ;;
        read) NODE=/sys/module/filemap/parameters/mmap_readaround_kb OFF=0 ON=128 WHAT="Small read-around" ;;
        mem) NODE=/proc/sys/vm/swappiness; rd $NODE; OFF=$V ON=160 WHAT="Swappiness 160 instead of $V" ;;
        none) WHAT="Recording only"; return ;;
        *) die "Unknown feature '$K'. Choose read, mem, gpu, touch, ddr, cass, bore or none." ;;
    esac
    rd "$NODE"; ORIG=$V
    [ -n "$ORIG" ] && [ -n "$OFF" ] && [ -n "$ON" ] || die "This phone or kernel has no switch for '$K'."
}

recorder() { rd $DIR/pid; [ -n "$V" ] && grep -q aurvy_bench "/proc/$V/cmdline" 2>/dev/null; }

game() {
    MIN=${2:-8}
    case "$MIN" in *[!0-9]*) die "Minutes must be a number." ;; esac
    [ "$MIN" -ge 4 ] && [ "$MIN" -le 60 ] || die "Choose 4 to 60 minutes."
    [ "$(id -u)" = 0 ] || die "Run this as root (su)."
    knob "${1:-gpu}"
    recorder && die "Already recording. To stop it: sh $0 stop"
    mkdir -p $DIR
    setsid sh "$0" record "$K" "$MIN" </dev/null >$DIR/log 2>&1 &
    echo "$WHAT: recording starts in 20 seconds and takes about $MIN minutes."
    echo "Unplug the cable now and play normally. A notification tells you when it is done."
    echo "Then plug in and run: sh $0 show"
}

stop() {
    recorder || die "Nothing is recording."
    kill "$V" && echo "Stopping. The setting is back in a second."
}

finish() {
    [ -n "$NODE" ] && echo "$ORIG" > "$NODE"
    kill "$KLOG" 2>/dev/null
    [ -n "$WAS" ] || dumpsys SurfaceFlinger --timestats -disable -clear > /dev/null
    rm -f $DIR/pid
    cmd notification post -t "AURVY benchmark" aurvy "Finished. Plug in and run: show" > /dev/null 2>&1
}

pause() { p=0; while [ $p -lt "$1" ]; do sleep 1; p=$((p + 1)); done; }

# S: window, chip/GPU/battery temperature, big cores now/limit, GPU now/minimum/limit
# step/who limits it, battery current/voltage/status, GPU load/blocked/idle
sample() {
    rd "$ZS"; soc=${V:-0}; rd "$ZG"; gt=${V:-0}; rd "$ZB"; bt=${V:-0}
    # A thermal module can fake those files, so our kernel's own readings come first.
    { while IFS='=' read -r k v; do case "$k=$v" in
        *missing) ;; soc_max_mc=*) soc=$v ;; gpu1_mc=*) gt=$v ;; battery_mc=*) bt=$v ;;
    esac; done < /sys/kernel/aurvy/thermal_stats; } 2>/dev/null
    rd "$BIG/scaling_cur_freq"; cur=${V:-0}; rd "$BIG/scaling_max_freq"; max=${V:-0}
    rd $GED/current_freqency; gf=${V#* } gi=${V%% *}
    fl=-1 lim=0 who=-
    { while read -r id name x c f ce x; do
        case "$id" in [0-9]*) ;; *) continue ;; esac
        [ "$name" = FPSGO ] && fl=$f
        # SEGMENT is this chip's own permanent top speed, not a limit on it.
        [ "$name" != SEGMENT ] && [ "$ce" = 1 ] && [ "$c" -gt $lim ] && { lim=$c; who=$name; }
    done < $GPUFREQ/limit_table; } 2>/dev/null
    # A GPU locked to a faster step (tuning apps do that) ignores the limit.
    [ "${gi:-99}" -lt $lim ] && lim=0 who=-
    rd $GED/gpu_utilization; gu=$V
    rd $BATT/current_now; ua=${V:-0}; rd $BATT/voltage_now; uv=${V:-0}; rd $BATT/status
    echo "S $w $soc $gt $bt $cur $max ${gf:-0} $fl $lim $who $ua $uv ${V:-?} $gu"
    # A feature that raises speeds adds heat, so end that before anything gets damaged.
    [ -n "$LOAD" ] && { [ "$bt" -ge 48000 ] || [ "$soc" -ge 95000 ]; } && HOT=1
}

# W: window, round, state, start, end. C: heat controls in use. F: frames per layer.
frames() {
    rd /proc/uptime
    echo "W $w $b $st $last ${V%% *}"; last=${V%% *}
    for c in /sys/class/thermal/cooling_device*; do
        rd "$c/cur_state"
        # Transsion's cooler idles at 10000000000, not at 0.
        case "$V" in ''|0|10000000000) ;; *) rd "$c/type"; echo "C $w $V" ;; esac
    done
    dumpsys SurfaceFlinger --timestats -dump -clear -maxlayers 8 | awk -v w="$w" '
        /^uid = / { uid = $3 }
        /^layerName = / { name = substr($0, 13); sub(/#[0-9]+$/, "", name); gsub(/ /, "_", name) }
        /^present2present histogram/ {
            getline; n = 0; s = ""
            for (i = 1; i <= NF; i++) { split($i, a, "ms="); if (a[2] + 0) { n += a[2]; s = s " " a[1] ":" a[2] } }
            if (n) print "F", w, uid ":" name, n s
        }'
}

# What the game may be waiting for: memory, storage, a free core or the GPU.
why() {
    echo "@ $w $last"
    set --
    for p in $(cat /dev/cpuset/top-app/cgroup.procs); do
        set -- "$@" /proc/$p/task/[0-9]*/stat /proc/$p/task/[0-9]*/schedstat
    done
    grep -s '' /proc/pressure/* /proc/vmstat /proc/meminfo /proc/stat \
        $GPUFREQ/gpufreq_status /sys/class/devfreq/*/cur_freq "$@"
}

record() {
    knob "$1"; echo $$ > $DIR/pid
    for BIG in /sys/devices/system/cpu/cpufreq/policy*; do :; done
    ZS=$(zone soc_max) ZG=$(zone gpu1) ZB=$(zone battery)
    WAS=$(dumpsys SurfaceFlinger --timestats -dump -maxlayers 0 | head -n 1)
    trap finish EXIT; trap 'exit 1' HUP INT TERM
    dumpsys SurfaceFlinger --timestats -enable -clear > /dev/null
    OUT=$DIR/$(date +%Y%m%d-%H%M%S)-$K.txt
    rd "$BIG/cpuinfo_max_freq"; echo "H $K ${ON:--} ${V:-0} $2 $WHAT" > "$OUT"
    dmesg -w > "$OUT.log" 2>/dev/null & KLOG=$!
    pause 20
    b=0 w=0 last=0 HOT='' wins=$(($2 * 60 / 8 / 5 - 1))
    while [ $b -lt 8 ] && [ -z "$HOT" ]; do
        st=0; [ -n "$NODE" ] && case $((b % 4)) in
            1|2) st=1; echo "$ON" > "$NODE" ;;
            *) echo "$OFF" > "$NODE" ;;
        esac
        pause 5; frames > /dev/null     # settle, then start counting
        n=0
        while [ $n -lt $wins ] && [ -z "$HOT" ]; do
            w=$((w + 1)); n=$((n + 1)); s=0
            # Counts the real clock ticks of every core. The speed files only show the request.
            simpleperf stat -a --per-core -e cpu-cycles --csv --duration 4 >> "$OUT.why" 2>&1 &
            while [ $s -lt 5 ]; do sleep 1; sample; s=$((s + 1)); done
            frames
            why >> "$OUT.why" 2>/dev/null
        done
        b=$((b + 1))
    done >> "$OUT"
    if [ -n "$HOT" ]; then echo X >> "$OUT"; fi
}

show() {
    f=${1:-$(ls -t $DIR/*.txt 2>/dev/null | head -n 1)}
    [ -r "$f" ] || die "No recording found."
    awk '
    function add(k, w,   i, n, p, x) {
        fr[k] += wf[w]; sec[k] += dt[w]; n = split(hs[w, game], p, " ")
        for (i = 1; i <= n; i++) { split(p[i], x, ":"); h[k, x[1]] += x[2] }
    }
    function median(k,   ms, c) {
        for (ms = 0; ms <= 1000; ms++) if ((k, ms) in h) { c += h[k, ms]; if (c >= fr[k] / 2) return ms }
    }
    function over(k, min,   ms, c) { for (ms = 0; ms <= 1000; ms++) if (ms >= min && (k, ms) in h) c += h[k, ms]; return c + 0 }
    function fps(k) { return sec[k] ? fr[k] / sec[k] : 0 }
    # Average speed of the slowest 1% of the frames.
    function low(k,   ms, want, c, t, x) {
        want = fr[k] / 100
        for (ms = 1000; ms > 0 && c < want; ms--) if ((k, ms) in h) {
            x = h[k, ms]; if (x > want - c) x = want - c
            c += x; t += x * ms
        }
        return t ? 1000 * c / t : 0
    }
    function row(name, fmt, a, b, note) {
        printf "%-20s %10s", name, sprintf(fmt, a)
        if (kind != "none") printf " %10s", sprintf(fmt, b)
        print (note ? "  " note : "")
    }
    function why(x) {
        if (x ~ /THERMAL/) return x " (heat)"
        if (x ~ /BATT|PBM/) return x " (battery protection)"
        return x ~ /FPSGO|APIBOOST/ ? x " (game mode of the phone)" : x
    }
    function avg(s, k) { return n[k] ? s / n[k] : 0 }
    # Only call a winner when every ON round beats every OFF round, or none does.
    function verdict(what,   r, s, v, lo, hi, c) {
        if (kind == "none") return ""
        for (r = 0; r < 8; r++) if (wins[r] >= 2) {
            s = rs[r]; v = what == "fps" ? fps("r" r) : low("r" r)
            if (!c[s]++) lo[s] = hi[s] = v
            if (v < lo[s]) lo[s] = v
            if (v > hi[s]) hi[s] = v
        }
        if (c[0] < 3 || c[1] < 3) return "not enough play time"
        if (lo[1] > hi[0]) return "ON better in every round"
        if (hi[1] < lo[0]) return "ON worse in every round"
        return "not certain, rounds overlap"
    }
    $1 == "H" { kind = $2; on = $3; cpumax = $4; min = $5; what = $6; for (i = 7; i <= NF; i++) what = what " " $i }
    $1 == "S" { smp[++ns] = $0 }
    $1 == "W" { W = $2; rd[W] = $3; st[W] = $4; dt[W] = $6 - $5 }
    $1 == "C" { heat[$2] = heat[$2] " " $3 }
    $1 == "F" { all[$3] += $4; k = $2 SUBSEP $3; fc[k] += $4; $1 = $2 = $3 = $4 = ""; hs[k] = hs[k] " " $0 }
    $1 == "X" { hot = 1 }
    END {
        for (g in all) if (all[g] > all[game]) game = g
        print what ", " min " minutes" (hot ? ", stopped early because the phone got too hot" : "")
        if (!all[game]) { print "No frames recorded. Keep the game on screen while it records."; exit 1 }
        for (w = 1; w <= W; w++) if ((w, game) in fc) {
            wf[w] = fc[w, game]; wins[rd[w]]++; rs[rd[w]] = st[w]
            add("all", w); add("s" st[w], w); add("r" rd[w], w)
        }
        for (i = 1; i <= ns; i++) {
            split(smp[i], a, " "); w = a[2]; if (!wf[w]) continue
            k = st[w]; n[k]++; N++
            soc[k] += a[3]; if (a[3] > socm[k]) socm[k] = a[3]
            bat[k] += a[5]; if (a[5] > batm[k]) batm[k] = a[5]
            cpu[k] += a[6]; gpu[k] += a[8]; if (a[9] == on) kept[k]++
            if (a[7] && a[7] < cpumax) { cap++; lim[w] = 1; if (!capm || a[7] < capm) capm = a[7] }
            if (a[10] > 0) { gl++; who[a[11]]++; lim[w] = 1 }
            if (a[14] == "Discharging") { pn[k]++; pw[k] += (a[12] < 0 ? -a[12] : a[12]) / 1e6 * a[13] / (a[13] > 1e5 ? 1e6 : 1e3) }
        }
        for (w = 1; w <= W; w++) if (wf[w]) {
            V++; add("l" (lim[w] + 0), w)
            m = split(heat[w], p, " "); for (i = 1; i <= m; i++) hc[p[i]]++
        }
        name = game; sub(/^[0-9]*:/, "", name); sub(/^[^[]*\[/, "", name); sub(/\/.*/, "", name)
        print "Game: " name ", " all[game] " frames\n"
        slow = median("all") * 1.5
        if (kind == "none") printf "%-20s\n", ""; else printf "%-20s %10s %10s\n", "", "OFF", "ON"
        row("Average FPS", "%.1f", fps("s0"), fps("s1"), verdict("fps"))
        row("1% low FPS", "%.1f", low("s0"), low("s1"), verdict("low"))
        row("Dropped frames", "%.1f%%", fr["s0"] ? over("s0", slow) * 100 / fr["s0"] : 0, fr["s1"] ? over("s1", slow) * 100 / fr["s1"] : 0)
        row("Freezes over 0.1 s", "%d", over("s0", 100), over("s1", 100))
        row("Chip average", "%.0f C", avg(soc[0], 0) / 1000, avg(soc[1], 1) / 1000)
        row("Chip highest", "%.0f C", socm[0] / 1000, socm[1] / 1000)
        row("Battery highest", "%.0f C", batm[0] / 1000, batm[1] / 1000)
        row("GPU speed", "%.0f MHz", avg(gpu[0], 0) / 1000, avg(gpu[1], 1) / 1000)
        row("Big core speed", "%.0f MHz", avg(cpu[0], 0) / 1000, avg(cpu[1], 1) / 1000)
        if (pn[0] && (pn[1] || kind == "none")) row("Battery power", "%.2f W", pw[0] / pn[0], pn[1] ? pw[1] / pn[1] : 0)
        else print "Battery power        not measured (the cable was plugged in)"
        if (kind == "gpu" && n[1] && kept[1] < n[1] * 0.9)
            printf "Note: something else on the phone changed the GPU minimum for %d%% of the ON time.\n", 100 - kept[1] * 100 / n[1]
        print "\nSpeed limits while you played"
        if (cap) printf "  Big cores: limited %d%% of the time, down to %d MHz\n", cap * 100 / N, capm / 1000
        else print "  Big cores: never limited"
        if (gl) { printf "  GPU: limited %d%% of the time by", gl * 100 / N; for (x in who) printf " %s", why(x); print "" }
        else print "  GPU: never limited"
        for (x in hc) printf "  Heat control %s: in use %d%% of the time\n", x, hc[x] * 100 / V
        if (fr["l1"] && fr["l0"]) printf "  1%% low FPS: %.1f while limited, %.1f otherwise\n", low("l1"), low("l0")
    }' "$f"
}

case "${1:-}" in
    game|record|show|stop) "$@"; exit ;;
esac

PKG="${1:-}"
TMP_FILE="/data/local/tmp/aurvy_io_bench.bin"

echo "=== AURVY Benchmark Snapshot ($(date)) ==="
echo "Kernel : $(uname -r)"
[ -r /sys/kernel/aurvy/features ] && echo "Stack  : $(cat /sys/kernel/aurvy/features)"

echo ""
echo "--- 1. ZRAM Efficiency & PSI Stalls ---"
if [ -r /sys/block/zram0/mm_stat ]; then
    awk '{
        orig=$1; comp=$2; mem=$3;
        ratio = (comp > 0) ? (orig / comp) : 0;
        saved_mb = (orig - mem) / 1048576.0;
        printf "  orig=%.1f MiB | compr=%.1f MiB | mem_used=%.1f MiB | ratio=%.2fx | net_saved=%.1f MiB\n",
               orig/1048576.0, comp/1048576.0, mem/1048576.0, ratio, saved_mb;
    }' /sys/block/zram0/mm_stat
fi
echo "  swappiness=$(cat /proc/sys/vm/swappiness) page_cluster=$(cat /proc/sys/vm/page-cluster)"
echo "  PSI mem: $(cat /proc/pressure/memory 2>/dev/null | tr '\n' ' ')"
echo "  PSI cpu: $(cat /proc/pressure/cpu 2>/dev/null | tr '\n' ' ')"
echo "  PSI io : $(cat /proc/pressure/io 2>/dev/null | tr '\n' ' ')"

echo ""
echo "--- 2. Touch Response & CPU Frequency Snapshot ---"
if [ -r /sys/module/aurvy_touch_boost/parameters/boost_count ]; then
    echo "  touch_boost_count=$(cat /sys/module/aurvy_touch_boost/parameters/boost_count) active_policies=$(cat /sys/module/aurvy_touch_boost/parameters/active_policies)"
fi
for p in /sys/devices/system/cpu/cpufreq/policy*; do
    [ -d "$p" ] || continue
    echo "  $(basename "$p"): cur=$(cat "$p/scaling_cur_freq" 2>/dev/null) kHz | gov=$(cat "$p/scaling_governor" 2>/dev/null)"
done

echo ""
echo "--- 3. Storage Sequential Write/Read (64 MiB, non-destructive) ---"
dd if=/dev/zero of="$TMP_FILE" bs=1m count=64 conv=fsync 2>&1 | tail -n 1
echo 3 > /proc/sys/vm/drop_caches 2>/dev/null || true
dd if="$TMP_FILE" of=/dev/null bs=1m count=64 2>&1 | tail -n 1
rm -f "$TMP_FILE"

echo ""
echo "--- 4. Network Latency & Jitter (1.1.1.1, 20 pings) ---"
ping -c 20 -i 0.2 1.1.1.1 2>/dev/null | tail -n 2 || echo "  (network unreachable)"

if [ -n "$PKG" ] && command -v dumpsys >/dev/null 2>&1; then
    echo ""
    echo "--- 5. Frame-Time Percentiles ($PKG via dumpsys gfxinfo) ---"
    dumpsys gfxinfo "$PKG" 2>/dev/null | grep -E 'Total frames rendered|Janky frames|50th percentile|90th percentile|95th percentile|99th percentile'
fi

echo ""
echo "--- 6. Thermal Snapshot ---"
for z in /sys/class/thermal/thermal_zone*; do
    [ -d "$z" ] || continue
    t=$(cat "$z/type" 2>/dev/null)
    case "$t" in
        *cpu*|*gpu*|*soc*|*battery*|*skin*)
            printf "  %-24s : %s mC\n" "$t" "$(cat "$z/temp" 2>/dev/null)"
            ;;
    esac
done
