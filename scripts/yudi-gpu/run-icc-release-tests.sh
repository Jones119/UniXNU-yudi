#!/bin/bash
# Host checks for the S0 ICC/transport release-source provenance and binding.
# Never touches a device, RPMh transport or CM3.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT_BASE=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}
OUT="$OUT_BASE/icc-release"
mkdir -p "$OUT"
cd "$HERE"

CC=${CC:-clang}
CFLAGS=(-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined
        -fno-omit-frame-pointer -I "$HERE" -I "$ROOT/scripts")

"$CC" "${CFLAGS[@]}" test_yudi_icc_release_source.c \
  yudi_icc_release_source.c -o "$OUT/test-yudi-icc-release-source"
"$OUT/test-yudi-icc-release-source"

if [ "${YUDI_GPU_CROSS_COMPILE:-1}" = 1 ]; then
  CROSS_CC=${CROSS_CC:-clang}
  TARGET=${CROSS_TARGET:-arm64-apple-ios17.0}
  if command -v "${CROSS_CC%% *}" >/dev/null 2>&1; then
    ARCH="$OUT/arm64"
    mkdir -p "$ARCH"
    "$CROSS_CC" -target "$TARGET" -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding \
      -I "$HERE" -I "$ROOT/scripts" \
      -c "$HERE/yudi_icc_release_source.c" -o "$ARCH/yudi_icc_release_source.o"
    file "$ARCH/yudi_icc_release_source.o"
  else
    printf 'SKIP: arm64 object check (%s not found)\n' "$CROSS_CC" >&2
  fi
fi
