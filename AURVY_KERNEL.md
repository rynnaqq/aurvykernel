# AurvyKernel (Android 12 GKI 5.10)

Custom KMI-compatible Android 12 GKI `5.10` (`arm64`) kernel built on top of [`ramabondanp/android_kernel_common-5.10`](https://github.com/ramabondanp/android_kernel_common-5.10) (`android12-5.10`).

## Kernel Variants

AurvyKernel builds **two KMI-safe Android 12 GKI 5.10 variants** from the same tuned base ([`arch/arm64/configs/aurvy.config`](arch/arm64/configs/aurvy.config)):

1. **Vanilla** (`--variant vanilla`, `AurvyKernel-*-Vanilla-*.zip`):
   - Clean GKI 2.0 kernel (`# CONFIG_KSU is not set`) with `CONFIG_KALLSYMS_ALL=y`, `CONFIG_KPROBES=y`, `CONFIG_OVERLAY_FS=y`, `CONFIG_MODULES=y`, and strict `android12-9` KMI compatibility.
   - Ready to patch with **any root manager**: Magisk, BakaSU LKM, KernelSU / KernelSU-Next / SukiSU LKM, or APatch.
2. **BakaSU Built-in** (`--variant bakasu`, `AurvyKernel-*-BakaSU-*.zip`):
   - Merges [`arch/arm64/configs/bakasu.config`](arch/arm64/configs/bakasu.config) on top of `aurvy.config`.
   - Integrates [`Baka-SU/BakaSU`](https://github.com/Baka-SU/BakaSU) as a git submodule (`KernelSU/`) with `CONFIG_KSU=y`, `CONFIG_KSU_TRACEPOINT_HOOK=y` (GKI 2.0 tracepoint syscall redirect — zero manual core C hooks, KMI-safe), and `CONFIG_KSU_MULTI_MANAGER_SUPPORT=y`.
   - Flash the AnyKernel3 zip directly to get working BakaSU root immediately with no `boot.img` patching required.

## Customizations

All shared config overrides live in [`arch/arm64/configs/aurvy.config`](arch/arm64/configs/aurvy.config) (merged onto `gki_defconfig` via Kbuild) so upstream merges remain clean and Android 12 GKI 2.0 KMI stays intact:

- **Kernel branding**: Default `LOCALVERSION=-android12-9-AurvyKernel` for Vanilla and `-android12-9-AurvyKernel-BakaSU` for BakaSU (preserves Android 12 KMI generation `9` release formatting for `libvintf`/`libkver`/LKM root-manager detection; customizable via `--localversion`).
- **CPU Scheduler & Power Efficiency**:
  - **BORE 5.1.0** (`CONFIG_SCHED_BORE=y`, Burst-Oriented Response Enhancer by Masahito Suzuki) ported to `5.10` using `ANDROID_KABI_USE(1..4)` in `struct sched_entity` to preserve GKI 2.0 KMI binary compatibility.
  - Full EAS compatibility across `schedutil`, `schedhorizon`, and `reflex` CPUFreq governors; `TEO` CPUIdle governor active by default (`rating=30`); power-efficient unbound workqueues enabled (`CONFIG_WQ_POWER_EFFICIENT_DEFAULT=y`) to consolidate housekeeping onto efficient little cores.
  - Tunable via `/proc/sys/kernel/sched_burst_*` sysctls.
- **Networking**:
  - Default TCP congestion control: **BBRv3** (`CONFIG_TCP_CONG_BBR3=y`, `CONFIG_DEFAULT_BBR3=y`, KMI-safe in-tree port of Google's BBRv3), with **BBRv1** (`bbr`), **CUBIC**, **Westwood**, and **Veno** also built-in and selectable via `sysctl`.
  - Default qdisc: **FQ** (`CONFIG_DEFAULT_FQ=y`) for BBRv3 pacing, with **FQ_CODEL**, **CAKE** (`CONFIG_NET_SCH_CAKE=y`), and **FQ_PIE** (`CONFIG_NET_SCH_FQ_PIE=y`) available.
- **Memory & Frame-Time Latency**:
  - Built-in crypto compression backends for stock vendor `zram.ko`: **LZO**, **LZO-RLE**, **LZ4**, **LZ4HC**, and **ZSTD** (`CONFIG_CRYPTO_LZO`, `CONFIG_CRYPTO_LZ4`, `CONFIG_CRYPTO_LZ4HC`, `CONFIG_CRYPTO_ZSTD`) — keeps GKI KMI intact without colliding with vendor `zram.ko` / `zsmalloc.ko`.
  - Disables mandatory per-allocation page/slab zeroing by default (`# CONFIG_INIT_ON_ALLOC_DEFAULT_ON is not set`) for lower syscall/GPU-buffer latency and steadier 1% low frame times while preserving `CFI_CLANG`, `SHADOW_CALL_STACK`, `HARDENED_USERCOPY`, and `SLAB_FREELIST_HARDENED` (re-enableable via `init_on_alloc=1`).
  - Proactive cold-page reclamation via **DAMON Reclaim**, **Cleancache**, and **Read-Only THP for FS**.
- **Storage I/O**: ADIOS (default), BFQ (with cgroup support), and Kyber I/O schedulers enabled, plus KMI-safe block writeback throttling (`CONFIG_BLK_WBT=y`, `CONFIG_BLK_WBT_MQ=y` via `ANDROID_KABI_USE` in `struct request`) to keep foreground reads responsive on eMMC 5.1 and UFS 2.x storage.
- **Gaming Peripherals & Wired Networking**: Built-in `/dev/input/js*` joystick API (`CONFIG_INPUT_JOYDEV=y`) for emulators & gamepads, force-feedback (`INPUT_FF_MEMLESS`), PlayStation/Xbox/Nintendo/Logitech/Corsair/SteelSeries/Asus HID drivers, and USB-C Gigabit Ethernet adapters (RTL8152, AX88179, AQC111, LAN78XX, SMSC95XX).
- **Packaging**: Universal GKI 2.0 **AnyKernel3** flashable zip (`anykernel/anykernel.sh`) using `split_boot` + `flash_boot` so only the kernel `Image` is swapped while keeping existing ramdisks (`init_boot`, Magisk, KernelSU) untouched.

## Local Build

### Prerequisites (Arch / CachyOS)

```bash
sudo pacman -S --needed bc bison flex clang lld llvm make perl python ccache zip xz git
```

### Build & Package

```bash
# Default: builds BOTH Vanilla and BakaSU (ThinLTO, KMI check, AnyKernel3 zips)
./build.sh

# Build only Vanilla (clean, patchable with any root manager)
./build.sh --variant vanilla

# Build only BakaSU Built-in
./build.sh --variant bakasu

# Fast local test build without LTO (lower RAM usage)
./build.sh --variant vanilla --lto none

# FullLTO release build of both variants using upstream kernel.org LLVM 23.1.3
./build.sh --variant both --toolchain download --lto full --version-tag r1

# Custom base LOCALVERSION
./build.sh --localversion "-android12-9-AurvyKernel-r1"
```

Outputs are placed in `dist/`:
- `AurvyKernel-5.10.*-Vanilla-*.zip` & `AurvyKernel-5.10.*-BakaSU-*.zip` — AnyKernel3 flashable zips
- `*.sha256` — SHA-256 checksums for each zip
- `Image-Vanilla` / `Image-BakaSU` — Raw arm64 kernel images
- `defconfig-*` & `BUILD_INFO-*.txt` — Resolved minimal defconfigs and build metadata

## GitHub Actions

Push this repository to your own GitHub remote:

```bash
git remote add origin https://github.com/rynnaqq/aurvykernel.git
git push -u origin main
```

[`.github/workflows/build.yml`](.github/workflows/build.yml) automatically builds **both Vanilla and BakaSU in parallel** with cached kernel.org LLVM `23.1.3` + per-variant `ccache`, enforces GKI KMI CRC verification on each, and uploads two separate AnyKernel3 artifacts (`AurvyKernel-Vanilla-*` and `AurvyKernel-BakaSU-*`), plus a combined GitHub Release on `v*` tags or manual `workflow_dispatch` with `publish_release: true` (where you can also select `both`, `vanilla`, or `bakasu`).

## Syncing Upstream Updates

```bash
git fetch upstream android12-5.10
git merge upstream/android12-5.10
```
