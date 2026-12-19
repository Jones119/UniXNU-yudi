#!/bin/bash
# Stage 9 Metal/presentation offline contract checks. Never touches a device,
# an IOGPU service, a Turnip driver or the firmware framebuffer.
#
# Covers the stage 9 authorization gate, the IOGPU provider/user-client/queue/
# submission lifecycle, the Turnip profile/handshake contract and the GPU -> GOP
# handoff/flip contract. Every callback in these suites is a host fake; no GPU,
# Metal, Vulkan, IOKit or scanout write is involved.
#
# A missing C compiler is reported as NOT_RUN (77) after the offline Python
# contract check, not as a pass.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
# Resolve a relative YUDI_GPU_BUILD against the caller before cd.
OUT_BASE=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}
case "$OUT_BASE" in
  /*) ;;
  *) OUT_BASE="$PWD/$OUT_BASE" ;;
esac
OUT="$OUT_BASE/stage9"
# Unset CC means the default compiler; an explicitly empty CC stays empty and
# is NOT_RUN. CC may be a multi-word command such as
# "python3 -m ziglang cc", so it is split into an argv array.
CC=${CC-cc}
CC_CMD=()
if [ -n "$CC" ]; then
  read -r -a CC_CMD <<< "$CC"
fi

mkdir -p "$OUT"
cd "$HERE"

python3 "$HERE/test-stage9-contract.py"

if [ "${#CC_CMD[@]}" -eq 0 ] ||
   ! command -v "${CC_CMD[0]}" >/dev/null 2>&1; then
  printf 'NOT_RUN: no C compiler (%s); stage9 C host tests were not executed\n' \
    "$CC" >&2
  exit 77
fi

# The flags below are only effective where the toolchain instruments them.
# zig 0.16 instruments UBSan but not ASan, so flag presence is not proof of
# instrumentation.
printf 'note: CFLAGS carry -fsanitize=address,undefined; flag presence is not proof of instrumentation\n'

CFLAGS=(-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined
        -fno-omit-frame-pointer -I "$HERE")

build_run() {
  local name=$1
  shift
  "${CC_CMD[@]}" "${CFLAGS[@]}" "$@" -o "$OUT/$name"
  "$OUT/$name"
}

build_run test-yudi-stage9-authority test_yudi_stage9_authority.c \
  yudi_stage9_authority.c
build_run test-yudi-iogpu-abi test_yudi_iogpu_abi.c yudi_iogpu_abi.c \
  yudi_stage9_authority.c
build_run test-yudi-turnip-abi test_yudi_turnip_abi.c yudi_turnip_abi.c \
  yudi_stage9_authority.c
build_run test-yudi-gop-present test_yudi_gop_present.c yudi_gop_present.c \
  yudi_stage9_authority.c

if [ "${YUDI_GPU_CROSS_COMPILE:-0}" = 1 ]; then
  ARCH="$OUT/arm64"
  CROSS_CC=${CROSS_CC:-clang}
  TARGET=${CROSS_TARGET:-arm64-apple-ios17.0}
  mkdir -p "$ARCH"
  for src in yudi_stage9_authority yudi_iogpu_abi yudi_turnip_abi \
             yudi_gop_present; do
    "$CROSS_CC" -target "$TARGET" -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding -I "$HERE" \
      -c "$HERE/$src.c" -o "$ARCH/$src.o"
  done
  file "$ARCH"/*.o
  NM=${NM:-}
  if [ -z "$NM" ] && command -v llvm-nm >/dev/null 2>&1; then
    NM=$(command -v llvm-nm)
  fi
  if [ -n "$NM" ]; then
    for obj in "$ARCH"/*.o; do
      for symbol in $($NM -u "$obj" 2>/dev/null || true); do
        case "$symbol" in
          U|_memset|_memcpy|_memmove|___stack_chk_fail|___stack_chk_guard) ;;
          _yudi_*) ;;
          *) printf 'Unexpected %s undefined symbol: %s\n' \
               "$(basename "$obj")" "$symbol" >&2; exit 1 ;;
        esac
      done
    done
    echo "stage9 arm64 undefined-symbol check: PASS"
  else
    echo "stage9 arm64 undefined-symbol check: skipped (no nm)" >&2
  fi
fi

echo "PASS: stage9 Metal/presentation host contracts"
