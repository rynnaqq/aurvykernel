#!/system/bin/sh
ui_print "========================================"
ui_print "  AURVY Kernel Control (KSU / BakaSU)"
ui_print "========================================"

mkdir -p /data/adb/aurvy
chmod 0755 /data/adb/aurvy
chmod 0755 "$MODPATH/service.sh"

if [ -r /sys/kernel/aurvy/release ]; then
    ui_print "- Detected kernel: $(cat /sys/kernel/aurvy/release)"
else
    ui_print "- Notice: /sys/kernel/aurvy not detected yet."
    ui_print "  Flash AurvyKernel first to unlock all controls."
fi

ui_print "- Open BakaSU / KernelSU Manager -> Modules -> AURVY Kernel Control -> WebUI"
