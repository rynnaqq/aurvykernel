#!/bin/sh
# Runs anykernel/aurvy-swap.sh against dummy files instead of the real swap device.
cd "$(dirname "$0")/../.." || exit 1
SH=${1:-sh}
dir=$(mktemp -d) || exit 1
trap 'rm -rf "$dir"' EXIT
mkdir "$dir/bin"
for c in swapoff mkswap swapon; do
    printf '#!/bin/sh\necho %s >> "%s/calls"\n[ "$(cat "%s/fail")" != %s ]\n' $c "$dir" "$dir" $c > "$dir/bin/$c"
done
# mkswap may also fail only for the new size, so that putting the old one back works.
cat > "$dir/bin/mkswap" <<MK
#!/bin/sh
echo mkswap >> "$dir/calls"
[ "\$(cat "$dir/fail")" != mkswap ] || [ "\$(cat "$dir/disksize")" = 3255418880 ]
MK
printf '#!/bin/sh\n' > "$dir/bin/sleep"
chmod +x "$dir/bin/"*
sed "s|/sys/block/zram0|$dir|; s|/proc/meminfo|$dir/meminfo|; s|/proc/swaps|$dir/swaps|; s|/data/local/tmp/aurvy_swap.log|$dir/log|" \
    anykernel/aurvy-swap.sh > "$dir/run.sh"

# name, swap size and free part in kB, available RAM in kB, backing device, failing step, wanted size, wanted calls
check() {
    echo 3255418880 > "$dir/disksize"; echo 'lzo [lz4] zstd' > "$dir/comp_algorithm"; echo "$5" > "$dir/backing_dev"
    printf 'MemTotal: 5811644 kB\nSwapTotal: %s kB\nSwapFree: %s kB\nMemAvailable: %s kB\n' "$2" "$3" "$4" > "$dir/meminfo"
    echo "/dev/block/zram0 partition" > "$dir/swaps"; echo "$6" > "$dir/fail"; : > "$dir/calls"
    PATH=$dir/bin:$PATH $SH "$dir/run.sh"
    got="$(cat "$dir/disksize") $(tr '\n' ' ' < "$dir/calls")"
    [ "$got" = "$7 $8" ] || { echo "not ok - aurvy_swap_$1: $got"; cat "$dir/log"; exit 1; }
    echo "ok - aurvy_swap_$1"
}
check grows          3179116 3179116 3000000 none none    5230476K   "swapoff mkswap swapon "
check big_enough     5242876 5242876 3000000 none none    3255418880 ""
check memfusion_on   3179116 3179116 3000000 /dev/x none  3255418880 ""
check too_little_ram 3179116 1000000 1500000 none none    3255418880 ""
check swapoff_fails  3179116 3179116 3000000 none swapoff 3255418880 "swapoff "
check restores_old   3179116 3179116 3000000 none mkswap  3255418880 "swapoff mkswap mkswap swapon "
