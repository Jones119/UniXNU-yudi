#!/bin/bash
# Host-only checks for the yudi RPMh/RSC TCS transport contract.
# Never touches a device, real MMIO, RPMh transport or CM3.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT_BASE=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}
OUT="$OUT_BASE/rpmh-transport"
mkdir -p "$OUT"
cd "$HERE"

CC=${CC:-clang}
SAN_FLAGS=(-std=c11 -Wall -Wextra -Werror -fno-omit-frame-pointer -I "$HERE")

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
if "$CC" -fsanitize=address -fno-sanitize-recover=all "$ASAN_PROBE" \
    -o "$OUT/asan-probe" >/dev/null 2>&1; then
  if "$OUT/asan-probe" >/dev/null 2>&1; then
    echo "ASan self-check: FAIL (heap overflow was not reported)" >&2
    exit 1
  fi
  if ! "$CC" -fsanitize=undefined -fno-sanitize-recover=all "$UBSAN_PROBE" \
      -o "$OUT/ubsan-probe" >/dev/null 2>&1 ||
      UBSAN_OPTIONS=halt_on_error=1 "$OUT/ubsan-probe" >/dev/null 2>&1; then
    echo "UBSan self-check: FAIL" >&2
    exit 1
  fi
  echo "sanitizer self-check: PASS (ASan+UBSan)"
  SAN_FLAGS=(-fsanitize=address,undefined -fno-sanitize-recover=all
             -fno-omit-frame-pointer -I "$HERE")
else
  # No ASan runtime in this toolchain: record it and use UBSan instead, the same
  # policy as run-phasec-icc-offline.sh and run-rpmh-adapter-tests.sh.
  echo "ASan self-check: NOT_RUN (cannot link -fsanitize=address)"
  if "$CC" -fsanitize=undefined -fno-sanitize-recover=all "$UBSAN_PROBE" \
      -o "$OUT/ubsan-probe" >/dev/null 2>&1 &&
      ! UBSAN_OPTIONS=halt_on_error=1 "$OUT/ubsan-probe" >/dev/null 2>&1; then
    echo "UBSan self-check: PASS (ASan NOT_RUN; UBSan used as alternative)"
    SAN_FLAGS=(-fsanitize=undefined -fno-sanitize-recover=all
               -fno-omit-frame-pointer -I "$HERE")
  else
    echo "UBSan self-check: NOT_RUN (cannot link/report -fsanitize=undefined)"
    echo "Alternative evidence: -O2 wall/error builds and contracted tests"
  fi
fi
rm -f "$ASAN_PROBE" "$UBSAN_PROBE" "$OUT/asan-probe" "$OUT/ubsan-probe"

"$CC" "${SAN_FLAGS[@]}" test_yudi_rpmh_transport.c yudi_rpmh_transport.c \
  -o "$OUT/test-yudi-rpmh-transport-san"
"$OUT/test-yudi-rpmh-transport-san"

"$CC" -std=c11 -O2 -Wall -Wextra -Werror -I "$HERE" \
  test_yudi_rpmh_transport.c yudi_rpmh_transport.c \
  -o "$OUT/test-yudi-rpmh-transport-o2"
"$OUT/test-yudi-rpmh-transport-o2"
