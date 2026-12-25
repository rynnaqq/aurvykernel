#!/system/bin/sh
# AurvyKernel Gaming & Stability Pack installer (Magisk / KernelSU / APatch)

ui_print "*********************************************"
ui_print "   AurvyKernel Gaming & Stability Pack v1.0  "
ui_print "*********************************************"
ui_print "- Kernel: $(uname -r)"
ui_print "- Setting executable permissions..."

set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm_recursive "$MODPATH/system/bin" 0 0 0755 0755
set_perm "$MODPATH/service.sh" 0 0 0755
set_perm "$MODPATH/uninstall.sh" 0 0 0755

ui_print "- Default boot profile: gaming (stability-first)"
ui_print "- Switch profiles anytime via root shell:"
ui_print "    su -c aurvy-tune gaming"
ui_print "    su -c aurvy-tune balanced"
ui_print "    su -c aurvy-tune battery"
ui_print "    su -c aurvy-tune status"
ui_print "- Done! Reboot to activate."
