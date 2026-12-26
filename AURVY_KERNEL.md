# AurvyKernelGoBrrrr — Developer & Build Guide

Custom KMI-compatible Android 12 GKI `5.10` (`arm64`) kernel built on top of [`ramabondanp/android_kernel_common-5.10`](https://github.com/ramabondanp/android_kernel_common-5.10) (`android12-5.10`).

## Kernel Variants

AurvyKernel builds **two KMI-safe Android 12 GKI 5.10 variants** from the same tuned base ([`arch/arm64/configs/aurvy.config`](arch/arm64/configs/aurvy.config)):

1. **Vanilla** (`--variant vanilla`, `AurvyKernel-*-Vanilla-*.zip`):
   - Clean GKI 2.0 kernel (`# CONFIG_KSU is not set`, `# CONFIG_KSU_SUSFS is not set`) with `CONFIG_KALLSYMS_ALL=y`, `CONFIG_KPROBES=y`, `CONFIG_OVERLAY_FS=y`, `CONFIG_MODULES=y`.
   - Ready to patch with **any root manager**: Magisk, BakaSU LKM, KernelSU / KernelSU-Next / SukiSU LKM, or APatch.
2. **BakaSU + SUSFS v2.4.0** (`--variant bakasu`, `AurvyKernel-*-BakaSU-*.zip`):
   - Merges [`arch/arm64/configs/bakasu.config`](arch/arm64/configs/bakasu.config) on top of `aurvy.config`.
   - Integrates [`Baka-SU/BakaSU`](https://github.com/Baka-SU/BakaSU) as a git submodule (`KernelSU/`) with [`simonpunk/susfs4ksu`](https://gitlab.com/simonpunk/susfs4ksu) v2.4.0 (`gki-android12-5.10`) inline hooks, symbol hiding (`CONFIG_KSU_SUSFS_HIDE_KSU_SUSFS_SYMBOLS=y`), and multi-manager support (`CONFIG_KSU_MULTI_MANAGER_SUPPORT=y`).
   - Flash the AnyKernel3 zip directly to get working BakaSU + SUSFS root immediately with no `boot.img` patching required.

## Customizations

All shared config overrides live in [`arch/arm64/configs/aurvy.config`](arch/arm64/configs/aurvy.config) (merged onto `gki_defconfig` via Kbuild) so upstream merges remain clean and Android 12 GKI 2.0 KMI stays intact:

- **Kernel branding**: Default `LOCALVERSION=-AurvyKernelGoBrrrr` with a fresh random 8-char hex build ID appended per build (e.g., `5.10.272-AurvyKernelGoBrrrr-2b1391d6`; customizable via `--localversion` and `--build-id`).
- **CPU Scheduler & Power Efficiency**:
  - **BORE 5.1.0** (`CONFIG_SCHED_BORE=y`) ported to `5.10` using `ANDROID_KABI_USE(1..4)` in `struct sched_entity` (tunable via `/proc/sys/kernel/sched_burst_*`).
  - Full EAS compatibility across `schedutil`, `schedhorizon`, and `reflex` CPUFreq governors; `TEO` CPUIdle active by default (`rating=30`); power-efficient unbound workqueues enabled (`CONFIG_WQ_POWER_EFFICIENT_DEFAULT=y`).
  - **KMI-safe `RCU_LAZY`** (`CONFIG_RCU_NOCB_CPU_DEFAULT_ALL=y`, `CONFIG_RCU_LAZY=y`) batches async memory-freeing RCU callbacks (`dentry`, `inode`, `file`, `cred`, `task_struct`) for up to 5s during idle without delaying urgent `call_rcu()` or vendor module callbacks (tunable via `/sys/module/rcutree/parameters/jiffies_till_flush` and `rcu_lazy_enable`).
- **Networking**:
  - Default TCP congestion control: **BBRv3** (`CONFIG_DEFAULT_BBR3=y`), plus `bbr`, `cubic`, `westwood`, and `veno`.
  - Default qdisc: **FQ** (`CONFIG_DEFAULT_FQ=y`), plus `fq_codel`, `cake`, and `fq_pie`.
  - IPv4 `TTL` and IPv6 `HL` targets (`CONFIG_IP_NF_TARGET_TTL=y`, `CONFIG_IP6_NF_TARGET_HL=y`).
- **ARM64 Hardware Crypto & NEON**:
  - `CRYPTO_SHA1_ARM64_CE`, `CRYPTO_SHA512_ARM64_CE`, `CRYPTO_GHASH_ARM64_CE`, `CRYPTO_CRCT10DIF_ARM64_CE`, `CRYPTO_AES_ARM64_CE_CCM`, `CRYPTO_CHACHA20_NEON`, `CRYPTO_POLY1305_NEON`, `CRYPTO_NHPOLY1305_NEON`.
- **Memory & Storage I/O**:
  - Built-in crypto backends (`LZO`, `LZO-RLE`, `LZ4`, `LZ4HC`, `ZSTD`) for stock vendor `zram.ko`.
  - `# CONFIG_INIT_ON_ALLOC_DEFAULT_ON is not set` (overridable via `init_on_alloc=1`); `CFI_CLANG`, `SHADOW_CALL_STACK`, `HARDENED_USERCOPY`, and `SLAB_FREELIST_HARDENED` remain enabled.
  - Proactive reclaim via **DAMON Reclaim**, **Cleancache**, and **Read-Only THP for FS**.
  - **ADIOS** (default), **BFQ**, and **Kyber** I/O schedulers + KMI-safe **CoDel Writeback Throttling** (`CONFIG_BLK_WBT=y`, `CONFIG_BLK_WBT_MQ=y` via `ANDROID_KABI_USE` in `struct request`).
- **Gaming Peripherals & Packaging**:
  - `/dev/input/js*` joystick API (`CONFIG_INPUT_JOYDEV=y`), HID gamepad drivers, USB-C Gigabit Ethernet adapters, and universal GKI 2.0 **AnyKernel3** packaging (`split_boot` + `flash_boot`).

## Local Build

### Prerequisites (Arch / CachyOS)

```bash
sudo pacman -S --needed bc bison flex clang lld llvm make perl python ccache zip xz git
```

### Build & Package

```bash
# Default: builds BOTH Vanilla and BakaSU + SUSFS (ThinLTO, KMI check, AnyKernel3 zips)
./build.sh

# Build only Vanilla (clean, patchable with any root manager)
./build.sh --variant vanilla

# Build only BakaSU + SUSFS v2.4.0 Built-in
./build.sh --variant bakasu

# Fast local test build without LTO (lower RAM usage)
./build.sh --variant vanilla --lto none

# FullLTO release build of both variants using upstream kernel.org LLVM 23.1.3
./build.sh --variant both --toolchain download --lto full --version-tag r1

# Custom base LOCALVERSION or fixed Build ID
./build.sh --localversion "-AurvyKernelGoBrrrr-r1" --build-id "deadbeef"
```

Outputs are placed in `dist/`:
- `AurvyKernel-5.10.*-Vanilla-*.zip` & `AurvyKernel-5.10.*-BakaSU-*.zip` — AnyKernel3 flashable zips
- `*.sha256` — SHA-256 checksums for each zip
- `Image-Vanilla` / `Image-BakaSU` — Raw arm64 kernel images
- `defconfig-*` & `BUILD_INFO-*.txt` — Resolved minimal defconfigs and build metadata

## GitHub Actions

[`.github/workflows/build.yml`](.github/workflows/build.yml) automatically builds **both Vanilla and BakaSU + SUSFS in parallel** with cached kernel.org LLVM `23.1.3` + per-variant `ccache`, enforces the strict X6882 KMI gate (`tools/aurvy/kmi_gate_x6882.json`: `383` stock modules, `2,317` required vmlinux CRCs, `3,592` vendor exports, plus all `7,298` ABI XML symbols — fail on any missing symbol or CRC mismatch/collision), uploads separate artifacts (`AurvyKernel-Vanilla-*` and `AurvyKernel-BakaSU-*`), and publishes a combined GitHub Release on `v*` tags or manual `workflow_dispatch` with `publish_release: true`.

## Syncing Upstream Updates

```bash
git fetch upstream android12-5.10
git merge upstream/android12-5.10
```
