#!/bin/bash
# Stage 8 SMMU/CP/ZAP offline contract checks. Never touches a device.
#
# Covers the multi-stream SMMU plan/domain/fault contract, the ZAP firmware
# load/verify/release contract, the CP microcode/SQE/real-fence contract and the
# stage 8 write-authorization gate. Every write entry is exercised only through
# a granted gate in these fakes; no MMIO, firmware file or device is involved.
#
# A missing C compiler is reported as NOT_RUN (77) after the offline Python
# contract checks, not as a pass.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
# Resolve the build root before changing directory: a relative YUDI_GPU_BUILD
# must stay relative to the caller, not to this script.
OUT_BASE=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}
case "$OUT_BASE" in
  /*) ;;
  *) OUT_BASE="$PWD/$OUT_BASE" ;;
esac
OUT="$OUT_BASE/stage8"
# Unset CC means the default compiler; an explicitly empty CC stays empty and
# is reported as NOT_RUN instead of silently falling back.
CC=${CC-cc}

mkdir -p "$OUT"
# Compile from this directory: build_run passes bare file names, so the suite
# must not depend on the caller's cwd (repo root, run-host-tests.sh, CI).
cd "$HERE"

python3 "$HERE/test-stage8-contract.py"

if ! command -v "$CC" >/dev/null 2>&1; then
  printf 'NOT_RUN: no C compiler (%s); stage8 C host tests were not executed\n' \
    "$CC" >&2
  exit 77
fi

# The sanitizer flags below are only effective where the toolchain instruments
# them. zig 0.16 instruments UBSan but not ASan, so "flag present" must never be
# read as "ASan coverage exists" in the result log.
printf 'note: CFLAGS carry -fsanitize=address,undefined; flag presence is not proof of instrumentation\n'

CFLAGS=(-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined
        -fno-omit-frame-pointer -I "$HERE")

build_run() {
  local name=$1
  shift
  "$CC" "${CFLAGS[@]}" "$@" -o "$OUT/$name"
  "$OUT/$name"
}

build_run test-yudi-stage8-authority test_yudi_stage8_authority.c \
  yudi_stage8_authority.c
build_run test-yudi-smmu-streams test_yudi_smmu_streams.c \
  yudi_smmu_streams.c yudi_stage8_authority.c
build_run test-yudi-zap-fw test_yudi_zap_fw.c yudi_zap.c \
  yudi_stage8_authority.c
build_run test-yudi-cp-microcode test_yudi_cp_microcode.c \
  yudi_cp_microcode.c yudi_stage8_authority.c

if [ "${YUDI_GPU_CROSS_COMPILE:-0}" = 1 ]; then
  ARCH="$OUT/arm64"
  CROSS_CC=${CROSS_CC:-clang}
  TARGET=${CROSS_TARGET:-arm64-apple-ios17.0}
  mkdir -p "$ARCH"
  for src in yudi_stage8_authority yudi_smmu_streams yudi_cp_microcode yudi_zap; do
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
          *) printf 'Unexpected %s undefined symbol: %s\n' "$(basename "$obj")" \
               "$symbol" >&2; exit 1 ;;
        esac
      done
    done
    echo "stage8 arm64 undefined-symbol check: PASS"
  else
    echo "stage8 arm64 undefined-symbol check: skipped (no nm)" >&2
  fi
fi

echo "PASS: stage8 SMMU/CP/ZAP host contracts"
