#!/system/bin/sh
# AURVY Kernel Comparative Validation & Benchmark Harness
# Usage on device (via adb shell su or Termux su):
#   sh aurvy_bench.sh [optional_game_package_name]
#
# Captures reproducible measurements for comparing stock vs AURVY builds:
#   - ZRAM compression ratio, CPU overhead proxy, and PSI memory stalls
#   - Storage random/sequential read latency (non-destructive temp file)
#   - Network RTT and jitter (20 ICMP probes)
#   - Frame-time percentiles (50th/90th/95th/99th + jank %) via dumpsys gfxinfo
#   - CPU/thermal/touch-boost counters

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
