#!/bin/bash
# Build nx-expctl.arm ON the remote build machine (zui@192.168.1.119).
# Never run this on the camera or compile locally on Windows.
#
# Usage (after pushing src/nx-expctl.c and this script to the build machine):
#   bash /home/zui/nx300build/nx-expctl-draft/build_remote.sh
#
# Optional env:
#   SRC=/path/to/nx-expctl.c  OUT=/path/to/nx-expctl.arm
set -euo pipefail

BASE=/home/zui/nx300build
WORK=${WORK:-$BASE/nx-expctl-draft}
SRC=${SRC:-$WORK/nx-expctl.c}
OUT=${OUT:-$WORK/nx-expctl.arm}

[ -x "$BASE/nxbuild.sh" ] || { echo "missing $BASE/nxbuild.sh" >&2; exit 1; }
[ -f "$SRC" ] || { echo "missing source: $SRC" >&2; exit 1; }

mkdir -p "$(dirname "$OUT")"
echo "--- source: $SRC ($(stat -c%s "$SRC") bytes)"
echo "--- out:    $OUT"
bash "$BASE/nxbuild.sh" "$OUT" "$SRC"

sha256sum "$SRC" "$OUT"
echo "--- done. Upload ONLY on explicit approval, to a NEW camera directory such as /mnt/mmc/nx-expctl/."
