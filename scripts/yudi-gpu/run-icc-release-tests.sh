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
        -fno-sanitize-recover=all -fno-omit-frame-pointer
        -DYUDI_IRS_TRUSTED_PLATFORM
        -I "$HERE" -I "$ROOT/scripts")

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
# -fno-sanitize-recover is the primary fix; halt_on_error also catches a
# compiler that ignores the flag.
if UBSAN_OPTIONS=halt_on_error=1 "$OUT/ubsan-probe" >/dev/null 2>&1; then
  echo "UBSan self-check: FAIL (signed overflow was not reported)" >&2
  exit 1
fi
rm -f "$ASAN_PROBE" "$UBSAN_PROBE" "$OUT/asan-probe" "$OUT/ubsan-probe"
echo "sanitizer self-check: PASS"

# Trusted-attach gate: the ordinary public header must not expose provider
# attachment. A caller that only includes it cannot install arbitrary bytes.
PUBLIC_PROBE="$OUT/public-install-probe.c"
PUBLIC_ATTACH="$OUT/public-attach-probe.c"
cat > "$PUBLIC_PROBE" <<'EOF'
#include "yudi_icc_release_source.h"
int main(void)
{
    YudiIccReleaseSource source;
    if (yudi_irs_begin(&source) != YUDI_IRS_OK) return 2;
    if (yudi_irs_install_plan(&source) != YUDI_IRS_ERR_SOURCE) return 3;
    return 0;
}
EOF
cat > "$PUBLIC_ATTACH" <<'EOF'
#include "yudi_icc_release_source.h"
int main(void)
{
    return yudi_irs_attach_snapshot_source(0, 0);
}
EOF
if ! "$CC" -std=c11 -Wall -Wextra -Werror -I "$HERE" -I "$ROOT/scripts" \
    "$PUBLIC_PROBE" yudi_icc_release_source.c yudi_icc_lease.c \
    -o "$OUT/public-install-probe" >/dev/null 2>&1; then
  echo "trusted-attach gate: FAIL (public install probe did not build)" >&2
  exit 1
fi
if ! "$OUT/public-install-probe"; then
  echo "trusted-attach gate: FAIL (untrusted build installed a plan)" >&2
  exit 1
fi
if "$CC" -std=c11 -Wall -Wextra -Werror -Werror=implicit-function-declaration \
    -I "$HERE" -I "$ROOT/scripts" -c "$PUBLIC_ATTACH" \
    -o "$OUT/public-attach-probe.o" >/dev/null 2>&1; then
  echo "trusted-attach gate: FAIL (public header exposes attach)" >&2
  exit 1
fi
rm -f "$PUBLIC_PROBE" "$PUBLIC_ATTACH" "$OUT/public-install-probe" \
      "$OUT/public-attach-probe.o"
echo "trusted-attach gate: PASS"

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
      -DYUDI_IRS_TRUSTED_PLATFORM \
      -I "$HERE" -I "$ROOT/scripts" \
      -c "$HERE/yudi_icc_release_source.c" -o "$ARCH/yudi_icc_release_source.o"
    file "$ARCH/yudi_icc_release_source.o"
  else
    printf 'SKIP: arm64 object check (%s not found)\n' "$CROSS_CC" >&2
  fi
fi
