#!/usr/bin/env bash
# AurvyKernel (Android 12 GKI 5.10) Local & CI Build Script
set -euo pipefail

readonly SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

# --- Defaults (overridable via CLI flags or environment variables) ---------
LLVM_VERSION="${LLVM_VERSION:-23.1.3}"
LLVM_ARCH="${LLVM_ARCH:-x86_64}"
TOOLCHAIN_MODE="${TOOLCHAIN_MODE:-auto}" # auto | system | download | /path/to/clang
TOOLCHAIN_ROOT="${AURVY_TOOLCHAIN_ROOT:-$HOME/.cache/aurvy-toolchain}"
OUT_DIR="${OUT_DIR:-out}"
DIST_DIR="${DIST_DIR:-dist}"
ANYKERNEL_DIR="${ANYKERNEL_DIR:-AnyKernel3}"
ANYKERNEL_REPO="${ANYKERNEL_REPO:-https://github.com/osm0sis/AnyKernel3.git}"
TARGET_ARCH="arm64"
LOCAL_VERSION="${LOCAL_VERSION:--android12-9-AurvyKernel}"
LTO_MODE="${LTO_MODE:-thin}" # thin | full | none
JOBS="${JOBS:-$(nproc --all)}"
USE_CCACHE="${USE_CCACHE:-1}"
DO_CLEAN=0
SKIP_KMI=0
SKIP_ZIP=0
PACKAGE_ONLY=0
GAMING_PACK_ONLY=0
VERSION_TAG="${VERSION_TAG:-}"
TIMEZONE="${TZ:-Asia/Jakarta}"
KBUILD_USER="${KBUILD_BUILD_USER:-aurvy}"
KBUILD_HOST="${KBUILD_BUILD_HOST:-AurvyKernel}"

# --- Logging ---------------------------------------------------------------
log_info() { printf '\033[0;32m[INFO]\033[0m %s\n' "$1"; }
log_warn() { printf '\033[1;33m[WARN]\033[0m %s\n' "$1"; }
log_err()  { printf '\033[0;31m[ERROR]\033[0m %s\n' "$1" >&2; }

usage() {
    cat <<'EOF'
Usage: ./build.sh [OPTIONS]

Build AurvyKernel (Android 12 GKI 5.10, arm64, KMI-compatible) and package an
AnyKernel3 flashable zip.

Options:
  --localversion <str>   Kernel LOCALVERSION suffix (default: -android12-9-AurvyKernel)
  --lto <thin|full|none> LTO mode (default: thin)
  --toolchain <mode>     auto | system | download | /path/to/llvm (default: auto)
  --llvm-version <ver>   Kernel.org LLVM version when downloading (default: 23.1.3)
  -j, --jobs <N>         Parallel build jobs (default: nproc)
  --out <dir>            Kbuild output directory (default: out)
  --dist <dir>           Output artifact directory (default: dist)
  --version-tag <tag>    Optional tag suffix for AnyKernel3 zip filename
  --clean                Remove output directory before configuring
  --no-ccache            Disable ccache even if installed
  --skip-kmi             Skip GKI KMI CRC verification
  --skip-zip             Build Image only, skip AnyKernel3 zip packaging
  --package-only         Package an existing out/arch/arm64/boot/Image into zip
  --gaming-pack-only     Package only the Magisk/KernelSU Gaming & Stability Pack zip
  -h, --help             Show this help message

Examples:
  ./build.sh
  ./build.sh --lto none -j 6 --skip-zip
  ./build.sh --toolchain download --lto full --version-tag r1
EOF
}

parse_args() {
    while (( $# > 0 )); do
        case "$1" in
            --localversion)
                LOCAL_VERSION="${2:?--localversion requires a value}"
                shift 2
                ;;
            --lto)
                LTO_MODE="${2:?--lto requires a value}"
                shift 2
                ;;
            --toolchain)
                TOOLCHAIN_MODE="${2:?--toolchain requires a value}"
                shift 2
                ;;
            --llvm-version)
                LLVM_VERSION="${2:?--llvm-version requires a value}"
                shift 2
                ;;
            -j|--jobs)
                JOBS="${2:?--jobs requires a value}"
                shift 2
                ;;
            --out)
                OUT_DIR="${2:?--out requires a value}"
                shift 2
                ;;
            --dist)
                DIST_DIR="${2:?--dist requires a value}"
                shift 2
                ;;
            --version-tag)
                VERSION_TAG="${2:?--version-tag requires a value}"
                shift 2
                ;;
            --clean)
                DO_CLEAN=1
                shift
                ;;
            --no-ccache)
                USE_CCACHE=0
                shift
                ;;
            --skip-kmi)
                SKIP_KMI=1
                shift
                ;;
            --skip-zip)
                SKIP_ZIP=1
                shift
                ;;
            --package-only)
                PACKAGE_ONLY=1
                shift
                ;;
            --gaming-pack-only)
                GAMING_PACK_ONLY=1
                shift
                ;;
            -h|--help)
                usage
                exit 0
                ;;
            *)
                log_err "Unknown option: $1"
                usage >&2
                exit 2
                ;;
        esac
    done

    case "$LTO_MODE" in
        thin|full|none) ;;
        *)
            log_err "Invalid --lto value: '$LTO_MODE' (expected: thin, full, or none)"
            exit 2
            ;;
    esac
}

