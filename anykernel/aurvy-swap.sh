#!/system/bin/sh
# AurvyKernel: raise the compressed swap (zram) to 90% of RAM at every start.
# With the usual 55% it ran full in big games on a 6 GB phone: apps were killed
# all the time and the game kept freezing. To go back, delete this file.
Z=/sys/block/zram0 D=/dev/block/zram0
exec > /data/local/tmp/aurvy_swap.log 2>&1

kb() { awk -v k="$1:" '$1 == k { print $2 }' /proc/meminfo; }
make() { echo 1 > $Z/reset && echo "$alg" > $Z/comp_algorithm && echo "$1" > $Z/disksize && mkswap $D && swapon $D; }

n=0
until grep -q "^$D " /proc/swaps; do
    n=$((n + 1)); [ $n -le 60 ] || { echo "No zram swap here."; exit; }
    sleep 1
done
# MemFusion (Infinix, Tecno) brings its own size and writes to storage.
case "$(cat $Z/backing_dev 2>/dev/null)" in none|'') ;; *) echo "MemFusion is on."; exit ;; esac

total=$(kb SwapTotal); used=$((total - $(kb SwapFree))); want=$(($(kb MemTotal) / 10 * 9))
[ "$total" -lt "$want" ] || { echo "Already $total kB."; exit; }
[ "$(kb MemAvailable)" -gt $((used + 400000)) ] || { echo "Not enough free RAM to move $used kB."; exit; }

old=$(cat $Z/disksize); alg=$(sed 's/.*\[\(.*\)\].*/\1/' $Z/comp_algorithm)
swapoff $D || { echo "Swap is busy, nothing changed."; exit; }
if make "${want}K"; then echo "Swap: $total kB before, $(kb SwapTotal) kB now."
elif make "$old"; then echo "Failed, the old size is back."
else echo "Failed, swap is off until the next start."; fi
