### AnyKernel3 Ramdisk Mod Script
## osm0sis @ xda-developers
## Configured for AurvyKernel (Android 12 GKI 5.10)

### AnyKernel setup
# global properties
properties() { '
kernel.string=AurvyKernelGoBrrrr (Android 12 GKI 5.10)
do.devicecheck=0
do.modules=0
do.systemless=1
do.cleanup=1
do.cleanuponabort=0
device.name1=
device.name2=
device.name3=
device.name4=
device.name5=
supported.versions=
supported.patchlevels=
supported.vendorpatchlevels=
'; } # end properties

### AnyKernel install
# boot shell variables
BLOCK=boot;
IS_SLOT_DEVICE=auto;
RAMDISK_COMPRESSION=auto;
PATCH_VBMETA_FLAG=auto;

# import functions/variables and setup patching - see for reference (DO NOT REMOVE)
. tools/ak3-core.sh;

ui_print " ";
ui_print "  Target   : Android 12 GKI 2.0 (arm64)";
ui_print "  Release  : @KERNEL_RELEASE@";
ui_print "  Variant  : @VARIANT@";
ui_print "  Slot     : ${slot:-none (A-only)}";
ui_print "  Features : BORE 5.1.0 | BBRv3 + FQ | RCU_LAZY";
ui_print "             ADIOS + WBT | ARM64 CE/NEON Crypto";
ui_print "-------------------------------------------";

# GKI 2.0 boot install: replace kernel Image only without unpacking/modifying ramdisk
# (safe for Android 12+ GKI devices including init_boot, Magisk, and KernelSU setups)
split_boot;

flash_boot;

# Bigger swap from the next start on. Start scripts need root.
for d in ksu magisk ap; do
  [ -d /data/adb/$d ] || continue;
  mkdir -p /data/adb/service.d;
  cp -f $AKHOME/aurvy-swap.sh /data/adb/service.d/ && chmod 755 /data/adb/service.d/aurvy-swap.sh &&
    ui_print "  Swap     : 90% of RAM from the next start on";
  break;
done;

ui_print "-------------------------------------------";
ui_print "  AurvyKernelGoBrrrr flashed! Reboot & enjoy.";
ui_print " ";
## end boot install
