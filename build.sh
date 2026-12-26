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
VARIANT="${VARIANT:-both}" # vanilla | bakasu | both
PROFILE="${PROFILE:-prod}" # prod | dev
LOCAL_VERSION="${LOCAL_VERSION:-}"
LOCAL_VERSION_DEFAULT="-AurvyKernelGoBrrrr"
BUILD_ID="${BUILD_ID:-}"
LTO_MODE="${LTO_MODE:-thin}" # thin | full | none
JOBS="${JOBS:-$(nproc --all)}"
USE_CCACHE="${USE_CCACHE:-1}"
DO_CLEAN=0
SKIP_KMI=0
SKIP_ZIP=0
PACKAGE_ONLY=0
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
  --variant <mode>       vanilla | bakasu | both (default: both)
                         vanilla : Clean GKI kernel (patch with Magisk/KSU/BakaSU LKM/APatch)
                         bakasu  : BakaSU + SUSFS v2.4.0 built-in root (flash & use directly)
                         both    : Build and package both Vanilla and BakaSU variants
  --profile <prod|dev>   Build profile: prod (KMI-safe, default) or dev (DWARF + KUnit)
  --localversion <str>   Base LOCALVERSION suffix (default: -AurvyKernelGoBrrrr)
  --build-id <id>        Optional build ID suffix (default: random 8-char hex per build)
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
  -h, --help             Show this help message

Examples:
  ./build.sh
  ./build.sh --variant vanilla
  ./build.sh --variant bakasu
  ./build.sh --variant both --lto thin --version-tag r1
  ./build.sh --variant vanilla --lto none -j 6 --skip-zip
EOF
}

parse_args() {
    while (( $# > 0 )); do
        case "$1" in
            --variant)
                VARIANT="${2:?--variant requires a value}"
                shift 2
                ;;
            --profile)
                PROFILE="${2:?--profile requires a value}"
                shift 2
                ;;
            --localversion)
                LOCAL_VERSION="${2:?--localversion requires a value}"
                shift 2
                ;;
            --build-id)
                BUILD_ID="${2:?--build-id requires a value}"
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

    case "$VARIANT" in
        vanilla|bakasu|both|all)
            [[ "$VARIANT" == "all" ]] && VARIANT="both"
            ;;
        *)
            log_err "Invalid --variant value: '$VARIANT' (expected: vanilla, bakasu, or both)"
            exit 2
            ;;
    esac

    case "$PROFILE" in
        prod|dev) ;;
        *)
            log_err "Invalid --profile value: '$PROFILE' (expected: prod or dev)"
            exit 2
            ;;
    esac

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

# --- Variant Helpers -------------------------------------------------------
variant_label() {
    case "$1" in
        vanilla) echo "Vanilla" ;;
        bakasu)  echo "BakaSU" ;;
        *)       log_err "Unknown variant: $1"; exit 2 ;;
    esac
}

variant_banner() {
    case "$1" in
        vanilla) echo "Vanilla (Root-Patchable)" ;;
        bakasu)  echo "BakaSU + SUSFS v2.4.0" ;;
        *)       echo "$1" ;;
    esac
}

variant_localversion() {
    echo "${LOCAL_VERSION:-$LOCAL_VERSION_DEFAULT}"
}

generate_build_id() {
    if [[ -n "$BUILD_ID" ]]; then
        echo "$BUILD_ID"
    else
        python3 -c 'import secrets; print(secrets.token_hex(4))'
    fi
}

