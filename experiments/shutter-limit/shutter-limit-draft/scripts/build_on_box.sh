#!/bin/bash
# Build the NX300 1.45 shutter-limit draft ON the remote build box
# (zui@192.168.1.119), never on the camera and never on the Windows
# workstation.
#
# 1) From Windows, push this directory to the box:
#      python D:\nx300work\nx300-mod\tools\push.py ^
#          D:\nx300work\out\shutter-limit-draft /home/zui/nx300build/shutter-limit-draft
# 2) Run this script on the box:
#      python D:\nx300work\nx300-mod\tools\ssh.py -f build_on_box.sh
#    (or: ssh zui@192.168.1.119 'bash /home/zui/nx300build/shutter-limit-draft/scripts/build_on_box.sh')
#
# Env overrides:
#   HERE=<draft dir>   ZIG=<zig binary>   LIBC=<camera libc-2.13.so>
#   OUT=<artifact dir>
set -e
BASE=/home/zui/nx300build
HERE=${HERE:-$BASE/shutter-limit-draft}
OUT=${OUT:-$HERE/out}
ZIG=${ZIG:-$BASE/tear-fix/zigwheel/ziglang/zig}
LIBC=${LIBC:-$BASE/sysroot/lib/libc-2.13.so}
mkdir -p "$OUT/blob"

echo "== 0. toolchain =="
if [ -x "$ZIG" ]; then
    export PATH="$(dirname "$ZIG"):$PATH"
    echo "zig: $("$ZIG" version)"
else
    echo "WARN: $ZIG missing; build_shutter_blob.py will fall back to clang+lld if present" >&2
fi
command -v python3
command -v arm-linux-gnueabi-gcc
python3 -c 'import elftools, capstone; print("pyelftools+capstone ok")'
[ -f "$LIBC" ] || { echo "missing camera libc: $LIBC" >&2; exit 1; }

echo "== 1. RAM blob (freestanding ARM, no libc) =="
python3 "$HERE/blob/build_shutter_blob.py" --out "$OUT/blob"

echo "== 2. loader (glibc 2.13 ABI, -nostdlib + crt0_arm.S) =="
arm-linux-gnueabi-gcc \
  -std=gnu99 -O2 -Wall -Wextra -Wno-unused-function \
  -march=armv7-a -mfloat-abi=soft \
  -D_TIME_BITS=32 -D_FILE_OFFSET_BITS=64 \
  -fno-stack-protector -fno-pic -no-pie \
  -nostdlib -nostartfiles -Wl,-e,_start \
  -Wl,--dynamic-linker=/lib/ld-linux.so.3 \
  -Wl,-z,defs \
  -I"$HERE/loader" -I"$HERE/blob" -I"$HERE" \
  "$HERE/loader/shutter_live_loader.c" "$HERE/loader/crt0_arm.S" "$LIBC" -lgcc \
  -o "$OUT/shutter_live_loader.arm"

echo "== 3. ELF checks =="
file "$OUT/shutter_live_loader.arm" || true
arm-linux-gnueabi-readelf -h -A -d "$OUT/shutter_live_loader.arm" | head -60 || true
stat -c '%s %n' "$OUT/shutter_live_loader.arm" "$OUT/blob/shutter_blob.bin"
sha256sum "$OUT/shutter_live_loader.arm" "$OUT/blob/shutter_blob.bin"

echo "== 4. PC reference/unit test (host) =="
HOSTCC=${HOSTCC:-gcc}
"$HOSTCC" -O2 -std=c99 -Wall -Wextra -I"$HERE" \
  "$HERE/pc/shutter_pc_test.c" -o "$OUT/shutter_pc_test"
"$OUT/shutter_pc_test"

echo "== 4b. same test under qemu-arm (optional, non-fatal) =="
if arm-linux-gnueabi-gcc -O2 -std=c99 -static -I"$HERE" \
    "$HERE/pc/shutter_pc_test.c" -o "$OUT/shutter_pc_test.arm" 2>/dev/null; then
    qemu-arm -cpu cortex-a8 "$OUT/shutter_pc_test.arm" || echo "qemu-arm run failed (non-fatal)"
else
    echo "arm static test build unavailable (non-fatal)"
fi

echo "== done: upload these two files to the camera /tmp/shutter/ =="
echo "  $OUT/shutter_live_loader.arm"
echo "  $OUT/blob/shutter_blob.bin"
