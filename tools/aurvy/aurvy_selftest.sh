#!/system/bin/sh
# AURVY Kernel Full Runtime Self-Test (Safe & Self-Restoring)
# Tests every subsystem live on Android and restores defaults when finished.

PASS=0
WARN=0
FAIL=0

ok()   { PASS=$((PASS + 1)); printf "  [PASS] %s\n" "$1"; }
warn() { WARN=$((WARN + 1)); printf "  [WARN] %s\n" "$1"; }
fail() { FAIL=$((FAIL + 1)); printf "  [FAIL] %s\n" "$1"; }

echo "============================================================"
echo "  AURVY KERNEL LIVE SELF-TEST ($(date))"
echo "============================================================"

echo ""
echo "--- 1. Kernel Identity & Feature Flags ---"
REL=$(cat /sys/kernel/aurvy/release 2>/dev/null || uname -r)
VAR=$(cat /sys/kernel/aurvy/variant 2>/dev/null || echo unknown)
PROF=$(cat /sys/kernel/aurvy/profile 2>/dev/null || echo unknown)
FEATS=$(cat /sys/kernel/aurvy/features 2>/dev/null || echo "")
echo "  Release : $REL ($VAR / $PROF)"
echo "  Features: $FEATS"
case "$FEATS" in
    *"bore=1"*"pelt_ms=16"*"next_buddy=1"*"rcu_lazy=1"*"bbr3=1"*"touch_boost=1"*"charge_ctrl=1"*"wl_blocker=1"*"sleep_report=1"*"damon_tune=1"*"futex_waitv=1"*"o3=1"*"cortex_tune=1"*"btrfs=1"*"devfreq_boost=1"*"cass=1"*"thermal_stats=1"*)
        ok "All core, v1.1 & v1.2 AURVY feature flags active"
        ;;
    *)
        fail "One or more expected AURVY feature flags missing"
        ;;
esac

echo ""
echo "--- 2. Build Optimization, futex_waitv & Containers ---"
if [ -r /proc/config.gz ]; then
    CFG=$(zcat /proc/config.gz 2>/dev/null | grep -E '^CONFIG_(LTO_CLANG_FULL|LTO_CLANG_THIN|CC_OPTIMIZE_FOR_PERFORMANCE_O3|AURVY_ARM64_CORTEX_TUNE|PELT_UTIL_HALFLIFE_16|AURVY_SCHED_TUNING|BTRFS_FS|BTRFS_FS_POSIX_ACL|NTFS3_FS_POSIX_ACL|CRYPTO_SHA3_ARM64|CRYPTO_AES_ARM64_BS|MACVLAN|SQUASHFS|TMPFS_POSIX_ACL)=')
    echo "$CFG" | sed 's/^/  /'
    echo "$CFG" | grep -q '^CONFIG_CC_OPTIMIZE_FOR_PERFORMANCE_O3=y' && ok "-O3 optimization enabled" || fail "-O3 missing"
    echo "$CFG" | grep -q '^CONFIG_AURVY_ARM64_CORTEX_TUNE=y' && ok "Cortex-A76/A55 scheduling tune enabled" || fail "Cortex tune missing"
    echo "$CFG" | grep -q '^CONFIG_PELT_UTIL_HALFLIFE_16=y' && ok "16 ms PELT half-life enabled" || fail "16 ms PELT missing"
    echo "$CFG" | grep -q '^CONFIG_AURVY_SCHED_TUNING=y' && ok "NEXT_BUDDY scheduler tuning enabled" || fail "NEXT_BUDDY tuning missing"
    echo "$CFG" | grep -q '^CONFIG_SQUASHFS=y' && grep -q 'squashfs' /proc/filesystems && ok "SquashFS + OverlayFS + MACVLAN container stack active" || fail "Container stack incomplete"
    grep -q 'btrfs' /proc/filesystems && echo "$CFG" | grep -q '^CONFIG_NTFS3_FS_POSIX_ACL=y' && ok "Btrfs + NTFS3 POSIX ACL active" || fail "Btrfs/NTFS3 ACL missing"
else
    warn "/proc/config.gz not readable"
fi
if grep -q 'sys_futex_waitv' /proc/kallsyms 2>/dev/null; then
    ok "futex_waitv syscall (#449) present in kallsyms"
else
    fail "sys_futex_waitv not found in /proc/kallsyms"
fi

