#!/bin/sh
# Runs save_boot() from anykernel/anykernel.sh in a dummy folder.
cd "$(dirname "$0")/../.." || exit 1
dir=$(mktemp -d) || exit 1
trap 'rm -rf "$dir"' EXIT
eval "$(sed -n '/^save_boot()/,/^}/p' anykernel/anykernel.sh | sed "s|/data/media/0|$dir/sd|")"
AKHOME=$dir f=$dir/sd/AurvyKernel/boot-5.10-old.img
uname() { echo 5.10-old; }
chown() { :; }
ui_print() { said=$1; }

# name, wanted message, wanted content of the backup (empty: no file)
check() {
    save_boot 2>/dev/null
    got=$(cat "$f" 2>/dev/null)
    case "$said" in *"$2"*) ;; *) echo "not ok - aurvy_backup_$1: $said"; exit 1 ;; esac
    [ "$got" = "$3" ] && [ ! -e "$dir/sd/AurvyKernel/new.tmp" ] || { echo "not ok - aurvy_backup_$1: $got"; exit 1; }
    echo "ok - aurvy_backup_$1"
}
echo working > "$dir/boot.img"
check no_storage "FAILED" ""
mkdir "$dir/sd"
cp() { command cp "$@"; return 1; }    # a full storage leaves half a file behind
check storage_full "FAILED" ""
unset -f cp
check saves "Copy it to a computer" working
echo untested > "$dir/boot.img"
check keeps_the_working_one "already in" working
