#!/system/bin/sh
# AURVY Kernel On-Device Diagnostic & Transparent Property Audit Script
# Run on Android via: adb shell su -c "sh /data/local/tmp/aurvy_diag.sh"
#
# Read-only audit: never modifies Verified Boot, bootloader state, thermal
# sensors, or hardware safety settings.

sep() {
    echo ""
    echo "============================================================"
    echo "  $1"
    echo "============================================================"
}

read_val() {
    if [ -r "$1" ]; then
        cat "$1" 2>/dev/null | tr '\n' ' ' | sed 's/[[:space:]]*$//'
    else
        echo "<unavailable>"
    fi
}

sep "1. AURVY KERNEL IDENTITY"
echo "uname -r       : $(uname -r)"
echo "uname -v       : $(uname -v)"
if [ -d /sys/kernel/aurvy ]; then
    for f in name release variant profile kmi_generation features; do
        printf "%-15s: %s\n" "$f" "$(read_val /sys/kernel/aurvy/$f)"
    done
else
    echo "aurvy_info     : /sys/kernel/aurvy not present"
fi

sep "2. ANDROID DEVICE IDENTITY (Cosmetic vs Security-Sensitive)"
if command -v getprop >/dev/null 2>&1; then
    echo "--- Cosmetic Build & Hardware Identification ---"
    for p in \
        ro.product.manufacturer \
        ro.product.brand \
        ro.product.model \
        ro.product.device \
        ro.product.board \
        ro.hardware \
        ro.board.platform \
        ro.build.version.release \
        ro.build.version.sdk \
        ro.build.version.security_patch \
        ro.build.type \
        ro.build.tags \
        ro.build.fingerprint \
        ro.vendor.build.fingerprint \
        ro.vendor.build.security_patch; do
        printf "  %-34s = %s\n" "$p" "$(getprop "$p")"
    done
    echo "--- Security-Sensitive / Verified Boot State (Unmodified Truth) ---"
    for p in \
        ro.boot.verifiedbootstate \
        ro.boot.vbmeta.device_state \
        ro.boot.vbmeta.avb_version \
        ro.boot.vbmeta.hash_alg \
        ro.boot.vbmeta.digest \
        ro.boot.flash.locked \
        ro.secure \
        ro.debuggable \
        ro.adb.secure; do
        printf "  %-34s = %s\n" "$p" "$(getprop "$p")"
    done
else
    echo "getprop not found (not running on Android userspace)"
fi

sep "3. CPU TOPOLOGY, EAS, BORE 5.1.0 & TOUCH RESPONSE ENGINE"
echo "sched_bore            : $(read_val /proc/sys/kernel/sched_bore)"
echo "sched_cass            : $(read_val /proc/sys/kernel/sched_cass)"
echo "cpuidle governor      : $(read_val /sys/devices/system/cpu/cpuidle/current_governor)"
echo "wq power_efficient    : $(read_val /sys/module/workqueue/parameters/power_efficient)"
echo "--- CPU Capacities & Policies ---"
for p in /sys/devices/system/cpu/cpufreq/policy*; do
    [ -d "$p" ] || continue
    cname=$(basename "$p")
    first_cpu=$(echo "$cname" | sed 's/policy//')
    cap=$(read_val "/sys/devices/system/cpu/cpu${first_cpu}/cpu_capacity")
    echo "  $cname: cpus=$(read_val "$p/related_cpus") gov=$(read_val "$p/scaling_governor") min=$(read_val "$p/cpuinfo_min_freq") max=$(read_val "$p/cpuinfo_max_freq") cap=$cap"
done
if [ -d /sys/module/aurvy_touch_boost/parameters ]; then
    echo "--- AURVY Touch Response Engine ---"
    for p in enabled duration_ms min_freq_pct cooldown_ms boost_big_cluster \
             smart_big_cluster big_move_px big_rapid_ms \
             little_only_boost_count big_boost_count thermal_aware thermal_zone last_temp_mc effective_little_pct \
             effective_big_pct thermal_throttled_count active_policies boost_count; do
        printf "  %-24s: %s\n" "$p" "$(read_val /sys/module/aurvy_touch_boost/parameters/$p)"
    done
