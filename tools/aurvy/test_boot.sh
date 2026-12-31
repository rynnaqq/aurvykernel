#!/bin/sh
# Starts a finished kernel Image in an emulated ARM64 computer. It finds kernels that
# crash or hang at the start. It has none of the phone's drivers, so it cannot replace
# a test on the phone.
#   sh tools/aurvy/test_boot.sh <Image>        needs clang, lld, cpio, qemu-system-aarch64
image=$(realpath "$1") && [ -f "$image" ] || { echo "Usage: $0 <Image>"; exit 2; }
cd "$(dirname "$0")" || exit 1
dir=$(mktemp -d) || exit 1
trap 'rm -rf "$dir"' EXIT
${CLANG:-clang} --target=aarch64-linux-gnu -O2 -Wall -Werror -ffreestanding -nostdlib -static -fuse-ld=lld \
    boot_init.c -o "$dir/init" || exit 1
(cd "$dir" && echo init | cpio -o -H newc --quiet > initrd) || exit 1

# A crash restarts the computer (panic=-1), and -no-reboot turns that into an exit.
timeout "${LIMIT:-300}" ${QEMU:-qemu-system-aarch64} -M virt,gic-version=3 -cpu cortex-a76 -smp 4 -m 2048 \
    -display none -no-reboot -nic none -serial "file:$dir/log" -monitor none \
    -kernel "$image" -initrd "$dir/initrd" -append "earlycon console=ttyAMA0 panic=-1 loglevel=7"
echo "emulator exit code: $?"

tr -d '\r' < "$dir/log" > "$dir/text"
tail -n 25 "$dir/text"
echo "kernel warnings: $(grep -c 'cut here' "$dir/text")"
if grep -nE 'Kernel panic|Internal error|BUG:|Unable to handle|CFI failure|detected .*stall' "$dir/text" ||
        ! grep -qx AURVY_BOOT_OK "$dir/text"; then
    echo "not ok - aurvy_boot"
    exit 1
fi
echo "ok - aurvy_boot"