# --- Dependency Checks -----------------------------------------------------
check_host_deps() {
    local -a required=(make bison flex perl python3 bc tar xz git)
    (( SKIP_ZIP == 0 )) && required+=(zip)

    local -a missing=()
    local cmd
    for cmd in "${required[@]}"; do
        command -v "$cmd" >/dev/null 2>&1 || missing+=("$cmd")
    done

    if (( ${#missing[@]} > 0 )); then
        log_err "Missing required host tool(s): ${missing[*]}"
        log_info "On Arch / CachyOS:  sudo pacman -S --needed ${missing[*]} clang lld llvm ccache"
        log_info "On Ubuntu / Debian: sudo apt-get install -y build-essential bc bison flex libelf-dev libssl-dev python3 zip xz-utils git ccache"
        exit 1
    fi
}

# --- Toolchain Setup -------------------------------------------------------
clang_major_version() {
    local clang_bin=$1
    "$clang_bin" --version 2>/dev/null | sed -nE 's/.*version ([0-9]+)\..*/\1/p' | head -n 1
}

has_llvm_binutils() {
    local prefix=${1:-}
    local tool
    for tool in clang ld.lld llvm-ar llvm-nm llvm-objcopy llvm-objdump llvm-strip; do
        if [[ -n "$prefix" ]]; then
            [[ -x "$prefix/$tool" ]] || return 1
        else
            command -v "$tool" >/dev/null 2>&1 || return 1
        fi
    done
    return 0
}

fetch_kernel_org_llvm() {
    local llvm_major="${LLVM_VERSION%%.*}"
    local dest="$TOOLCHAIN_ROOT/clang-${LLVM_VERSION}"
    local url="https://mirrors.edge.kernel.org/pub/tools/llvm/files/llvm-${LLVM_VERSION}-${LLVM_ARCH}.tar.xz"

    if has_llvm_binutils "$dest/bin"; then
        log_info "Using cached kernel.org LLVM ${LLVM_VERSION} at $dest"
        export PATH="$dest/bin:$PATH"
        return 0
    fi

    log_info "Downloading kernel.org LLVM ${LLVM_VERSION} (${LLVM_ARCH})..."
    mkdir -p "$dest"
    local tmp_tar
    tmp_tar=$(mktemp)
    trap 'rm -f "${tmp_tar:-}"' RETURN

    if command -v curl >/dev/null 2>&1; then
        curl -fL --retry 3 "$url" -o "$tmp_tar"
    elif command -v wget >/dev/null 2>&1; then
        wget -qO "$tmp_tar" "$url"
    else
        log_err "Neither curl nor wget is available to download LLVM toolchain."
        exit 1
    fi

    log_info "Extracting LLVM ${LLVM_VERSION} to $dest..."
    tar -xJf "$tmp_tar" -C "$dest" --strip-components=1
    rm -f "$tmp_tar"
    trap - RETURN

    if ! has_llvm_binutils "$dest/bin"; then
        log_err "Extracted toolchain at $dest/bin is incomplete."
        exit 1
    fi
    export PATH="$dest/bin:$PATH"
}

setup_toolchain() {
    case "$TOOLCHAIN_MODE" in
        system)
            if ! has_llvm_binutils; then
                log_err "System LLVM toolchain incomplete (need clang, ld.lld, llvm-ar, llvm-nm, llvm-objcopy, llvm-objdump, llvm-strip)."
                exit 1
            fi
            log_info "Using system LLVM: $(clang --version | head -n 1)"
            ;;
        download)
            fetch_kernel_org_llvm
            log_info "Active LLVM: $(clang --version | head -n 1)"
            ;;
        auto)
            if has_llvm_binutils; then
                local maj
                maj=$(clang_major_version clang || echo 0)
                if (( maj >= 18 )); then
                    log_info "Using system LLVM (v${maj}): $(clang --version | head -n 1)"
                    return 0
                fi
                log_warn "System clang is v${maj} (<18); downloading kernel.org LLVM ${LLVM_VERSION}..."
            else
                log_info "System LLVM tools not found; downloading kernel.org LLVM ${LLVM_VERSION}..."
            fi
            fetch_kernel_org_llvm
            log_info "Active LLVM: $(clang --version | head -n 1)"
            ;;
        *)
            local custom_bin="$TOOLCHAIN_MODE"
            [[ -d "$custom_bin/bin" ]] && custom_bin="$custom_bin/bin"
            if ! has_llvm_binutils "$custom_bin"; then
                log_err "Custom toolchain path '$custom_bin' does not contain required LLVM binaries."
                exit 1
            fi
            export PATH="$custom_bin:$PATH"
            log_info "Using custom LLVM from $custom_bin: $(clang --version | head -n 1)"
            ;;
    esac
}

