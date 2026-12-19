#!/bin/bash
# Host checks for the S2 memory/CP/fence line.  Never touches a device.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
UNIXNU=${UNIXNU:-"$ROOT/../UniXNU"}
OUT_BASE=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}
OUT="$OUT_BASE/exec"
mkdir -p "$OUT"
cd "$HERE"

CC=${CC:-clang}
CFLAGS=(-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined
        -fno-omit-frame-pointer -I "$HERE")

build_run() {
  local name=$1
  shift
  "$CC" "${CFLAGS[@]}" "$@" -o "$OUT/$name"
  "$OUT/$name"
}

# yudi_gpu_bo.c is linked into every later test.
build_run test-yudi-gpu-bo test_yudi_gpu_bo.c yudi_gpu_bo.c
build_run test-yudi-fence test_yudi_fence.c yudi_fence.c yudi_gpu_bo.c
build_run test-yudi-gpu-ring test_yudi_gpu_ring.c yudi_gpu_ring.c \
  yudi_fence.c yudi_gpu_bo.c
build_run test-yudi-a730-cp test_yudi_a730_cp.c yudi_a730_cp.c \
  yudi_gpu_ring.c yudi_fence.c yudi_gpu_bo.c
build_run test-yudi-gpu-adapter test_yudi_gpu_adapter.c yudi_gpu_adapter.c \
  yudi_gpu_ring.c yudi_fence.c yudi_gpu_bo.c
build_run test-yudi-gpu-bringup test_yudi_gpu_bringup.c yudi_gpu_bringup.c
"$CC" -std=c11 -O2 -Wall -Wextra -Werror -I "$HERE" \
  test_yudi_gpu_bringup.c yudi_gpu_bringup.c \
  -o "$OUT/test-yudi-gpu-bringup-o2"
"$OUT/test-yudi-gpu-bringup-o2"
build_run test-yudi-zap test_yudi_zap.c yudi_zap.c
ZAP_FW="$ROOT/.cache/firmware/stock-firmware/vendor/firmware/a730_zap.mdt"
if [ -f "$ZAP_FW" ]; then
  "$OUT/test-yudi-zap" "$ZAP_FW"
fi

if [ "${YUDI_GPU_CROSS_COMPILE:-1}" = 1 ]; then
  ARCH="$OUT/arm64"
  mkdir -p "$ARCH"
  CROSS_CC=${CROSS_CC:-clang}
  TARGET=${CROSS_TARGET:-arm64-apple-ios17.0}
  for src in yudi_gpu_bo yudi_fence yudi_gpu_ring yudi_a730_cp \
             yudi_gpu_adapter yudi_gpu_bringup yudi_zap; do
    "$CROSS_CC" -target "$TARGET" -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding -I "$HERE" \
      -c "$HERE/$src.c" -o "$ARCH/$src.o"
  done
  file "$ARCH"/*.o

  NM=${NM:-}
  if [ -z "$NM" ]; then
    if command -v llvm-nm >/dev/null 2>&1; then
      NM=$(command -v llvm-nm)
    elif command -v xcrun >/dev/null 2>&1; then
      NM="xcrun llvm-nm"
    elif command -v nm >/dev/null 2>&1; then
      NM=$(command -v nm)
    fi
  fi
  if [ -n "$NM" ]; then
    for obj in "$ARCH"/*.o; do
      for symbol in $($NM -u "$obj" 2>/dev/null || true); do
        case "$symbol" in
          U|_memset|_memcpy|_memmove|___stack_chk_fail|___stack_chk_guard) ;;
          _yudi_gpu_*|_yudi_fence_*|_yudi_a730_*|_yudi_zap_*) ;;
          *) printf 'Unexpected %s undefined symbol: %s\n' "$(basename "$obj")" \
               "$symbol" >&2; exit 1 ;;
        esac
      done
    done
    echo "arm64 undefined-symbol check: PASS"
  else
    echo "arm64 undefined-symbol check: skipped (no nm)" >&2
  fi
fi