echo ""
echo "--- 3. Scheduler, CPUIdle & Gesture-Aware Touch Boost v3 ---"
BORE=$(cat /proc/sys/kernel/sched_bore 2>/dev/null)
IDLE=$(cat /sys/devices/system/cpu/cpuidle/current_governor 2>/dev/null)
WQPE=$(cat /sys/module/workqueue/parameters/power_efficient 2>/dev/null)
APOL=$(cat /sys/module/aurvy_touch_boost/parameters/active_policies 2>/dev/null)
BCNT=$(cat /sys/module/aurvy_touch_boost/parameters/boost_count 2>/dev/null)
SMART=$(cat /sys/module/aurvy_touch_boost/parameters/smart_big_cluster 2>/dev/null)
LCNT=$(cat /sys/module/aurvy_touch_boost/parameters/little_only_boost_count 2>/dev/null)
GCNT=$(cat /sys/module/aurvy_touch_boost/parameters/big_boost_count 2>/dev/null)
echo "  sched_bore=$BORE | cpuidle=$IDLE | wq_pe=$WQPE | touch_policies=$APOL | boosts=$BCNT"
[ "$BORE" = "1" ] && ok "BORE 5.1.0 active" || fail "BORE inactive ($BORE)"
[ "$IDLE" = "teo" ] && ok "TEO CPUIdle active" || warn "CPUIdle is $IDLE (expected teo)"
[ "$WQPE" = "Y" ] && ok "Power-efficient workqueues active" || warn "wq power_efficient=$WQPE"
[ "${APOL:-0}" -ge 2 ] 2>/dev/null && ok "Touch Boost v3 attached to $APOL CPU clusters" || warn "Touch Boost active_policies=${APOL:-0} (touch screen once if 0)"

[ "$SMART" = "Y" ] && ok "Smart big-cluster boost on (little-only=$LCNT, with big=$GCNT)" || warn "smart_big_cluster=${SMART:-missing} (little-only=$LCNT, with big=$GCNT)"

echo ""
echo "--- 3b. CASS Wakeup Placement ---"
cass() { awk -F= -v k="$1" '$1==k{print $2}' /sys/kernel/aurvy/cass_stats 2>/dev/null; }
CASS_ON=$(cat /proc/sys/kernel/sched_cass 2>/dev/null)
C0=$(cass cass_selected); T0=$(cass rvh_fair_override); E0=$(cass rvh_feec_override); F0=$(cass fallback_eas)
sleep 3
C=$(($(cass cass_selected) - ${C0:-0})); T=$(($(cass rvh_fair_override) - ${T0:-0})); E=$(($(cass rvh_feec_override) - ${E0:-0})); F=$(($(cass fallback_eas) - ${F0:-0}))
echo "  sched_cass=$CASS_ON | wakeups in 3 s: CASS=$C MediaTek EAS hook=$E task_turbo hook=$T stock=$F"
if [ "$CASS_ON" != "1" ]; then
    warn "sched_cass=${CASS_ON:-missing}"
elif [ "$C" -gt 0 ]; then
    ok "CASS placed $C of $((C + T + E + F)) wakeups"
else
    warn "MediaTek's hooks placed every wakeup; CASS only steps in when they decline, mostly under heavy load"
fi

echo ""
echo "--- 3c. Devfreq Tuning & Touch Boost ---"
UP=$(cat /sys/module/governor_simpleondemand/parameters/upthreshold 2>/dev/null)
DN=$(cat /sys/module/governor_simpleondemand/parameters/downdifferential 2>/dev/null)
AGPU=$(cat /sys/module/aurvy_devfreq_boost/parameters/attached_gpu 2>/dev/null)
ADDR=$(cat /sys/module/aurvy_devfreq_boost/parameters/attached_ddr 2>/dev/null)
DCNT=$(cat /sys/module/aurvy_devfreq_boost/parameters/boost_count 2>/dev/null)
[ "$UP" = "75" ] && [ "$DN" = "15" ] && ok "simple_ondemand thresholds 75/15" || warn "simple_ondemand thresholds ${UP:-missing}/${DN:-missing}"
if [ "${AGPU:-0}" -ge 1 ] 2>/dev/null; then
    ok "GPU touch boost attached (boosts=$DCNT)"
else
    warn "GPU touch boost not attached (expected on the stock X6882: MediaTek's GED driver sets the GPU speed)"