# --- Kernel Build ----------------------------------------------------------
build_make_args() {
    local out_dir=$1
    local local_ver=$2
    MAKE_ARGS=(
        "O=$out_dir"
        "ARCH=$TARGET_ARCH"
        "LLVM=1"
        "LLVM_IAS=1"
        "LOCALVERSION=$local_ver"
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
    local v=$1
    local out_dir=$2
    local build_id=$3

    if (( DO_CLEAN == 1 )) && [[ -d "$out_dir" ]]; then
        log_info "Cleaning $out_dir..."
        rm -rf "$out_dir"
    fi

    mkdir -p "$out_dir"

    if [[ -f .gitmodules ]] && grep -q 'KernelSU' .gitmodules && [[ ! -f KernelSU/kernel/Kconfig ]]; then
        log_info "Initializing BakaSU (KernelSU) git submodule..."
        git submodule update --init KernelSU
    fi
    if [[ -d KernelSU/kernel && ! -e drivers/kernelsu ]]; then
        ln -sfn ../KernelSU/kernel drivers/kernelsu
    fi

    printf '%s' "-${build_id}" > .scmversion

    local -a config_targets=(gki_defconfig aurvy.config)
    if [[ "$PROFILE" == "dev" ]]; then
        config_targets+=(aurvy_dev.config)
    else
        config_targets+=(aurvy_prod.config)
    fi
    if [[ "$v" == "bakasu" ]]; then
        config_targets+=(bakasu.config)
    fi

    log_info "Configuring $(variant_label "$v") kernel [${PROFILE}]: ${config_targets[*]} (LTO=${LTO_MODE})..."
    make "${MAKE_ARGS[@]}" "${config_targets[@]}"

    if [[ "$v" == "vanilla" ]]; then
        scripts/config --file "$out_dir/.config" -d KSU
    fi

    case "$PROFILE" in
        prod|dev) ;;
        *)
            log_err "Invalid --profile value: '$PROFILE' (expected: prod or dev)"
            exit 2
            ;;
    esac

    case "$LTO_MODE" in
        thin)
            scripts/config --file "$out_dir/.config" \
                -e LTO_CLANG -e LTO_CLANG_THIN -d LTO_NONE -d LTO_CLANG_FULL
            ;;
        full)
            scripts/config --file "$out_dir/.config" \
                -e LTO_CLANG -e LTO_CLANG_FULL -d LTO_NONE -d LTO_CLANG_THIN
            ;;
        none)
            scripts/config --file "$out_dir/.config" \
                -e LTO_NONE -d LTO_CLANG -d LTO_CLANG_THIN -d LTO_CLANG_FULL
            ;;
    esac

    make "${MAKE_ARGS[@]}" olddefconfig savedefconfig

    if [[ "$v" == "vanilla" ]]; then
        if grep -q '^CONFIG_KSU=' "$out_dir/.config" || grep -q '^CONFIG_KSU_SUSFS=' "$out_dir/.config"; then
            log_err "Vanilla build error: CONFIG_KSU or CONFIG_KSU_SUSFS is still enabled in $out_dir/.config!"
            exit 1
        fi
        log_info "Verified Vanilla config: CONFIG_KSU & CONFIG_KSU_SUSFS disabled (clean root-patchable GKI)."
    else
        if ! grep -q '^CONFIG_KSU=y$' "$out_dir/.config" || ! grep -q '^CONFIG_KSU_SUSFS=y$' "$out_dir/.config"; then
            log_err "BakaSU build error: CONFIG_KSU / CONFIG_KSU_SUSFS missing in $out_dir/.config!"
            exit 1
        fi
        log_info "Verified BakaSU config: CONFIG_KSU=y with SUSFS v2.4.0 inline hooks."
    fi
}

compile_kernel() {
    local v=$1
    local local_ver=$2
    log_info "Building $(variant_label "$v") arm64 Image with -j${JOBS} (LTO=${LTO_MODE}, LOCALVERSION=${local_ver})..."
    export TZ="$TIMEZONE"
    make -j"$JOBS" "${MAKE_ARGS[@]}" Image
}

get_uts_release() {
    local out_dir=$1
    local f="$out_dir/include/generated/utsrelease.h"
    if [[ -f "$f" ]]; then
        awk -F'"' '/^#define[[:space:]]+UTS_RELEASE[[:space:]]+/{print $2; exit}' "$f"
    fi
}

