#!/usr/bin/env bash
# Package AURVY Kernel Control BakaSU / KernelSU WebUI module zip
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MOD_DIR="$SCRIPT_DIR/module"
OUT_ZIP="${1:-$SCRIPT_DIR/../../dist/AurvyControl-KSU-Module.zip}"

mkdir -p "$(dirname "$OUT_ZIP")"
OUT_ABS="$(cd "$(dirname "$OUT_ZIP")" && pwd)/$(basename "$OUT_ZIP")"
rm -f "$OUT_ABS"

(
    cd "$MOD_DIR"
    zip -r9 -q "$OUT_ABS" module.prop customize.sh service.sh webroot
)

(
    cd "$(dirname "$OUT_ABS")"
    sha256sum "$(basename "$OUT_ABS")" > "$(basename "$OUT_ABS").sha256"
)

echo "Packaged BakaSU/KSU WebUI module: $OUT_ABS ($(du -h "$OUT_ABS" | cut -f1))"
