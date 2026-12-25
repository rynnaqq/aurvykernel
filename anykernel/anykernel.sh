### AnyKernel3 Ramdisk Mod Script
## osm0sis @ xda-developers
## Configured for AurvyKernel (Android 12 GKI 5.10)

### AnyKernel setup
# global properties
properties() { '
kernel.string=AurvyKernel (Android 12 GKI 5.10)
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

# GKI 2.0 boot install: replace kernel Image only without unpacking/modifying ramdisk
# (safe for Android 12+ GKI devices including init_boot, Magisk, and KernelSU setups)
split_boot;

flash_boot;
## end boot install