# --- KMI Verification ------------------------------------------------------
verify_kmi() {
    local out_dir=$1
    if (( SKIP_KMI == 1 )); then
        log_warn "Skipping KMI verification (--skip-kmi)."
        return 0
    fi
    if [[ "$PROFILE" == "dev" ]]; then
        log_warn "Skipping strict KMI freeze check in --profile dev (CONFIG_KUNIT=y extends struct task_struct)."
        return 0
    fi

    local abi_xml="android/abi_gki_aarch64.xml"
    local symvers="$out_dir/vmlinux.symvers"
    local kmi_gate="${KMI_GATE_FILE:-tools/aurvy/kmi_gate_x6882.json}"
    if [[ ! -f "$abi_xml" || ! -f "$symvers" || ! -f "$kmi_gate" ]]; then
        log_err "Cannot verify KMI: missing $abi_xml, $symvers, or $kmi_gate"
        exit 1
    fi

    log_info "Verifying strict X6882 GKI KMI gate ($kmi_gate) against $abi_xml and $symvers..."
    python3 - "$abi_xml" "$symvers" "$kmi_gate" <<'PY'
import itertools
import json
import sys
import xml.etree.ElementTree as ET


def parse_crc(value):
    if isinstance(value, bool):
        raise ValueError("unexpected boolean CRC")
    if isinstance(value, int):
        return value & 0xFFFFFFFF
    if isinstance(value, str):
        text = value.strip()
        if not text:
            raise ValueError("empty CRC string")
        try:
            return int(text, 0) & 0xFFFFFFFF
        except ValueError:
            return int(text, 16) & 0xFFFFFFFF
    raise ValueError(f"unsupported CRC value: {value!r}")


def crc_entry(value):
    if isinstance(value, dict):
        if "crc" not in value:
            raise ValueError(f"CRC entry missing 'crc': {value!r}")
        return parse_crc(value["crc"])
    return parse_crc(value)


def main():
    abi_xml_path, symvers_path, gate_path = sys.argv[1:4]
    errors = []

    with open(gate_path, "r", encoding="utf-8") as f:
        gate = json.load(f)

    required = {}
    for sym, value in gate.get("required_from_vmlinux", {}).items():
        try:
            required[sym] = crc_entry(value)
        except Exception as exc:
            errors.append(f"gate: bad required_from_vmlinux entry for {sym}: {exc}")

    vendor_exports = gate.get("vendor_exports", {})
    if not isinstance(vendor_exports, dict):
        errors.append("gate: vendor_exports must be an object")
        vendor_exports = {}

    vendor_export_crcs = {}
    for sym, value in gate.get("vendor_export_crcs", {}).items():
        try:
            vendor_export_crcs[sym] = crc_entry(value)
        except Exception as exc:
            errors.append(f"gate: bad vendor_export_crcs entry for {sym}: {exc}")
    for sym in vendor_exports:
        if sym not in vendor_export_crcs:
            errors.append(f"gate: vendor export {sym} has no CRC entry")

    weak_allowlist = gate.get("weak_allowlist", {})
    if isinstance(weak_allowlist, dict):
        weak = set(weak_allowlist)
    elif isinstance(weak_allowlist, list):
        weak = set(weak_allowlist)
    else:
        errors.append("gate: weak_allowlist must be an object or list")
        weak = set()

    for sym in sorted(weak):
        if sym not in required:
            errors.append(f"gate: weak-allowlisted {sym} is not in required_from_vmlinux")
        entry = weak_allowlist.get(sym) if isinstance(weak_allowlist, dict) else None
        if isinstance(entry, dict) and "crc" in entry:
            try:
                if parse_crc(entry["crc"]) != required[sym]:
                    errors.append(
                        f"gate: weak-allowlisted {sym} CRC differs between weak_allowlist and required_from_vmlinux"
                    )
            except Exception as exc:
                errors.append(f"gate: bad weak_allowlist CRC for {sym}: {exc}")

    dual = sorted(set(required) & set(vendor_exports))
    if dual:
        errors.append(
            f"gate: {len(dual)} symbol(s) both required from vmlinux and exported by vendor modules: "
            f"{', '.join(dual[:10])}"
        )

    try:
        expected_ml = parse_crc(gate.get("module_layout_crc"))
    except Exception as exc:
        errors.append(f"gate: bad module_layout_crc: {exc}")
        expected_ml = None

    key_exports = {}
    for sym, value in gate.get("key_exports", {}).items():
        try:
            key_exports[sym] = crc_entry(value)
        except Exception as exc:
            errors.append(f"gate: bad key_exports entry for {sym}: {exc}")

    for sym in ("module_layout", "__stack_chk_guard", "__stack_chk_fail", "__cfi_slowpath"):
        if sym not in key_exports:
            errors.append(f"gate: key_exports missing {sym}")
    if expected_ml is not None:
        if "module_layout" in required and required["module_layout"] != expected_ml:
            errors.append("gate: module_layout_crc differs from required_from_vmlinux entry")
        if "module_layout" in key_exports and key_exports["module_layout"] != expected_ml:
            errors.append("gate: module_layout_crc differs from key_exports entry")

    root = ET.parse(abi_xml_path).getroot()
    abi = {}
    for el in itertools.chain(
        root.findall(".//elf-function-symbols/elf-symbol"),
        root.findall(".//elf-variable-symbols/elf-symbol"),
    ):
        abi[el.get("name")] = int(el.get("crc"), 16)

    built = {}
    malformed = []
    with open(symvers_path, "r", encoding="utf-8") as f:
        for lineno, line in enumerate(f, 1):
            parts = line.split()
            if len(parts) < 2:
                continue
            try:
                crc = int(parts[0], 16)
            except ValueError:
                malformed.append((lineno, line.rstrip()))
                continue
            built[parts[1]] = crc
    if malformed:
        errors.append(
            f"vmlinux.symvers: {len(malformed)} malformed line(s), first: {malformed[0][0]}: {malformed[0][1]!r}"
        )

    print(f"KMI gate: {gate_path} (schema {gate.get('schema', 'unknown')})")
    print(f"vmlinux.symvers: {len(built)} exported symbols; ABI XML: {len(abi)} symbols")

    for sym in sorted(key_exports):
        want = key_exports[sym]
        got = built.get(sym)
        if got is None:
            errors.append(f"key export {sym} missing from vmlinux.symvers (want 0x{want:08x})")
        elif got != want:
            errors.append(f"key export {sym} CRC mismatch: got 0x{got:08x}, want 0x{want:08x}")

    req_missing = []
    req_mismatch = []
    weak_missing = []
    for sym, want in required.items():
        got = built.get(sym)
        if got is None:
            if sym in weak:
                weak_missing.append(sym)
            else:
                req_missing.append(sym)
        elif got != want:
            req_mismatch.append((sym, want, got))
    if req_missing:
        errors.append(
            f"{len(req_missing)} required symbol(s) missing from vmlinux.symvers: "
            f"{', '.join(req_missing[:15])}"
        )
    if req_mismatch:
        detail = "; ".join(
            f"{sym}: got 0x{got:08x}, want 0x{want:08x}" for sym, want, got in req_mismatch[:15]
        )
        errors.append(f"{len(req_mismatch)} required symbol CRC mismatch(es): {detail}")

    abi_missing = sorted(set(abi) - set(built))
    if abi_missing:
        errors.append(
            f"{len(abi_missing)} ABI XML symbol(s) missing from vmlinux.symvers: "
            f"{', '.join(abi_missing[:15])}"
        )
    abi_mismatch = sorted(
        (sym, abi[sym], built[sym])
        for sym in (set(abi) & set(built))
        if abi[sym] != built[sym]
    )
    if abi_mismatch:
        detail = "; ".join(
            f"{sym}: got 0x{got:08x}, want 0x{want:08x}" for sym, want, got in abi_mismatch[:15]
        )
        errors.append(f"{len(abi_mismatch)} ABI XML CRC mismatch(es): {detail}")

    # Stock vendor modules export symbols their peers import. find_symbol() in
    # kernel/module.c prefers vmlinux exports, so any built vmlinux export with
    # the same name but a different CRC would break those stock modules.
    vendor_overlap = sorted(set(vendor_exports) & set(built))
    vendor_collisions = []
    for sym in vendor_overlap:
        expected_vendor = vendor_export_crcs.get(sym)
        if expected_vendor is not None and built[sym] != expected_vendor:
            vendor_collisions.append((sym, expected_vendor, built[sym]))
    if vendor_collisions:
        detail = "; ".join(
            f"{sym}: vmlinux 0x{got:08x} vs vendor module 0x{want:08x}"
            for sym, want, got in vendor_collisions[:15]
        )
        errors.append(f"{len(vendor_collisions)} vmlinux/vendor export CRC collision(s): {detail}")

    if weak_missing:
        print(f"Weak allowlist unresolved (allowed): {', '.join(sorted(weak_missing))}")

    if errors:
        print(f"KMI FAIL: {len(errors)} violation(s):")
        for err in errors:
            print(f"  - {err}")
        return 1

    if expected_ml is None:
        return 1

    print(
        f"KMI OK: module_layout=0x{built['module_layout']:08x}, "
        f"required {len(required)} (0 missing, 0 CRC mismatches, {len(weak_missing)} weak allowed), "
        f"ABI XML {len(abi)} (0 missing, 0 CRC mismatches), "
        f"vendor exports {len(vendor_exports)} ({len(vendor_overlap)} vmlinux overlap, 0 CRC collisions)."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
PY
}

# --- AnyKernel3 Packaging --------------------------------------------------
package_anykernel() {
    local v=$1
    local out_dir=$2
    local build_id=${3:-}

    if (( SKIP_ZIP == 1 )); then
        log_info "Skipping AnyKernel3 zip packaging (--skip-zip)."
        return 0
    fi

    local image_path="$out_dir/arch/arm64/boot/Image"
    if [[ ! -f "$image_path" ]]; then
        log_err "Kernel image not found at $image_path"
        exit 1
    fi

    if [[ ! -d "$ANYKERNEL_DIR/tools" ]]; then
        log_info "Cloning AnyKernel3 from $ANYKERNEL_REPO..."
        rm -rf "$ANYKERNEL_DIR"
        git clone --depth=1 "$ANYKERNEL_REPO" "$ANYKERNEL_DIR"
    fi

    local v_label
    v_label=$(variant_label "$v")
    local v_banner
    v_banner=$(variant_banner "$v")

    local uts_release
    uts_release=$(get_uts_release "$out_dir")
    [[ -n "$uts_release" ]] || uts_release="5.10-AurvyKernelGoBrrrr-${v_label}"

    local kver_base="${uts_release%%-*}"
    if [[ -z "$build_id" ]]; then
        build_id="${uts_release##*-}"
    fi
    local date_tag
    date_tag=$(TZ="$TIMEZONE" date +"%Y%m%d")

    local zip_name="AurvyKernel-${kver_base}-${v_label}"
    [[ -n "$VERSION_TAG" ]] && zip_name="${zip_name}-${VERSION_TAG}"
    zip_name="${zip_name}-${LTO_MODE}-${date_tag}-${build_id}.zip"

    mkdir -p "$DIST_DIR"
    local dist_abs
    dist_abs="$(cd "$DIST_DIR" && pwd)"
    local stage_dir
    stage_dir=$(mktemp -d)
    trap 'rm -rf "${stage_dir:-}"' RETURN

    cp -a "$ANYKERNEL_DIR/." "$stage_dir/"
    rm -rf "$stage_dir/.git" "$stage_dir/.gitignore" "$stage_dir/README.md"

    cp -f "$SCRIPT_DIR/anykernel/anykernel.sh" "$stage_dir/anykernel.sh"
    local escaped_banner="${v_banner//&/\\&}"
    escaped_banner="${escaped_banner//\//\\/}"
    if [[ -f "$SCRIPT_DIR/anykernel/banner" ]]; then
        cp -f "$SCRIPT_DIR/anykernel/banner" "$stage_dir/banner"
        sed -i "s/@VARIANT@/${escaped_banner}/g" "$stage_dir/banner"
    fi
    cp -f "$image_path" "$stage_dir/Image"

    # Inject exact built kernel release string and variant into AnyKernel3 script
    local escaped_uts="${uts_release//&/\\&}"
    escaped_uts="${escaped_uts//\//\\/}"
    sed -i "s/^kernel\.string=.*/kernel.string=AurvyKernelGoBrrrr ${v_label} (${escaped_uts})/" "$stage_dir/anykernel.sh"
    sed -i "s/@KERNEL_RELEASE@/${escaped_uts}/g; s/@VARIANT@/${escaped_banner}/g" "$stage_dir/anykernel.sh"

    local zip_path="$dist_abs/$zip_name"
    rm -f "$zip_path"
    (
        cd "$stage_dir"
        zip -r9 -q "$zip_path" .
    )

    cp -f "$image_path" "$DIST_DIR/Image-${v_label}"
    [[ -f "$out_dir/defconfig" ]] && cp -f "$out_dir/defconfig" "$DIST_DIR/defconfig-${v_label}"
    printf '%s\n' "$uts_release" > "$DIST_DIR/utsrelease-${v_label}.txt"

    local image_sha
    image_sha=$(sha256sum "$DIST_DIR/Image-${v_label}" | awk '{print $1}')
    (
        cd "$DIST_DIR"
        sha256sum "$zip_name" > "${zip_name}.sha256"
    )

    local root_desc="Vanilla (no built-in root; patchable with Magisk / KernelSU / BakaSU LKM / APatch)"
    if [[ "$v" == "bakasu" ]]; then
        root_desc="BakaSU Built-in + SUSFS v2.4.0 (inline hooks, symbol hiding, multi-manager support)"
    fi

    cat > "$DIST_DIR/BUILD_INFO-${v_label}.txt" <<EOF
Variant        : $v_label
Profile        : $PROFILE
Root Support   : $root_desc
Kernel Release : $uts_release
Build ID       : $build_id
Base Source    : ramabondanp/android_kernel_common-5.10 (android12-5.10)
Commit         : $(git rev-parse HEAD 2>/dev/null || echo unknown)
LTO Mode       : $LTO_MODE
Compiler       : $(clang --version 2>/dev/null | head -n 1 || echo unknown)
Built At       : $(TZ="$TIMEZONE" date "+%Y-%m-%d %H:%M:%S %Z")
AnyKernel3 Zip : $zip_name
Image SHA-256  : $image_sha
EOF

    rm -rf "$stage_dir"
    trap - RETURN

    log_info "Packaged ${v_label} AnyKernel3 zip: $DIST_DIR/$zip_name ($(du -h "$zip_path" | cut -f1))"
    log_info "Checksum file:                    $DIST_DIR/${zip_name}.sha256"
}

build_variant() {
    local v=$1
    local out_dir=$2
    local v_label
    v_label=$(variant_label "$v")
    local local_ver
    local_ver=$(variant_localversion "$v")
    local build_id
    build_id=$(generate_build_id)

    log_info "================================================================"
    log_info "Building AurvyKernel variant: ${v_label} (O=${out_dir}, ID=${build_id})"
    log_info "================================================================"

    build_make_args "$out_dir" "$local_ver"
    configure_kernel "$v" "$out_dir" "$build_id"
    compile_kernel "$v" "$local_ver"

    local uts_release
    uts_release=$(get_uts_release "$out_dir")
    [[ -n "$uts_release" ]] && log_info "Built ${v_label} kernel release: $uts_release"

    verify_kmi "$out_dir"
    package_anykernel "$v" "$out_dir" "$build_id"
}

# --- Main ------------------------------------------------------------------
main() {
    parse_args "$@"

    local -a variants=()
    if [[ "$VARIANT" == "both" ]]; then
        variants=(vanilla bakasu)
    else
        variants=("$VARIANT")
    fi

    local t0=$SECONDS
    if (( PACKAGE_ONLY == 1 )); then
        command -v zip >/dev/null 2>&1 || { log_err "Missing 'zip' for packaging."; exit 1; }
        local v out_for_v
        for v in "${variants[@]}"; do
            if (( ${#variants[@]} > 1 )); then
                out_for_v="${OUT_DIR}/${v}"
            else
                out_for_v="$OUT_DIR"
            fi
            package_anykernel "$v" "$out_for_v"
        done
        exit 0
    fi

    check_host_deps
    setup_toolchain

    local v out_for_v
    for v in "${variants[@]}"; do
        if (( ${#variants[@]} > 1 )); then
            out_for_v="${OUT_DIR}/${v}"
        else
            out_for_v="$OUT_DIR"
        fi
        build_variant "$v" "$out_for_v"
    done

    local elapsed=$((SECONDS - t0))
    log_info "All requested variant(s) (${variants[*]}) finished in $((elapsed / 60))m $((elapsed % 60))s."
}

main "$@"
