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

# Sanitizer self-checks: a compiler that accepts -fsanitize but does not link
# or report must fail the suite rather than silently run uninstrumented.
ASAN_PROBE="$OUT/asan-probe.c"
UBSAN_PROBE="$OUT/ubsan-probe.c"
cat > "$ASAN_PROBE" <<'EOF'
#include <stdlib.h>
int main(void) { char *p = (char *)malloc(4); p[5] = 1; free(p); return 0; }
EOF
cat > "$UBSAN_PROBE" <<'EOF'
#include <stdio.h>
int main(void) { int x = 2147483647; x += 1; printf("%d\n", x); return 0; }
EOF
if ! "$CC" -fsanitize=address "$ASAN_PROBE" -o "$OUT/asan-probe" >/dev/null 2>&1; then
  echo "ASan self-check: FAIL (cannot link -fsanitize=address)" >&2
  exit 1
fi
if "$OUT/asan-probe" >/dev/null 2>&1; then
  echo "ASan self-check: FAIL (heap overflow was not reported)" >&2
  exit 1
fi
if ! "$CC" -fsanitize=undefined "$UBSAN_PROBE" -o "$OUT/ubsan-probe" >/dev/null 2>&1; then
  echo "UBSan self-check: FAIL (cannot link -fsanitize=undefined)" >&2
  exit 1
fi
if "$OUT/ubsan-probe" >/dev/null 2>&1; then
  echo "UBSan self-check: FAIL (signed overflow was not reported)" >&2
  exit 1
fi
rm -f "$ASAN_PROBE" "$UBSAN_PROBE" "$OUT/asan-probe" "$OUT/ubsan-probe"
echo "sanitizer self-check: PASS"

"$CC" "${CFLAGS[@]}" test_yudi_icc_release_source.c \
  yudi_icc_release_source.c yudi_icc_lease.c \
  -o "$OUT/test-yudi-icc-release-source"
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
