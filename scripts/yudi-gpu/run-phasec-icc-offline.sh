#!/bin/bash
# Phase C offline host verification: owner_epoch producer, gate consumer,
# production fail-closed probe, RPMh transport and adapter contracts.
# Never touches a device, real MMIO, RPMh transport, CM3, boot-args or logs.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT_BASE=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}
OUT="$OUT_BASE/phasec-icc-offline"
mkdir -p "$OUT"
cd "$HERE"

CC=${CC:-clang}
read -r -a CC_CMD <<<"$CC"

# Sanitizer probes: ASan is often unavailable in minimal CI images. Record it
# as NOT_RUN instead of silently skipping or claiming ASan evidence.
SAN_FLAGS=()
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
if "${CC_CMD[@]}" -fsanitize=address -fno-sanitize-recover=all \
    "$ASAN_PROBE" -o "$OUT/asan-probe" >/dev/null 2>&1; then
  if "$OUT/asan-probe" >/dev/null 2>&1; then
    echo "ASan self-check: FAIL (heap overflow was not reported)" >&2
    exit 1
  fi
  echo "ASan self-check: PASS"
  if "${CC_CMD[@]}" -fsanitize=undefined -fno-sanitize-recover=all \
      "$UBSAN_PROBE" -o "$OUT/ubsan-probe" >/dev/null 2>&1 &&
      ! UBSAN_OPTIONS=halt_on_error=1 "$OUT/ubsan-probe" >/dev/null 2>&1; then
    echo "UBSan self-check: PASS"
    SAN_FLAGS=(-fsanitize=address,undefined -fno-sanitize-recover=all
               -fno-omit-frame-pointer)
  else
    echo "UBSan self-check: FAIL" >&2
    exit 1
  fi
else
  echo "ASan self-check: NOT_RUN (cannot link -fsanitize=address)"
  if "${CC_CMD[@]}" -fsanitize=undefined -fno-sanitize-recover=all \
      "$UBSAN_PROBE" -o "$OUT/ubsan-probe" >/dev/null 2>&1 &&
      ! UBSAN_OPTIONS=halt_on_error=1 "$OUT/ubsan-probe" >/dev/null 2>&1; then
    echo "UBSan self-check: PASS (ASan NOT_RUN; UBSan used as alternative)"
    SAN_FLAGS=(-fsanitize=undefined -fno-sanitize-recover=all
               -fno-omit-frame-pointer)
  else
    echo "UBSan self-check: NOT_RUN (cannot link/report -fsanitize=undefined)"
    echo "Alternative evidence: -O0/-O2 wall/error builds and contracted tests"
  fi
fi
rm -f "$ASAN_PROBE" "$UBSAN_PROBE" "$OUT/asan-probe" "$OUT/ubsan-probe"

run_case() {
  local name=$1
  shift
  local san_bin="$OUT/$name-san"
  local o2_bin="$OUT/$name-o2"
  "${CC_CMD[@]}" -std=c11 -Wall -Wextra -Werror -UNDEBUG "${SAN_FLAGS[@]}" \
    -I "$HERE" -I "$ROOT/scripts" "$@" -o "$san_bin"
  "$san_bin"
  "${CC_CMD[@]}" -std=c11 -O2 -Wall -Wextra -Werror -UNDEBUG \
    -I "$HERE" -I "$ROOT/scripts" "$@" -o "$o2_bin"
  "$o2_bin"
}

run_case test-icc-release-source -DYUDI_IRS_TRUSTED_PLATFORM \
  test_yudi_icc_release_source.c yudi_icc_release_source.c yudi_icc_lease.c

run_case test-icc-owner-epoch -DYUDI_IRS_TRUSTED_PLATFORM \
  -DYUDI_IRS_HOST_TEST_READINESS \
  test_yudi_icc_owner_epoch.c yudi_icc_release_source.c yudi_icc_lease.c

run_case test-gmu31-gate -DYUDI_IRS_TRUSTED_PLATFORM \
  -DYUDI_IRS_HOST_TEST_READINESS \
  test_yudi_gmu31_gate.c yudi_icc_release_source.c yudi_icc_lease.c \
  yudi_gmu31_gate.c yudi_gmu31_xnu.c yudi_gmu_evidence_source.c \
  yudi_gmu_log31.c

run_case test-phasec-production -DYUDI_IRS_TRUSTED_PLATFORM \
  test_yudi_phasec_production.c yudi_icc_release_source.c yudi_icc_lease.c \
  yudi_gmu31_gate.c yudi_gmu31_xnu.c yudi_gmu_evidence_source.c \
  yudi_gmu_log31.c yudi_rpmh_adapter.c yudi_rpmh_transport.c yudi_cmd_db.c

run_case test-rpmh-transport \
  test_yudi_rpmh_transport.c yudi_rpmh_transport.c

run_case test-rpmh-adapter \
  test_yudi_rpmh_adapter.c yudi_rpmh_adapter.c yudi_cmd_db.c \
  yudi_rpmh_transport.c

run_case test-icc-lease \
  test_yudi_icc_lease.c yudi_icc_lease.c

if [ "${YUDI_PHASEC_SKIP_MUTATIONS:-0}" != 1 ]; then
  CC="$CC" python3 "$HERE/mutate-yudi-icc-owner-epoch.py"
  CC="$CC" python3 "$HERE/mutate-yudi-rpmh-adapter.py"
fi

if [ "${YUDI_GPU_CROSS_COMPILE:-1}" = 1 ] &&
   command -v "${CC_CMD[0]}" >/dev/null 2>&1; then
  ARCH="$OUT/arm64"
  mkdir -p "$ARCH"
  TARGET_OK=
  for candidate in "${CROSS_TARGET:-arm64-apple-ios17.0}" aarch64-ios.17.0; do
    if "${CC_CMD[@]}" -target "$candidate" -std=c11 -O2 -Wall -Wextra \
        -Werror -Wno-incompatible-sysroot -ffreestanding -I "$HERE" \
        -I "$ROOT/scripts" -c yudi_rpmh_adapter.c \
        -o "$ARCH/yudi_rpmh_adapter.o" >/dev/null 2>&1; then
      TARGET_OK=$candidate
      break
    fi
  done
  if [ -n "$TARGET_OK" ]; then
    "${CC_CMD[@]}" -target "$TARGET_OK" -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding -I "$HERE" -I "$ROOT/scripts" \
      -c yudi_icc_release_source.c -o "$ARCH/yudi_icc_release_source.o"
    "${CC_CMD[@]}" -target "$TARGET_OK" -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding -DYUDI_IRS_TRUSTED_PLATFORM \
      -I "$HERE" -I "$ROOT/scripts" \
      -c yudi_icc_release_source.c \
      -o "$ARCH/yudi_icc_release_source-trusted.o"
    "${CC_CMD[@]}" -target "$TARGET_OK" -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding -DYUDI_IRS_TRUSTED_PLATFORM \
      -I "$HERE" -I "$ROOT/scripts" -c yudi_gmu31_gate.c \
      -o "$ARCH/yudi_gmu31_gate.o"
    if grep -aq 'yudi_irs_test_' \
        "$ARCH/yudi_icc_release_source.o" \
        "$ARCH/yudi_icc_release_source-trusted.o" \
        "$ARCH/yudi_gmu31_gate.o"; then
      echo "arm64 readiness-symbol gate: FAIL (test seam in production)" >&2
      exit 1
    fi
    echo "arm64 object/symbol check: PASS (target $TARGET_OK)"
  else
    echo "arm64 object/symbol check: NOT_RUN (no arm64 iOS target)"
  fi
fi
echo "phase C offline tests: PASS"
