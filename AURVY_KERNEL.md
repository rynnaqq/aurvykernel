# AurvyKernel (Android 12 GKI 5.10)

Custom KMI-compatible Android 12 GKI `5.10` (`arm64`) kernel built on top of [`ramabondanp/android_kernel_common-5.10`](https://github.com/ramabondanp/android_kernel_common-5.10) (`android12-5.10`).

## Customizations

All config overrides live in [`arch/arm64/configs/aurvy.config`](arch/arm64/configs/aurvy.config) (merged onto `gki_defconfig` via Kbuild) so upstream merges remain clean and Android 12 GKI 2.0 KMI stays intact:

- **Kernel branding**: Default `LOCALVERSION=-android12-9-AurvyKernel` (preserves Android 12 KMI generation `9` release formatting for `libvintf`/`libkver` compatibility; customizable via `--localversion`).
- **CPU Scheduler**:
  - **BORE 5.1.0** (`CONFIG_SCHED_BORE=y`, Burst-Oriented Response Enhancer by Masahito Suzuki) ported to `5.10` using `ANDROID_KABI_USE(1..4)` in `struct sched_entity` to preserve GKI 2.0 KMI binary compatibility.
  - Tunable via `/proc/sys/kernel/sched_burst_*` sysctls.
- **Networking**:
  - Default TCP congestion control: **BBRv3** (`CONFIG_TCP_CONG_BBR3=y`, `CONFIG_DEFAULT_BBR3=y`, KMI-safe in-tree port of Google's BBRv3), with **BBRv1** (`bbr`), **CUBIC**, **Westwood**, and **Veno** also built-in and selectable via `sysctl`.
  - Default qdisc: **FQ** (`CONFIG_DEFAULT_FQ=y`) for BBRv3 pacing, with **FQ_CODEL**, **CAKE** (`CONFIG_NET_SCH_CAKE=y`), and **FQ_PIE** (`CONFIG_NET_SCH_FQ_PIE=y`) available.
- **Memory & Frame-Time Latency**:
  - Built-in crypto compression backends for stock vendor `zram.ko`: **LZO**, **LZO-RLE**, **LZ4**, **LZ4HC**, and **ZSTD** (`CONFIG_CRYPTO_LZO`, `CONFIG_CRYPTO_LZ4`, `CONFIG_CRYPTO_LZ4HC`, `CONFIG_CRYPTO_ZSTD`) — keeps GKI KMI intact without colliding with vendor `zram.ko` / `zsmalloc.ko`.
  - Disables mandatory per-allocation page/slab zeroing by default (`# CONFIG_INIT_ON_ALLOC_DEFAULT_ON is not set`) for lower syscall/GPU-buffer latency and steadier 1% low frame times while preserving `CFI_CLANG`, `SHADOW_CALL_STACK`, `HARDENED_USERCOPY`, and `SLAB_FREELIST_HARDENED` (re-enableable via `init_on_alloc=1`).
  - Proactive cold-page reclamation via **DAMON Reclaim**, **Cleancache**, and **Read-Only THP for FS**.
- **Storage I/O**: ADIOS (default), BFQ (with cgroup support), and Kyber I/O schedulers enabled.
- **Gaming Peripherals & Wired Networking**: Built-in `/dev/input/js*` joystick API (`CONFIG_INPUT_JOYDEV=y`) for emulators & gamepads, force-feedback (`INPUT_FF_MEMLESS`), PlayStation/Xbox/Nintendo/Logitech/Corsair/SteelSeries/Asus HID drivers, and USB-C Gigabit Ethernet adapters (RTL8152, AX88179, AQC111, LAN78XX, SMSC95XX).
- **Packaging**:
  - Universal GKI 2.0 **AnyKernel3** flashable zip (`anykernel/anykernel.sh`) using `split_boot` + `flash_boot` so only the kernel `Image` is swapped while keeping existing ramdisks (`init_boot`, Magisk, KernelSU) untouched.
  - Companion **AurvyKernel Gaming & Stability Pack** (`packages/aurvy-gaming-module/`, packaged as `dist/AurvyKernel-Gaming-Pack-*.zip`) for Magisk / KernelSU / APatch with runtime profile switcher (`su -c aurvy-tune gaming|balanced|battery|status`).

## Local Build

### Prerequisites (Arch / CachyOS)

```bash
sudo pacman -S --needed bc bison flex clang lld llvm make perl python ccache zip xz git
```

### Build & Package

```bash
# Default: ThinLTO, system LLVM (or auto-downloads kernel.org LLVM 23.1.3), KMI check, AnyKernel3 zip
./build.sh

# Fast local test build without LTO (lower RAM usage)
./build.sh --lto none

# FullLTO release build using upstream kernel.org LLVM 23.1.3
./build.sh --toolchain download --lto full --version-tag r1

# Custom LOCALVERSION
./build.sh --localversion "-android12-9-AurvyKernel-r1"
```

Outputs are placed in `dist/`:
- `AurvyKernel-5.10.*.zip` — AnyKernel3 flashable kernel zip
- `AurvyKernel-Gaming-Pack-*.zip` — Companion Magisk / KernelSU / APatch gaming & stability tuning module (`su -c aurvy-tune gaming|balanced|battery|status`)
- `*.sha256` — SHA-256 checksums
- `Image` — Raw arm64 kernel image
- `defconfig` & `BUILD_INFO.txt` — Resolved minimal defconfig and build metadata

## GitHub Actions

Push this repository to your own GitHub remote:

```bash
git remote add origin https://github.com/rynnaqq/aurvykernel.git
git push -u origin main
```

[`.github/workflows/build.yml`](.github/workflows/build.yml) automatically builds the kernel with cached kernel.org LLVM `23.1.3` + `ccache`, enforces GKI KMI CRC verification, and uploads the AnyKernel3 zip as an artifact (and creates a GitHub Release on `v*` tags or manual `workflow_dispatch` with `publish_release: true`).

## Syncing Upstream Updates

```bash
git fetch upstream android12-5.10
git merge upstream/android12-5.10
```
