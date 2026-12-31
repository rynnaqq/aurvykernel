<div align="center">

```text
     ___     __  __  ____   _    __ __  __
    /   |   / / / / / __ \ | |  / / \ \/ /
   / /| |  / / / / / /_/ / | | / /   \  / 
  / ___ | / /_/ / / _, _/  | |/ /    / /  
 /_/  |_| \____/ /_/ |_|   |___/    /_/   
```

# AurvyKernelGoBrrrr — Android 12 GKI 5.10

[![Build AurvyKernel](https://github.com/rynnaqq/aurvykernel/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/rynnaqq/aurvykernel/actions/workflows/build.yml)
![Linux 5.10 GKI](https://img.shields.io/badge/Android%2012%20GKI-5.10.276%20arm64-3DDC84?logo=android&logoColor=white)
![KMI Verified](https://img.shields.io/badge/GKI%202.0%20KMI-0%20CRC%20Mismatches-007EC6)
![Tested On](https://img.shields.io/badge/Tested-MediaTek%20Helio%20G99%20(MT6789)-orange)

**Performance-first, stability-verified Android 12 GKI 2.0 (`5.10`) kernel** built on [`ramabondanp/android_kernel_common-5.10`](https://github.com/ramabondanp/android_kernel_common-5.10).  
Strict KMI compliance is enforced on every production build against the full `android/abi_gki_aarch64.xml` baseline (7,298 symbols) and the stock X6882 module corpus (`383` modules, `2,317` required vmlinux imports, `3,592` module-owned vendor exports) so OEM vendor modules (`mali_kbase`, `ged`, `wlan_drv_gen4m`, `zram`, `ufs_mediatek_mod`, camera, fingerprint) load cleanly.

</div>

---

## Kernel Variants

Every CI run builds **both** KMI-safe variants in parallel from the same tuned base:

| Variant | Zip Pattern | Root Support | Best For |
|---|---|---|---|
| **Vanilla** | `AurvyKernel-5.10.*-Vanilla-*.zip` | Clean (`CONFIG_KSU=n`, `CONFIG_KSU_SUSFS=n`) | Users patching with **Magisk**, **BakaSU LKM**, **KernelSU / KSU-Next / SukiSU LKM**, or **APatch** |
| **BakaSU + SUSFS v2.4.0** | `AurvyKernel-5.10.*-BakaSU-*.zip` | Built-in [`BakaSU`](https://github.com/Baka-SU/BakaSU) + [`SUSFS v2.4.0`](https://gitlab.com/simonpunk/susfs4ksu) | Flash-and-go root with kernel-level hiding (paths, mounts, kstat, maps, `/proc/kallsyms`) — **no `boot.img` patching required** |

---

## Key Features (Zero Placebo, 100% KMI-Safe)

- **CPU Scheduler & EAS**:
  - **BORE 5.1.0** (`CONFIG_SCHED_BORE=y`, Burst-Oriented Response Enhancer by Masahito Suzuki) packed via `ANDROID_KABI_USE(1..4)` in `struct sched_entity` for responsive UI/touch and steadier gaming frame times.
  - Full EAS compatibility across `schedutil`, `schedhorizon`, and `reflex` governors; `TEO` CPUIdle governor active by default (`rating=30`).
  - **Power-Efficient Workqueues** (`CONFIG_WQ_POWER_EFFICIENT_DEFAULT=y`) consolidate background housekeeping onto efficient little cores.
- **Standby Battery — KMI-Safe `RCU_LAZY`**:
  - `CONFIG_RCU_NOCB_CPU_DEFAULT_ALL=y` + `CONFIG_RCU_LAZY=y` batches non-urgent async memory-freeing RCU callbacks (`dentry`, `inode`, `file`, `cred`, `task_struct`) for up to 5 seconds during idle while keeping `call_rcu()` and vendor module callbacks 100% non-lazy. Flushes immediately on callback bursts, urgent RCU work, `rcu_barrier()`, or memory pressure (`rcutree.jiffies_till_flush`, `rcutree.rcu_lazy_enable`).
- **Networking**:
  - **TCP BBRv3** (`CONFIG_DEFAULT_BBR3=y`) + **FQ** pacing qdisc (`CONFIG_DEFAULT_FQ=y`) by default, with `bbr`, `cubic`, `westwood`, `veno`, `fq_codel`, `cake`, and `fq_pie` available.
  - IPv4 `TTL` and IPv6 `HL` netfilter targets enabled (`CONFIG_IP_NF_TARGET_TTL=y`, `CONFIG_IP6_NF_TARGET_HL=y`).
- **ARM64 Hardware Crypto & NEON Acceleration**:
  - Enables ARMv8 Crypto Extensions & NEON assembly (`CHACHA20_NEON`, `POLY1305_NEON`, `NHPOLY1305_NEON`, `AES_ARM64_CE_CCM`, `GHASH_ARM64_CE`, `SHA1/SHA512_ARM64_CE`, `CRCT10DIF_ARM64_CE`) to accelerate WireGuard VPN, Wi-Fi WPA2/WPA3 (AES-CCM), TLS, and storage encryption at lower CPU power.
- **Memory & Storage I/O**:
  - Built-in crypto backends (`LZO`, `LZO-RLE`, `LZ4`, `LZ4HC`, `ZSTD`) for stock vendor `zram.ko` without breaking KMI.
  - One missing piece of a file reads at most 128 KB around it, not up to 1 MB, so less is thrown out when RAM is full. `echo 0 > /sys/module/filemap/parameters/mmap_readaround_kb` as root turns this off.
  - Low-jitter page allocation (`# CONFIG_INIT_ON_ALLOC_DEFAULT_ON is not set`, overridable via `init_on_alloc=1`) while keeping `CFI_CLANG`, `SHADOW_CALL_STACK`, `HARDENED_USERCOPY`, and `SLAB_FREELIST_HARDENED` enabled.
  - **ADIOS** (default), **BFQ**, and **Kyber** I/O schedulers + KMI-safe **CoDel Writeback Throttling** (`CONFIG_BLK_WBT=y`, `CONFIG_BLK_WBT_MQ=y` via `ANDROID_KABI_USE` in `struct request`) to keep foreground app/game reads smooth on UFS 2.x and eMMC 5.1.
- **Peripherals & Packaging**:
  - `/dev/input/js*` joystick API (`INPUT_JOYDEV`), PlayStation/Xbox/Nintendo/Logitech/Corsair/SteelSeries/Asus HID drivers, and USB-C Gigabit Ethernet adapters.
  - Universal GKI 2.0 **AnyKernel3** zip (`split_boot` + `flash_boot`) swaps only the kernel `Image` without unpacking or breaking your ramdisk.
  - On rooted phones it also adds a start script that raises the compressed swap (zram) to 90% of RAM, so big games do not run out of memory. Delete `/data/adb/service.d/aurvy-swap.sh` to go back to the stock size.
  - It first saves the old boot image to `AurvyKernel/` on the internal storage. Copy it to a computer before you restart. If the new kernel does not start, `fastboot flash boot boot-<version>.img` brings the old one back.

---

## Flashing

1. **Back up your stock `boot.img`** before flashing.
2. Download either **`AurvyKernel-Vanilla-*`** or **`AurvyKernel-BakaSU-*`** from [Actions](https://github.com/rynnaqq/aurvykernel/actions) or [Releases](https://github.com/rynnaqq/aurvykernel/releases).
3. Flash the `.zip` in recovery or a kernel flasher app (Horizon Kernel Flasher, Franco Kernel Manager, etc.) and reboot.
   - **BakaSU + SUSFS zip**: Root is active immediately after reboot; manage via your BakaSU Manager app (and install the SUSFS module if you want custom path/uname/mount rules).
   - **Vanilla zip**: Ready to patch with Magisk, BakaSU LKM, KernelSU / KSU-Next / SukiSU LKM, or APatch.

---

## Building Locally

See [`AURVY_KERNEL.md`](AURVY_KERNEL.md) for local toolchain setup, build flags (`--variant vanilla|bakasu|both`, `--lto thin|full|none`, `--build-id`), and upstream sync instructions.