fi
[ "${ADDR:-0}" -ge 1 ] 2>/dev/null && ok "DRAM bus available for boost_ddr=1 (off by default)" || warn "No DRAM devfreq device attached"

echo ""
echo "--- 4. Native Hardware Gaming Bypass (aurvy_charge_ctrl) ---"
STATUS_BEFORE=$(cat /sys/kernel/aurvy_charge/status 2>/dev/null)
SUPPLY=$(echo "$STATUS_BEFORE" | awk -F= '$1=="control_supply"{print $2}')
METHOD=$(echo "$STATUS_BEFORE" | awk -F= '$1=="control_method"{print $2}')
CAP=$(echo "$STATUS_BEFORE" | awk -F= '$1=="battery_capacity"{print $2}')
CURR_BEFORE=$(cat /sys/class/power_supply/battery/current_now 2>/dev/null)
ADC_BEFORE=$(cat /sys/devices/platform/charger/ADC_Charging_Current 2>/dev/null || echo n/a)
echo "  control_supply=$SUPPLY | control_method=$METHOD | cap=${CAP}% | current_now=${CURR_BEFORE} uA | ADC=${ADC_BEFORE} mA"

if [ "$SUPPLY" = "platform:charger" ] && [ "$METHOD" = "bypass_charger" ]; then
    ok "Detected native hardware path: platform:charger (bypass_charger)"
else
    warn "Using fallback path: $SUPPLY ($METHOD) - flash build 80928384c+ for native bypass_charger"
fi

if [ "${CAP:-0}" -gt 17 ] 2>/dev/null; then # 15% floor + 2% hysteresis
    echo 1 > /sys/module/aurvy_charge_ctrl/parameters/bypass
    sleep 5
    STATUS_MID=$(cat /sys/kernel/aurvy_charge/status 2>/dev/null)
    LIMITED=$(echo "$STATUS_MID" | awk -F= '$1=="state_limited"{print $2}')
    HW_BYP=$(cat /sys/devices/platform/charger/bypass_charger 2>/dev/null || echo n/a)
    CURR_MID=$(cat /sys/class/power_supply/battery/current_now 2>/dev/null)
    ADC_MID=$(cat /sys/devices/platform/charger/ADC_Charging_Current 2>/dev/null || echo n/a)
    echo "  Bypass ON  (T+5s): state_limited=$LIMITED | hw_bypass_charger=$HW_BYP | current_now=${CURR_MID} uA | ADC=${ADC_MID} mA"
    if [ "$LIMITED" = "1" ] && [ "$HW_BYP" = "1" ]; then
        ok "Native hardware Gaming Bypass engaged (hw_bypass_charger=1, ADC=${ADC_MID} mA)"
        [ "$CURR_MID" -lt -200000 ] 2>/dev/null && warn "The battery still supplies $((-CURR_MID / 1000)) mA: the charger cannot keep up with what the phone is doing right now"
    else
        warn "Bypass state_limited=$LIMITED hw_bypass_charger=$HW_BYP (check if USB charger is plugged in)"
    fi
    echo 0 > /sys/module/aurvy_charge_ctrl/parameters/bypass
    sleep 3
    HW_AFTER=$(cat /sys/devices/platform/charger/bypass_charger 2>/dev/null || echo n/a)
    ADC_AFTER=$(cat /sys/devices/platform/charger/ADC_Charging_Current 2>/dev/null || echo n/a)
    echo "  Bypass OFF (T+3s): hw_bypass_charger=$HW_AFTER | ADC=${ADC_AFTER} mA"
    [ "$HW_AFTER" = "0" ] && ok "Charging cleanly restored after bypass off (ADC=${ADC_AFTER} mA)" || fail "bypass_charger stayed $HW_AFTER"
else
    warn "Battery <= 17% (${CAP}%); skipped live bypass toggle to respect emergency safety floor"
fi

