#!/bin/bash
# Host-only checks for the offline RPMh/ICC adapter contract.
# Never touches a device, real MMIO, RPMh transport or CM3.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT_BASE=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}
OUT="$OUT_BASE/rpmh-adapter"
mkdir -p "$OUT"
cd "$HERE"

CC=${CC:-clang}
SAN_FLAGS=(-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined
           -fno-sanitize-recover=all -fno-omit-frame-pointer
           -DYUDI_RPMH_ADAPTER_HOST_TEST
           -I "$HERE" -I "$ROOT/scripts")
SRCS=(test_yudi_rpmh_adapter.c yudi_rpmh_adapter.c yudi_cmd_db.c
      yudi_rpmh_transport.c)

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
if ! "$CC" -fsanitize=address -fno-sanitize-recover=all "$ASAN_PROBE" \
    -o "$OUT/asan-probe" >/dev/null 2>&1; then
  echo "ASan self-check: FAIL (cannot link -fsanitize=address)" >&2
  exit 1
fi
if "$OUT/asan-probe" >/dev/null 2>&1; then
  echo "ASan self-check: FAIL (heap overflow was not reported)" >&2
  exit 1
fi
if ! "$CC" -fsanitize=undefined -fno-sanitize-recover=all "$UBSAN_PROBE" \
    -o "$OUT/ubsan-probe" >/dev/null 2>&1; then
  echo "UBSan self-check: FAIL (cannot link -fsanitize=undefined)" >&2
  exit 1
fi
if UBSAN_OPTIONS=halt_on_error=1 "$OUT/ubsan-probe" >/dev/null 2>&1; then
  echo "UBSan self-check: FAIL (signed overflow was not reported)" >&2
  exit 1
fi
rm -f "$ASAN_PROBE" "$UBSAN_PROBE" "$OUT/asan-probe" "$OUT/ubsan-probe"
echo "sanitizer self-check: PASS"

"$CC" "${SAN_FLAGS[@]}" "${SRCS[@]}" \
  -o "$OUT/test-yudi-rpmh-adapter-san"
"$OUT/test-yudi-rpmh-adapter-san"

"$CC" -std=c11 -O2 -Wall -Wextra -Werror -DYUDI_RPMH_ADAPTER_HOST_TEST \
  -I "$HERE" -I "$ROOT/scripts" \
  "${SRCS[@]}" -o "$OUT/test-yudi-rpmh-adapter-o2"
"$OUT/test-yudi-rpmh-adapter-o2"