# --- Kernel Build ----------------------------------------------------------
build_make_args() {
    MAKE_ARGS=(
        "O=$OUT_DIR"
        "ARCH=$TARGET_ARCH"
        "LLVM=1"
        "LLVM_IAS=1"
        "LOCALVERSION=$LOCAL_VERSION"
        "KBUILD_BUILD_USER=$KBUILD_USER"
        "KBUILD_BUILD_HOST=$KBUILD_HOST"
    )
    if (( USE_CCACHE == 0 )) || ! command -v ccache >/dev/null 2>&1; then
        MAKE_ARGS+=("CCACHE=")
    else
        export CCACHE_SLOPPINESS="${CCACHE_SLOPPINESS:-time_macros}"
        log_info "ccache enabled (cache dir: $(ccache -k cache_dir 2>/dev/null || echo default))"
    fi
}

configure_kernel() {
    if (( DO_CLEAN == 1 )) && [[ -d "$OUT_DIR" ]]; then
        log_info "Cleaning $OUT_DIR..."
        rm -rf "$OUT_DIR"
    fi

    mkdir -p "$OUT_DIR"

    local short_sha
    short_sha=$(git rev-parse --short=8 HEAD 2>/dev/null || echo "unknown")
    printf '%s' "-g${short_sha}" > .scmversion

    log_info "Configuring kernel: gki_defconfig + aurvy.config (LTO=${LTO_MODE})..."
    make "${MAKE_ARGS[@]}" gki_defconfig aurvy.config

    case "$LTO_MODE" in
        thin)
            scripts/config --file "$OUT_DIR/.config" \
                -e LTO_CLANG -e LTO_CLANG_THIN -d LTO_NONE -d LTO_CLANG_FULL
            ;;
        full)
            scripts/config --file "$OUT_DIR/.config" \
                -e LTO_CLANG -e LTO_CLANG_FULL -d LTO_NONE -d LTO_CLANG_THIN
            ;;
        none)
            scripts/config --file "$OUT_DIR/.config" \
                -e LTO_NONE -d LTO_CLANG -d LTO_CLANG_THIN -d LTO_CLANG_FULL
            ;;
    esac

    make "${MAKE_ARGS[@]}" olddefconfig savedefconfig
}

compile_kernel() {
    log_info "Building arm64 Image with -j${JOBS} (LTO=${LTO_MODE}, LOCALVERSION=${LOCAL_VERSION})..."
    export TZ="$TIMEZONE"
    make -j"$JOBS" "${MAKE_ARGS[@]}" Image
}

get_uts_release() {
    local f="$OUT_DIR/include/generated/utsrelease.h"
    if [[ -f "$f" ]]; then
        awk -F'"' '/^#define[[:space:]]+UTS_RELEASE[[:space:]]+/{print $2; exit}' "$f"
    fi
}

