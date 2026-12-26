#!/system/bin/sh
# AURVY Kernel Control boot persistence script (runs on late_start service)

CONF="/data/adb/aurvy/config.env"

# Wait up to 60s for Android boot completion so vendor modules finish loading
i=0
while [ "$(getprop sys.boot_completed)" != "1" ] && [ "$i" -lt 60 ]; do
    sleep 1
    i=$((i + 1))
done
sleep 2

[ -r "$CONF" ] || exit 0

write_node() {
    node="$1"
    val="$2"
    [ -n "$val" ] && [ -w "$node" ] && printf '%s' "$val" > "$node" 2>/dev/null
}

# Parse key=value lines strictly without executing arbitrary shell code
while IFS='=' read -r key val; do
    case "$key" in
        ''|\#*) continue ;;
    esac
    case "$key" in
        charge_stop_pct)       write_node /sys/module/aurvy_charge_ctrl/parameters/stop_pct "$val" ;;
        charge_resume_pct)     write_node /sys/module/aurvy_charge_ctrl/parameters/resume_pct "$val" ;;
        charge_max_temp)       write_node /sys/module/aurvy_charge_ctrl/parameters/max_temp_decideg "$val" ;;
        charge_bypass_min)     write_node /sys/module/aurvy_charge_ctrl/parameters/bypass_min_pct "$val" ;;
        charge_enabled)        write_node /sys/module/aurvy_charge_ctrl/parameters/enabled "$val" ;;
        charge_bypass)         write_node /sys/module/aurvy_charge_ctrl/parameters/bypass "$val" ;;
        touch_enabled)         write_node /sys/module/aurvy_touch_boost/parameters/enabled "$val" ;;
        touch_thermal_aware)   write_node /sys/module/aurvy_touch_boost/parameters/thermal_aware "$val" ;;
        touch_big_cluster)     write_node /sys/module/aurvy_touch_boost/parameters/boost_big_cluster "$val" ;;
        touch_min_freq_pct)    write_node /sys/module/aurvy_touch_boost/parameters/min_freq_pct "$val" ;;
        touch_duration_ms)     write_node /sys/module/aurvy_touch_boost/parameters/duration_ms "$val" ;;
        touch_cooldown_ms)     write_node /sys/module/aurvy_touch_boost/parameters/cooldown_ms "$val" ;;
        vm_swappiness)         write_node /proc/sys/vm/swappiness "$val" ;;
        damon_enabled)         write_node /sys/module/damon_reclaim/parameters/enabled "$val" ;;
        tcp_cong)              write_node /proc/sys/net/ipv4/tcp_congestion_control "$val" ;;
        io_sched)
            for blk in /sys/block/sda /sys/block/mmcblk0; do
                write_node "$blk/queue/scheduler" "$val"
            done
            ;;
        sched_bore)            write_node /proc/sys/kernel/sched_bore "$val" ;;
        rcu_lazy)              write_node /sys/module/rcutree/parameters/rcu_lazy_enable "$val" ;;
        wq_pe)                 write_node /sys/module/workqueue/parameters/power_efficient "$val" ;;
        wl_blocklist)          write_node /sys/kernel/aurvy_wakelock/blocklist "$val" ;;
        wl_enabled)            write_node /sys/kernel/aurvy_wakelock/enabled "$val" ;;
    esac
done < "$CONF"