fi

if [ -r /sys/kernel/aurvy/cass_stats ]; then
    echo "--- CASS Wakeup Placement (rvh_* = placed by MediaTek hooks) ---"
    sed 's/^/  /' /sys/kernel/aurvy/cass_stats
fi

sep "4. GPU (ARM MALI / DEVFREQ)"
lsmod 2>/dev/null | grep -iE 'mali|ged|gpufreq|gpu_qos|gpueb' || echo "  (no Mali/MTK GPU modules in lsmod)"
for d in /sys/class/devfreq/*; do
    [ -d "$d" ] || continue
    echo "  devfreq $(basename "$d"): gov=$(read_val "$d/governor") cur=$(read_val "$d/cur_freq") min=$(read_val "$d/min_freq") max=$(read_val "$d/max_freq")"
done
if [ -d /sys/module/governor_simpleondemand/parameters ]; then
    P=/sys/module/governor_simpleondemand/parameters
    echo "  simple_ondemand: upthreshold=$(read_val $P/upthreshold) downdifferential=$(read_val $P/downdifferential) override_driver_data=$(read_val $P/override_driver_data)"
fi
if [ -d /sys/module/aurvy_devfreq_boost/parameters ]; then
    echo "--- AURVY Devfreq Touch Boost ---"
    for p in enabled attached_gpu attached_ddr boost_ddr duration_ms cooldown_ms \
             gpu_min_freq_pct ddr_min_freq_pct boost_count last_gpu_khz; do
        printf "  %-24s: %s\n" "$p" "$(read_val /sys/module/aurvy_devfreq_boost/parameters/$p)"
    done
    [ "$(read_val /sys/module/aurvy_devfreq_boost/parameters/attached_gpu)" = "0" ] &&
        echo "  note: GPU not attached; MediaTek's GED driver sets its speed, not devfreq"
fi

sep "5. THERMAL TELEMETRY (Accurate Hardware Sensors)"
for z in /sys/class/thermal/thermal_zone*; do
    [ -d "$z" ] || continue
    t=$(read_val "$z/type")
    v=$(read_val "$z/temp")
    case "$t" in
        *cpu*|*gpu*|*soc*|*ap*|*battery*|*skin*|*quiet*|*pmic*|*mtk*)
            printf "  %-26s : %s mC\n" "$t" "$v"
            ;;
    esac
done

if [ -r /sys/kernel/aurvy/thermal_stats ]; then
    echo "--- AURVY Peak Thermal Monitor (since boot or last reset) ---"
    sed 's/^/  /' /sys/kernel/aurvy/thermal_stats
fi

sep "6. CHARGING CONTROL & BATTERY TELEMETRY"
if [ -r /sys/kernel/aurvy_charge/status ]; then
    cat /sys/kernel/aurvy_charge/status
else
    echo "  /sys/kernel/aurvy_charge/status not available"
fi
echo "--- Registered power_supply nodes ---"
ls /sys/class/power_supply/ 2>/dev/null | tr '\n' ' '; echo ""

sep "7. SMART MEMORY ENGINE (ZRAM, VM & PSI)"
echo "vm.swappiness         : $(read_val /proc/sys/vm/swappiness)"
echo "vm.page-cluster       : $(read_val /proc/sys/vm/page-cluster)"
echo "vm.vfs_cache_pressure : $(read_val /proc/sys/vm/vfs_cache_pressure)"
echo "vm.dirty_ratio        : $(read_val /proc/sys/vm/dirty_ratio)"
echo "vm.dirty_bg_ratio     : $(read_val /proc/sys/vm/dirty_background_ratio)"
echo "vm.watermark_boost    : $(read_val /proc/sys/vm/watermark_boost_factor)"
echo "vm.compaction_proact  : $(read_val /proc/sys/vm/compaction_proactiveness)"
if [ -d /sys/block/zram0 ]; then
    echo "zram0 comp_algorithm  : $(read_val /sys/block/zram0/comp_algorithm)"
    echo "zram0 disksize        : $(read_val /sys/block/zram0/disksize)"
    echo "zram0 mm_stat         : $(read_val /sys/block/zram0/mm_stat)"
fi
echo "PSI memory            : $(read_val /proc/pressure/memory)"
echo "PSI cpu               : $(read_val /proc/pressure/cpu)"
echo "PSI io                : $(read_val /proc/pressure/io)"
if [ -d /sys/module/damon_reclaim/parameters ]; then
    echo "--- DAMON_RECLAIM Proactive Reclaim ---"
    for p in enabled wmarks_high wmarks_mid wmarks_low quota_ms quota_sz nr_reclaimed_regions bytes_reclaimed_regions; do
        printf "  %-24s: %s\n" "$p" "$(read_val /sys/module/damon_reclaim/parameters/$p)"
    done
fi

sep "8. NETWORK ENGINE & STORAGE ENGINE"
echo "tcp_congestion_control: $(read_val /proc/sys/net/ipv4/tcp_congestion_control)"
echo "default_qdisc         : $(read_val /proc/sys/net/core/default_qdisc)"
echo "tcp_fastopen          : $(read_val /proc/sys/net/ipv4/tcp_fastopen)"
echo "tcp_mtu_probing       : $(read_val /proc/sys/net/ipv4/tcp_mtu_probing)"
echo "tcp_no_metrics_save   : $(read_val /proc/sys/net/ipv4/tcp_no_metrics_save)"
echo "tcp_slow_start_idle   : $(read_val /proc/sys/net/ipv4/tcp_slow_start_after_idle)"
echo "tcp_fin_timeout       : $(read_val /proc/sys/net/ipv4/tcp_fin_timeout)"
echo "tcp_max_syn_backlog   : $(read_val /proc/sys/net/ipv4/tcp_max_syn_backlog)"
echo "netdev_max_backlog    : $(read_val /proc/sys/net/core/netdev_max_backlog)"
echo "somaxconn             : $(read_val /proc/sys/net/core/somaxconn)"
for d in /sys/block/sda /sys/block/mmcblk0; do
    [ -d "$d" ] && echo "$(basename "$d"): sched=$(read_val "$d/queue/scheduler") | wbt_lat_usec=$(read_val "$d/queue/wbt_lat_usec") | ra_kb=$(read_val "$d/queue/read_ahead_kb")"
done
echo "extra filesystems     : $(grep -E 'btrfs|ntfs3|squashfs|f2fs|erofs' /proc/filesystems 2>/dev/null | awk '{print $NF}' | tr '\n' ' ')"

sep "9. POWER & DEEP SLEEP (RCU_LAZY & SUSPEND)"
echo "rcu_lazy_enable       : $(read_val /sys/module/rcutree/parameters/rcu_lazy_enable)"
echo "jiffies_till_flush    : $(read_val /sys/module/rcutree/parameters/jiffies_till_flush)"
if [ -d /sys/power/suspend_stats ]; then
    echo "suspend success/fail  : $(read_val /sys/power/suspend_stats/success) / $(read_val /sys/power/suspend_stats/fail)"
fi
if [ -r /sys/kernel/aurvy/sleep_report ]; then
    echo "--- AURVY Standby Sleep Report ---"
    cat /sys/kernel/aurvy/sleep_report 2>/dev/null
fi
if [ -d /sys/kernel/aurvy_wakelock ]; then
    echo "--- AURVY Wakelock Auditor & Safe Blocker ---"
    cat /sys/kernel/aurvy_wakelock/stats 2>/dev/null
    echo "blocklist             : $(read_val /sys/kernel/aurvy_wakelock/blocklist)"
    echo "--- Top Wakeup Sources ---"
    head -n 9 /sys/kernel/aurvy_wakelock/top 2>/dev/null
fi

sep "10. KMI & VENDOR MODULE HEALTH"
KMI_ERRS=$(dmesg 2>/dev/null | grep -iE 'disagrees about version|Unknown symbol' | head -n 10)
if [ -z "$KMI_ERRS" ]; then
    echo "KMI dmesg errors      : NONE (0 symbol/CRC mismatches)"
else
    echo "$KMI_ERRS"
fi