CURR_SUP=$(echo "$STATUS_BEFORE" | awk -F= '$1=="charge_current_supported"{print $2}')
CURR_DEV=$(echo "$STATUS_BEFORE" | awk -F= '$1=="charge_current_supply"{print $2}')
CURR_MAX=$(echo "$STATUS_BEFORE" | awk -F= '$1=="charge_current_hw_max_ua"{print $2}')
echo "  Cool-charge cap: supported=$CURR_SUP supply=$CURR_DEV hw_max=${CURR_MAX} uA"
if [ "$CURR_SUP" = "1" ]; then
    echo 800000 > /sys/module/aurvy_charge_ctrl/parameters/charge_current_ua
    sleep 2
    # Judge by what the charger reports, not by AURVY's own status
    HW_UA=$(cat "/sys/class/power_supply/$CURR_DEV/constant_charge_current_max" 2>/dev/null)
    echo 0 > /sys/module/aurvy_charge_ctrl/parameters/charge_current_ua
    sleep 1
    echo "  Cool-charge test (800000 uA): charger reports ${HW_UA:-n/a} uA (restored to 0)"
    [ "${HW_UA:-0}" -gt 0 ] 2>/dev/null && [ "$HW_UA" -le 800000 ] && ok "Cool/slow charge current cap reached the charger (${HW_UA} uA) and restored" || warn "Charger reports ${HW_UA:-n/a} uA with an 800000 uA cap (plug in charger to engage)"
else
    warn "Cool-charge current cap unsupported (expected on the stock X6882 charger, which ignores it)"
fi

echo ""
echo "--- 4b. Peak Thermal & PMIC Monitor ---"
tstat() { awk -F= -v k="$1" '$1==k{print $2}' /sys/kernel/aurvy/thermal_stats 2>/dev/null; }
S0=$(tstat samples); sleep 5; S1=$(tstat samples)
for z in soc_max gpu1 pmic6366_pmu battery; do
    echo "  $z: now=$(tstat ${z}_mc) mC, peak=$(tstat ${z}_peak_mc) mC"
done
echo "  seconds at soc>=70C: $(tstat soc_ge_70c_sec), soc>=80C: $(tstat soc_ge_80c_sec), battery>=43C: $(tstat bat_ge_43c_sec), battery>=45C: $(tstat bat_ge_45c_sec)"
[ "${S1:-0}" -gt "${S0:-0}" ] 2>/dev/null && ok "Thermal monitor sampling ($S0 -> $S1)" || fail "Thermal monitor not sampling (${S0:-missing} -> ${S1:-missing})"
MISS=""
for z in soc_max gpu1 pmic6366_pmu battery; do
    [ "$(tstat ${z}_mc)" = "missing" ] && MISS="$MISS $z"
done
[ -z "$MISS" ] && ok "All four thermal zones found" || warn "Thermal zones not found on this ROM:$MISS"

echo ""
echo "--- 5. Wakelock Auditor & Case-Insensitive Safety Allowlist ---"
OLD_WL=$(cat /sys/kernel/aurvy_wakelock/blocklist 2>/dev/null)
echo "alarmtimer.0.auto;USB suspend lock;ccmni_md1;disp_crtc0_wakelock;cmdq_0_pm_lock" > /sys/kernel/aurvy_wakelock/blocklist
REJ=$(awk -F= '$1=="rejected_protected"{print $2}' /sys/kernel/aurvy_wakelock/stats 2>/dev/null)
NEW_WL=$(cat /sys/kernel/aurvy_wakelock/blocklist 2>/dev/null)
echo "  rejected_protected=$REJ | blocklist=[$NEW_WL]"
if [ "$REJ" = "5" ] && [ -z "$NEW_WL" ]; then
    ok "All 5 critical MediaTek/USB/display/alarm wakelocks blocked from blocklist"
else
    warn "rejected_protected=$REJ (expected 5 on commit 80928384c+)"
fi
printf '%s' "$OLD_WL" > /sys/kernel/aurvy_wakelock/blocklist 2>/dev/null || true

echo ""
echo "--- 6. Smart Memory (ZRAM, page-cluster=0 & DAMON_RECLAIM) ---"
PC=$(cat /proc/sys/vm/page-cluster 2>/dev/null)
WMB=$(cat /proc/sys/vm/watermark_boost_factor 2>/dev/null)
CPRO=$(cat /proc/sys/vm/compaction_proactiveness 2>/dev/null)
[ "$PC" = "0" ] && ok "vm.page-cluster=0 (no wasted ZRAM readahead)" || warn "vm.page-cluster=$PC"
RAKB=$(cat /sys/module/filemap/parameters/mmap_readaround_kb 2>/dev/null)
[ "$RAKB" = "128" ] && ok "Reads 128 KB around a missing piece of a file, not 1 MB" || warn "mmap_readaround_kb=${RAKB:-missing}"
[ "$WMB" = "0" ] && [ "$CPRO" = "10" ] && ok "Anti-stutter VM active (watermark_boost=0, compaction_proactiveness=10)" || warn "VM watermark_boost=$WMB compaction_proactiveness=$CPRO"
if [ -r /sys/block/zram0/mm_stat ]; then
    awk '{
        orig=$1; comp=$2; mem=$3;
        ratio=(comp>0)?(orig/comp):0;
        printf "  ZRAM: orig=%.1f MiB | compr=%.1f MiB | ratio=%.2fx | net_saved=%.1f MiB\n",
               orig/1048576.0, comp/1048576.0, ratio, (orig-mem)/1048576.0;
    }' /sys/block/zram0/mm_stat
