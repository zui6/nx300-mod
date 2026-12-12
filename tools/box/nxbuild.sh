#!/bin/bash
# NX300 相机 ABI 构建配方（glibc 2.13 / armv7 soft-float / ld-linux.so.3）
#
# 用法:
#   nxbuild.sh <输出文件> <源文件...> [选项]
# 选项:
#   --crt <file>     启动代码（默认 $BASE/crt0_arm.S；--crt none 表示不带）
#   --lib <file>     追加链接的相机库（可重复，默认已含 libc-2.13.so）
#   --extra "<flag>" 追加给 gcc 的参数（可重复）
#   --smoke          编完用 qemu-arm + 相机 sysroot 试跑
#   --shared         编 .so（注入模块用；不做 -z defs，允许未定义符号）
set -e

BASE=/home/zui/nx300build
SYSROOT=$BASE/sysroot
CC=arm-linux-gnueabi-gcc

CFLAGS="-std=gnu99 -O2 -Wall -Wextra -march=armv7-a -mfloat-abi=soft"
CFLAGS="$CFLAGS -D_TIME_BITS=32 -D_FILE_OFFSET_BITS=64"
CFLAGS="$CFLAGS -fno-stack-protector -fno-pic -no-pie"

LDFLAGS="-nostdlib -nostartfiles -Wl,-e,_start"
LDFLAGS="$LDFLAGS -Wl,--dynamic-linker=/lib/ld-linux.so.3 -Wl,-z,defs"

LIBS="$SYSROOT/lib/libc-2.13.so -lgcc"
CRT="$BASE/crt0_arm.S"
SMOKE=0
SHARED=0
EXTRA=()
OUT=""
SRCS=()

while [ $# -gt 0 ]; do
  case "$1" in
    --crt)    CRT="$2"; shift 2 ;;
    --lib)    LIBS="$LIBS $2"; shift 2 ;;
    --extra)  EXTRA+=("$2"); shift 2 ;;
    --smoke)  SMOKE=1; shift ;;
    --shared) SHARED=1; shift ;;
    -*)       echo "unknown option: $1" >&2; exit 2 ;;
    *)
      if [ -z "$OUT" ]; then OUT="$1"; else SRCS+=("$1"); fi
      shift ;;
  esac
done

[ -n "$OUT" ] || { echo "usage: nxbuild.sh <out> <src...> [opts]" >&2; exit 2; }
[ ${#SRCS[@]} -gt 0 ] || { echo "no sources" >&2; exit 2; }

if [ "$SHARED" = 1 ]; then
  CFLAGS="$CFLAGS -fno-builtin"
  LDFLAGS="-nostdlib -shared -Wl,--allow-shlib-undefined -Wl,-z,nocombreloc"
  CRT="none"
fi

CMD=($CC $CFLAGS)
[ "$CRT" != "none" ] && CMD+=("$CRT")
CMD+=("${SRCS[@]}")
for e in "${EXTRA[@]}"; do CMD+=($e); done
CMD+=($LDFLAGS)
CMD+=($LIBS)
CMD+=(-o "$OUT")

echo "--- cmd: ${CMD[*]}"
"${CMD[@]}"

echo "--- file: $(file -b "$OUT")"
echo "--- size: $(stat -c%s "$OUT")"
echo "--- sha256: $(sha256sum "$OUT" | cut -d' ' -f1)"
echo "--- needed:"
arm-linux-gnueabi-readelf -d "$OUT" | grep -E 'NEEDED|SONAME' || echo "  (none)"

if [ "$SMOKE" = 1 ]; then
  echo "--- qemu smoke (camera sysroot):"
  qemu-arm -L "$SYSROOT" "./$OUT"
  echo "--- smoke rc=$?"
fi