# --- KMI Verification ------------------------------------------------------
verify_kmi() {
    if (( SKIP_KMI == 1 )); then
        log_warn "Skipping KMI verification (--skip-kmi)."
        return 0
    fi

    local abi_xml="android/abi_gki_aarch64.xml"
    local symvers="$OUT_DIR/vmlinux.symvers"
    if [[ ! -f "$abi_xml" || ! -f "$symvers" ]]; then
        log_err "Cannot verify KMI: missing $abi_xml or $symvers"
        exit 1
    fi

    log_info "Verifying Android 12 GKI KMI symbol CRCs against $abi_xml..."
    if [[ -f KMI_function_symbols_test.py ]] && python3 -c "import lxml, rich" >/dev/null 2>&1; then
        python3 KMI_function_symbols_test.py "$abi_xml" "$symvers"
    else
        log_info "Using built-in Python stdlib KMI verifier..."
        python3 - "$abi_xml" "$symvers" <<'PY'
import itertools
import sys
import xml.etree.ElementTree as ET

abi_xml, symvers_path = sys.argv[1], sys.argv[2]
root = ET.parse(abi_xml).getroot()
abi_syms = {
    el.get("name"): int(el.get("crc"), 16)
    for el in itertools.chain(
        root.findall(".//elf-function-symbols/elf-symbol"),
        root.findall(".//elf-variable-symbols/elf-symbol"),
    )
}
with open(symvers_path, "r", encoding="utf-8") as f:
    built_syms = {
        parts[1]: int(parts[0], 16)
        for line in f
        if len(parts := line.split()) >= 2
    }

missing = sorted(abi_syms.keys() - built_syms.keys())
if missing:
    print(f"Warning: {len(missing)} ABI symbol(s) missing from vmlinux.symvers (first 10):")
    for sym in missing[:10]:
        print(" -", sym)

mismatches = sorted(
    (sym, abi_syms[sym], built_syms[sym])
    for sym in (abi_syms.keys() & built_syms.keys())
    if abi_syms[sym] != built_syms[sym]
)
if not mismatches:
    print(f"KMI OK: 0 CRC mismatches across {len(abi_syms & built_syms)} checked symbols.")
    sys.exit(0)

print(f"ERROR: Found {len(mismatches)} KMI symbol CRC mismatch(es)!")
for sym, expected, actual in mismatches[:30]:
    print(f"  {sym}: expected 0x{expected:08x}, got 0x{actual:08x}")
sys.exit(1)
PY
    fi
}

# --- AnyKernel3 Packaging --------------------------------------------------
package_anykernel() {
    if (( SKIP_ZIP == 1 )); then
        log_info "Skipping AnyKernel3 zip packaging (--skip-zip)."
        return 0
    fi

    local image_path="$OUT_DIR/arch/arm64/boot/Image"
    if [[ ! -f "$image_path" ]]; then
        log_err "Kernel image not found at $image_path"
        exit 1
    fi

    if [[ ! -d "$ANYKERNEL_DIR/tools" ]]; then
        log_info "Cloning AnyKernel3 from $ANYKERNEL_REPO..."
        rm -rf "$ANYKERNEL_DIR"
        git clone --depth=1 "$ANYKERNEL_REPO" "$ANYKERNEL_DIR"
    fi

    local uts_release
    uts_release=$(get_uts_release)
    [[ -n "$uts_release" ]] || uts_release="5.10-AurvyKernel"

    local kver_base="${uts_release%%-*}"
    local short_sha
    short_sha=$(git rev-parse --short=8 HEAD 2>/dev/null || echo "nogit")
    local date_tag
    date_tag=$(TZ="$TIMEZONE" date +"%Y%m%d")

    local zip_name="AurvyKernel-${kver_base}"
    [[ -n "$VERSION_TAG" ]] && zip_name="${zip_name}-${VERSION_TAG}"
    zip_name="${zip_name}-${LTO_MODE}-${date_tag}-${short_sha}.zip"

    mkdir -p "$DIST_DIR"
    local dist_abs
    dist_abs="$(cd "$DIST_DIR" && pwd)"
    local stage_dir
    stage_dir=$(mktemp -d)
    trap 'rm -rf "${stage_dir:-}"' RETURN

    cp -a "$ANYKERNEL_DIR/." "$stage_dir/"
    rm -rf "$stage_dir/.git" "$stage_dir/.gitignore" "$stage_dir/README.md"

    cp -f "$SCRIPT_DIR/anykernel/anykernel.sh" "$stage_dir/anykernel.sh"
    [[ -f "$SCRIPT_DIR/anykernel/banner" ]] && cp -f "$SCRIPT_DIR/anykernel/banner" "$stage_dir/banner"
    cp -f "$image_path" "$stage_dir/Image"

    # Inject exact built kernel release string into AnyKernel3 banner/string
    local escaped_uts="${uts_release//&/\\&}"
    escaped_uts="${escaped_uts//\//\\/}"
    sed -i "s/^kernel\.string=.*/kernel.string=AurvyKernel (${escaped_uts})/" "$stage_dir/anykernel.sh"

    local zip_path="$dist_abs/$zip_name"
    rm -f "$zip_path"
    (
        cd "$stage_dir"
        zip -r9 -q "$zip_path" .
    )

    cp -f "$image_path" "$DIST_DIR/Image"
    [[ -f "$OUT_DIR/defconfig" ]] && cp -f "$OUT_DIR/defconfig" "$DIST_DIR/defconfig"
    printf '%s\n' "$uts_release" > "$DIST_DIR/utsrelease.txt"

    (
        cd "$DIST_DIR"
        sha256sum "$zip_name" Image > "${zip_name}.sha256"
    )

    cat > "$DIST_DIR/BUILD_INFO.txt" <<EOF
Kernel Release : $uts_release
Base Source    : ramabondanp/android_kernel_common-5.10 (android12-5.10)
Commit         : $(git rev-parse HEAD 2>/dev/null || echo unknown)
LTO Mode       : $LTO_MODE
Compiler       : $(clang --version 2>/dev/null | head -n 1 || echo unknown)
Built At       : $(TZ="$TIMEZONE" date "+%Y-%m-%d %H:%M:%S %Z")
AnyKernel3 Zip : $zip_name
EOF

    rm -rf "$stage_dir"
    trap - RETURN

    log_info "Packaged AnyKernel3 zip: $DIST_DIR/$zip_name ($(du -h "$zip_path" | cut -f1))"
    log_info "Checksum file:           $DIST_DIR/${zip_name}.sha256"
}