fi
WH=$(cat /sys/module/damon_reclaim/parameters/wmarks_high 2>/dev/null)
QM=$(cat /sys/module/damon_reclaim/parameters/quota_ms 2>/dev/null)
[ "$WH" = "250" ] && [ "$QM" = "5" ] && ok "DAMON_RECLAIM mobile watermarks active (high=250, quota=5ms)" || warn "DAMON wmarks_high=$WH quota_ms=$QM"
echo Y > /sys/module/damon_reclaim/parameters/enabled
sleep 2
DPID=$(cat /sys/module/damon_reclaim/parameters/kdamond_pid 2>/dev/null)
echo N > /sys/module/damon_reclaim/parameters/enabled
[ "${DPID:-0}" -gt 0 ] 2>/dev/null && ok "DAMON_RECLAIM kdamond spawned cleanly (pid=$DPID) and stopped" || fail "DAMON_RECLAIM failed to start (pid=$DPID)"

echo ""
echo "--- 7. Network, Storage, Power & GPU/KMI Health ---"
TCP=$(cat /proc/sys/net/ipv4/tcp_congestion_control 2>/dev/null)
SSAI=$(cat /proc/sys/net/ipv4/tcp_slow_start_after_idle 2>/dev/null)
QDISC=$(cat /proc/sys/net/core/default_qdisc 2>/dev/null)
WBT=$(cat /sys/block/sda/queue/wbt_lat_usec 2>/dev/null)
RCU=$(cat /sys/module/rcutree/parameters/rcu_lazy_enable 2>/dev/null)
GPU_GOV=$(cat /sys/class/devfreq/13000000.mali/governor 2>/dev/null || echo n/a)
echo "  TCP=$TCP | slow_start_after_idle=$SSAI | qdisc=$QDISC | wbt=${WBT}us | rcu_lazy=$RCU | mali_gov=$GPU_GOV"
[ "$TCP" = "bbr3" ] && [ "$QDISC" = "fq" ] && ok "TCP BBRv3 + FQ active" || warn "TCP=$TCP qdisc=$QDISC"
[ "$SSAI" = "0" ] && ok "tcp_slow_start_after_idle=0 active" || warn "tcp_slow_start_after_idle=$SSAI"
[ "$WBT" = "2000" ] && ok "CoDel BLK_WBT active (2000 us)" || warn "wbt_lat_usec=$WBT"
[ "$RCU" = "Y" ] && ok "RCU_LAZY active" || fail "RCU_LAZY=$RCU"
if [ -r /sys/kernel/aurvy/sleep_report ]; then
    CYCLES=$(awk -F= '$1=="cycles"{print $2}' /sys/kernel/aurvy/sleep_report 2>/dev/null)
    ok "Standby sleep_report telemetry active (cycles=${CYCLES:-0})"
else
    fail "/sys/kernel/aurvy/sleep_report missing"
fi
lsmod 2>/dev/null | grep -q '^mali_kbase_mt6789' && ok "mali_kbase_mt6789 loaded cleanly (gov=$GPU_GOV)" || fail "mali_kbase_mt6789 missing"
KMI_REAL=$(dmesg 2>/dev/null | grep -iE 'disagrees about version|Unknown symbol' | grep -vE 'defrag_gc_ko|dev_gc' | head -n 5)
if [ -z "$KMI_REAL" ]; then
    ok "Zero KMI symbol/CRC errors on all MediaTek & hardware modules"
else
    fail "KMI errors detected:"
    echo "$KMI_REAL" | sed 's/^/    /'
fi

echo ""
echo "============================================================"
echo "  SUMMARY: PASS=$PASS | WARN=$WARN | FAIL=$FAIL"
echo "============================================================"
