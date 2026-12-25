#!/system/bin/sh
# AurvyKernel Gaming & Stability Pack late_start service
MODDIR="${0%/*}"
STATE_DIR="/data/adb/aurvy-gaming"
PROFILE_FILE="$STATE_DIR/profile"
LOG_FILE="$STATE_DIR/last_apply.log"

# Wait for Android boot completion (cap at 180s to avoid infinite loops)
WAIT_SECS=0
while [ "$(getprop sys.boot_completed)" != "1" ] && [ "$WAIT_SECS" -lt 180 ]; do
    sleep 2
    WAIT_SECS=$((WAIT_SECS + 2))
done

# Allow vendor init, power HAL, and ZRAM setup to finish cleanly
sleep 10

mkdir -p "$STATE_DIR"
PROFILE="gaming"
if [ -f "$PROFILE_FILE" ]; then
    SAVED="$(cat "$PROFILE_FILE" 2>/dev/null | tr -d ' \r\n')"
    case "$SAVED" in
        gaming|balanced|battery) PROFILE="$SAVED" ;;
    esac
fi

if [ -x "$MODDIR/system/bin/aurvy-tune" ]; then
    "$MODDIR/system/bin/aurvy-tune" "$PROFILE" > "$LOG_FILE" 2>&1
fi