package_gaming_pack() {
    local mod_src="$SCRIPT_DIR/packages/aurvy-gaming-module"
    if [[ ! -d "$mod_src" ]]; then
        log_warn "Gaming module source not found at $mod_src; skipping."
        return 0
    fi

    local short_sha
    short_sha=$(git rev-parse --short=8 HEAD 2>/dev/null || echo "nogit")
    local date_tag
    date_tag=$(TZ="$TIMEZONE" date +"%Y%m%d")

    local pack_name="AurvyKernel-Gaming-Pack"
    [[ -n "$VERSION_TAG" ]] && pack_name="${pack_name}-${VERSION_TAG}"
    pack_name="${pack_name}-${date_tag}-${short_sha}.zip"

    mkdir -p "$DIST_DIR"
    local dist_abs
    dist_abs="$(cd "$DIST_DIR" && pwd)"
    local stage_dir
    stage_dir=$(mktemp -d)
    trap 'rm -rf "${stage_dir:-}"' RETURN

    cp -a "$mod_src/." "$stage_dir/"
    chmod 0755 "$stage_dir/service.sh" "$stage_dir/uninstall.sh" "$stage_dir/system/bin/aurvy-tune"

    local pack_path="$dist_abs/$pack_name"
    rm -f "$pack_path"
    (
        cd "$stage_dir"
        zip -r9 -q "$pack_path" .
    )

    (
        cd "$DIST_DIR"
        sha256sum "$pack_name" > "${pack_name}.sha256"
    )

    if [[ -f "$DIST_DIR/BUILD_INFO.txt" ]]; then
        printf 'Gaming Pack Zip: %s\n' "$pack_name" >> "$DIST_DIR/BUILD_INFO.txt"
    fi

    rm -rf "$stage_dir"
    trap - RETURN

    log_info "Packaged Gaming Pack zip: $DIST_DIR/$pack_name ($(du -h "$pack_path" | cut -f1))"
}

# --- Main ------------------------------------------------------------------
main() {
    parse_args "$@"

    local t0=$SECONDS
    if (( GAMING_PACK_ONLY == 1 )); then
        command -v zip >/dev/null 2>&1 || { log_err "Missing 'zip' for packaging."; exit 1; }
        package_gaming_pack
        exit 0
    fi

    if (( PACKAGE_ONLY == 1 )); then
        command -v zip >/dev/null 2>&1 || { log_err "Missing 'zip' for packaging."; exit 1; }
        package_anykernel
        package_gaming_pack
        exit 0
    fi

    check_host_deps
    setup_toolchain
    build_make_args
    configure_kernel
    compile_kernel

    local uts_release
    uts_release=$(get_uts_release)
    [[ -n "$uts_release" ]] && log_info "Built kernel release: $uts_release"

    verify_kmi
    package_anykernel
    package_gaming_pack

    local elapsed=$((SECONDS - t0))
    log_info "Done in $((elapsed / 60))m $((elapsed % 60))s."
}

main "$@"
