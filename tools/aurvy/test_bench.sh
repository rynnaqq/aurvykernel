#!/bin/sh
# Checks the numbers "aurvy_bench.sh show" prints for a made-up recording: 48 FPS
# with the feature off, 58 FPS with it on, and a heat limit in the last two rounds.
cd "$(dirname "$0")" || exit 1
dir=$(mktemp -d) || exit 1
trap 'rm -rf "$dir"' EXIT
rec=$dir/rec

awk 'BEGIN {
    print "H gpu 19 2200000 8 GPU minimum 663 MHz"
    for (w = 1; w <= 16; w++) {
        round = int((w - 1) / 2); on = round % 4 == 1 || round % 4 == 2; hot = round >= 6
        printf "S %d %d 60000 39000 1700000 %d 612000 %d %d %s -1000000 4000000 Discharging\n",
            w, hot ? 82000 : 70000, hot ? 1300000 : 2200000, on ? 19 : 31, hot ? 18 : 0, hot ? "THERMAL_AP" : "-"
        print "W", w, round, on, w * 5, w * 5 + 5
        # The same layer twice (two refresh rates), and a smaller one that is not the game.
        print "F", w, "10234:SurfaceView[com.example.game/x.Main](BLAST) 100 16:100"
        if (on) print "F", w, "10234:SurfaceView[com.example.game/x.Main](BLAST) 190 16:187 33:3"
        else print "F", w, "10234:SurfaceView[com.example.game/x.Main](BLAST) 140 16:128 50:12"
        print "F", w, "10150:StatusBar 5 100:5"
    }
}' > "$rec"

out=$(sh ./aurvy_bench.sh show "$rec")
while read -r want; do
    echo "$out" | tr -s ' ' | sed 's/^ //' | grep -qxF -- "$want" || {
        echo "not ok - aurvy_bench_game_summary: missing \"$want\""
        echo "$out"
        exit 1
    }
done <<'WANT'
GPU minimum 663 MHz, 8 minutes
Game: com.example.game, 4240 frames
Average FPS 48.0 58.0 ON better in every round
1% low FPS 20.0 30.3 ON better in every round
Dropped frames 5.0% 1.0%
Freezes over 0.1 s 0 0
Battery power 4.00 W 4.00 W
Big cores: limited 25% of the time, down to 1300 MHz
GPU: limited 25% of the time by THERMAL_AP (heat)
WANT
echo "ok - aurvy_bench_game_summary"

# Some thermal modules fake the temperature files. The recorder must still see the
# real heat, or it would not stop itself at 48 C battery temperature.
eval "$(sed -n '/^rd()/p; /^sample()/,/^}/p' aurvy_bench.sh | sed "s|/sys/kernel/aurvy|$dir|")"
echo -1 > "$dir/fake"
printf 'soc_max_mc=81000\ngpu1_mc=missing\nbattery_mc=49000\n' > "$dir/thermal_stats"
ZS=$dir/fake ZG=$dir/fake ZB=$dir/fake BIG=$dir GED=$dir GPUFREQ=$dir BATT=$dir w=1 HOT= LOAD=1
sample > "$dir/out"
read -r line < "$dir/out"
case "$line$HOT" in
    "S 1 81000 -1 49000 "*1) echo "ok - aurvy_bench_real_temperature" ;;
    *) echo "not ok - aurvy_bench_real_temperature: $line"; exit 1 ;;
esac

# Only features that raise speeds add heat. Nothing else has a reason to stop.
HOT= LOAD=
sample > "$dir/out"
[ -z "$HOT" ] || { echo "not ok - aurvy_bench_record_only_never_stops"; exit 1; }
echo "ok - aurvy_bench_record_only_never_stops"

# A locked GPU can run faster than a limit allows. Then the limit does nothing.
echo '10 FPSGO 4 8 44 1 1' > "$dir/limit_table"
for case in '0 1500000=1500000 44 0 -' '8 988000=988000 44 8 FPSGO'; do
    echo "${case%%=*}" > "$dir/current_freqency"
    sample > "$dir/out"
    grep -qF " ${case#*=} " "$dir/out" || { echo "not ok - aurvy_bench_gpu_limit: $(cat "$dir/out")"; exit 1; }
done
echo "ok - aurvy_bench_gpu_limit"

# Transsion's cooler idles at 10000000000. Only a control that is really in use counts.
eval "$(sed -n '/^frames()/,/^}/p' aurvy_bench.sh | sed "s|/sys/class/thermal|$dir|")"
dumpsys() { :; }
mkdir "$dir/cooling_device0" "$dir/cooling_device1"
echo transsion-cooler > "$dir/cooling_device0/type"; echo 10000000000 > "$dir/cooling_device0/cur_state"
echo thermal-cpufreq-1 > "$dir/cooling_device1/type"; echo 2 > "$dir/cooling_device1/cur_state"
b=0 st=0 last=0
frames > "$dir/out"
used=$(grep '^C' "$dir/out")
[ "$used" = "C 1 thermal-cpufreq-1" ] || { echo "not ok - aurvy_bench_heat_controls: $used"; exit 1; }
echo "ok - aurvy_bench_heat_controls"

# Some shells read byte by byte, and /proc/sys only answers the first read: 100 became 1.
f=/proc/sys/vm/min_free_kbytes
rd $f
[ "$V" = "$(cat $f)" ] || { echo "not ok - aurvy_bench_reads_whole_sysctl: $V"; exit 1; }
echo "ok - aurvy_bench_reads_whole_sysctl"
