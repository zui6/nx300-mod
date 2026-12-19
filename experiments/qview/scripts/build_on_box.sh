#!/bin/bash
# Build the QView draft ON the remote build box (zui@192.168.1.119), never on
# the camera and never on the Windows workstation.
#
# 1) From Windows, push this directory to the box:
#      python D:\nx300work\nx300-mod\tools\push.py ^
#          D:\nx300work\out\qview-draft /home/zui/nx300build/qview-draft
# 2) Run this script on the box:
#      python D:\nx300work\nx300-mod\tools\ssh.py -f build_on_box.sh
#    (or: ssh zui@192.168.1.119 'bash /home/zui/nx300build/qview-draft/scripts/build_on_box.sh')
#
# Env overrides:
#   HERE=<draft dir>   ZIG=<zig binary>   LIBC=<camera libc-2.13.so>
#   OUT=<artifact dir> TABLE=<table.d4lut>
set -e
BASE=/home/zui/nx300build
HERE=${HERE:-$BASE/qview-draft}
OUT=${OUT:-$HERE/out}
ZIG=${ZIG:-$BASE/tear-fix/zigwheel/ziglang/zig}
LIBC=${LIBC:-$BASE/sysroot/lib/libc-2.13.so}
TABLE=${TABLE:-$HERE/testdata/table.d4lut}
mkdir -p "$OUT/blob"

echo "== 0. toolchain =="
if [ -x "$ZIG" ]; then
    export PATH="$(dirname "$ZIG"):$PATH"
    echo "zig: $("$ZIG" version)"
else
    echo "WARN: $ZIG missing; build_qview_blob.py will fall back to clang+lld if present" >&2
fi
command -v python3
command -v arm-linux-gnueabi-gcc
python3 -c 'import elftools, capstone; print("pyelftools+capstone ok")'
[ -f "$LIBC" ] || { echo "missing camera libc: $LIBC" >&2; exit 1; }

echo "== 1. RAM blob (freestanding ARM, no libc) =="
python3 "$HERE/blob/build_qview_blob.py" --out "$OUT/blob"

echo "== 2. loader (glibc 2.13 ABI, -nostdlib + crt0_arm.S) =="
arm-linux-gnueabi-gcc \
  -std=gnu99 -O2 -Wall -Wextra \
  -march=armv7-a -mfloat-abi=soft \
  -D_TIME_BITS=32 -D_FILE_OFFSET_BITS=64 \
  -fno-stack-protector -fno-pic -no-pie \
  -nostdlib -nostartfiles -Wl,-e,_start \
  -Wl,--dynamic-linker=/lib/ld-linux.so.3 \
  -Wl,-z,defs \
  -I"$HERE/loader" -I"$HERE/blob" \
  "$HERE/loader/qview_live_loader.c" "$HERE/loader/crt0_arm.S" "$LIBC" -lgcc \
  -o "$OUT/qview_live_loader.arm"

echo "== 3. ELF checks =="
file "$OUT/qview_live_loader.arm" || true
arm-linux-gnueabi-readelf -h -A -d "$OUT/qview_live_loader.arm" | head -60 || true
stat -c '%s %n' "$OUT/qview_live_loader.arm" "$OUT/blob/qview_blob.bin"
sha256sum "$OUT/qview_live_loader.arm" "$OUT/blob/qview_blob.bin"

echo "== 4. PC reference test (host) =="
if [ -f "$TABLE" ]; then
    HOSTCC=${HOSTCC:-gcc}
    "$HOSTCC" -O2 -std=c99 "$HERE/pc/qview_pc_test.c" -o "$OUT/qview_pc_test"
    "$OUT/qview_pc_test" "$TABLE" 100 "$OUT/preview"
    echo "== 4b. ARM NEON cell/core test under qemu-user (functional/accuracy; not a timing oracle) =="
    if arm-linux-gnueabi-gcc -O2 -std=c99 -static -mcpu=cortex-a8 -mfpu=neon -mfloat-abi=softfp \
        "$HERE/pc/qview_pc_test.c" -o "$OUT/qview_pc_test_neon.arm" 2>/dev/null; then
        qemu-arm -cpu cortex-a8 "$OUT/qview_pc_test_neon.arm" "$TABLE" 100 || echo "qemu-arm NEON run failed (non-fatal)"
    else
        echo "arm NEON static test build unavailable (non-fatal)"
    fi
    echo "== 4c. ARM scalar cell/core test under qemu-user =="
    if arm-linux-gnueabi-gcc -O2 -std=c99 -static "$HERE/pc/qview_pc_test.c" -o "$OUT/qview_pc_test.arm" 2>/dev/null; then
        qemu-arm -cpu cortex-a8 "$OUT/qview_pc_test.arm" "$TABLE" 100 || echo "qemu-arm scalar run failed (non-fatal)"
    else
        echo "arm static test build unavailable (non-fatal)"
    fi
else
    echo "no table at $TABLE; skipping PC test"
fi

echo "== done: upload these two files to the camera /tmp/qview/ =="
echo "  $OUT/qview_live_loader.arm"
echo "  $OUT/blob/qview_blob.bin"
