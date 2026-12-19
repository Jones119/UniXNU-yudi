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

# Sanitizer self-checks: a compiler that accepts -fsanitize but does not link
# or report must not silently run uninstrumented. ASan is preferred; when the
# toolchain ships no ASan runtime it is recorded as NOT_RUN and UBSan is used
# as the alternative (same policy as run-phasec-icc-offline.sh).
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
SAN_FLAGS=()
if "$CC" -fsanitize=address -fno-sanitize-recover=all "$ASAN_PROBE" \
    -o "$OUT/asan-probe" >/dev/null 2>&1; then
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
  echo "sanitizer self-check: PASS (ASan+UBSan)"
  SAN_FLAGS=(-fsanitize=address,undefined -fno-sanitize-recover=all
             -fno-omit-frame-pointer)
else
  echo "ASan self-check: NOT_RUN (cannot link -fsanitize=address)"
  if "$CC" -fsanitize=undefined -fno-sanitize-recover=all "$UBSAN_PROBE" \
      -o "$OUT/ubsan-probe" >/dev/null 2>&1 &&
      ! UBSAN_OPTIONS=halt_on_error=1 "$OUT/ubsan-probe" >/dev/null 2>&1; then
    echo "UBSan self-check: PASS (ASan NOT_RUN; UBSan used as alternative)"
    SAN_FLAGS=(-fsanitize=undefined -fno-sanitize-recover=all
               -fno-omit-frame-pointer)
  else
    echo "sanitizer self-check: FAIL (neither ASan nor UBSan can report)" >&2
    exit 1
  fi
fi
rm -f "$ASAN_PROBE" "$UBSAN_PROBE" "$OUT/asan-probe" "$OUT/ubsan-probe"

CFLAGS=(-std=c11 -Wall -Wextra -Werror -UNDEBUG "${SAN_FLAGS[@]}"
        -DYUDI_IRS_TRUSTED_PLATFORM
        -I "$HERE" -I "$ROOT/scripts")

# Trusted-attach gate: the ordinary public header must not expose provider
# attachment. A caller that only includes it cannot install arbitrary bytes.
PUBLIC_PROBE="$OUT/public-install-probe.c"
PUBLIC_ATTACH="$OUT/public-attach-probe.c"
cat > "$PUBLIC_PROBE" <<'EOF'
#include <string.h>

#include "yudi_icc_release_source.h"

int main(void)
{
    YudiIccReleaseSource source;
    /* Start from a fully initialized handle: begin() reads magic. */
    memset(&source, 0, sizeof(source));
    source.magic = YUDI_IRS_MAGIC;
    if (yudi_irs_begin(&source) != YUDI_IRS_ERR_STATE) return 2;
    memset(&source, 0, sizeof(source));
    if (yudi_irs_begin(&source) != YUDI_IRS_OK) return 3;
    if (yudi_irs_install_plan(&source) != YUDI_IRS_ERR_SOURCE) return 4;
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

# Ordinary build (no trusted platform): revalidate must be an explicit stub
# returning ERR_SOURCE, not a silent success or a provider lookup.
UNTRUSTED_PROBE="$OUT/untrusted-revalidate-probe.c"
cat > "$UNTRUSTED_PROBE" <<'EOF'
#include "yudi_icc_release_source.h"
int main(void)
{
    YudiIccReleaseSource s;
    YudiIccReleaseExpected e;
    YudiIccReleaseBinding b;
    YudiIccRuntime r;
    YudiRscRegistrySnapshot w;
    unsigned char zero[sizeof(YudiIccReleaseSource)];
    (void)zero;
    s = (YudiIccReleaseSource){0};
    e = (YudiIccReleaseExpected){0};
    b = (YudiIccReleaseBinding){0};
    r = (YudiIccRuntime){0};
    w = (YudiRscRegistrySnapshot){0};
    return yudi_irs_revalidate(&s, &e, &b, &r, &w, 1) ==
                   YUDI_IRS_ERR_SOURCE
               ? 0
               : 1;
}
EOF
if ! "$CC" -std=c11 -Wall -Wextra -Werror -I "$HERE" -I "$ROOT/scripts" \
    "$UNTRUSTED_PROBE" yudi_icc_release_source.c yudi_icc_lease.c \
    -o "$OUT/untrusted-revalidate-probe" >/dev/null 2>&1; then
  echo "untrusted revalidate gate: FAIL (probe did not build)" >&2
  exit 1
fi
if ! "$OUT/untrusted-revalidate-probe"; then
  echo "untrusted revalidate gate: FAIL (stub did not return ERR_SOURCE)" >&2
  exit 1
fi
rm -f "$UNTRUSTED_PROBE" "$OUT/untrusted-revalidate-probe"
echo "untrusted revalidate gate: PASS"

"$CC" "${CFLAGS[@]}" test_yudi_icc_release_source.c \
  yudi_icc_release_source.c yudi_icc_lease.c \
  -o "$OUT/test-yudi-icc-release-source"
"$OUT/test-yudi-icc-release-source"

"$CC" "${CFLAGS[@]}" -O2 test_yudi_icc_release_source.c \
  yudi_icc_release_source.c yudi_icc_lease.c \
  -o "$OUT/test-yudi-icc-release-source-o2"
"$OUT/test-yudi-icc-release-source-o2"

# Phase B: ICC revalidate / readiness seam / host-only CM3-pre-write gate.
# The gate calls the pure-C decision core in yudi_gmu31_xnu.c.
GATE_CFLAGS=("${CFLAGS[@]}" -DYUDI_IRS_HOST_TEST_READINESS
             -DYUDI_IRS_HOST_TEST_SEAM)
GATE_SRCS=(test_yudi_gmu31_gate.c yudi_icc_release_source.c yudi_icc_lease.c
           yudi_gmu31_gate.c yudi_gmu31_xnu.c yudi_gmu_evidence_source.c
           yudi_gmu_log31.c)
"$CC" "${GATE_CFLAGS[@]}" "${GATE_SRCS[@]}" \
  -o "$OUT/test-yudi-gmu31-gate-san"
"$OUT/test-yudi-gmu31-gate-san"

"$CC" "${GATE_CFLAGS[@]}" -O2 "${GATE_SRCS[@]}" \
  -o "$OUT/test-yudi-gmu31-gate-o2"
"$OUT/test-yudi-gmu31-gate-o2"

# Phase C: owner_epoch producer from private runtime/lease/writer state, sealed
# binding persistence, recompute/replay/wrap/retained negatives.
OWNER_SRCS=(test_yudi_icc_owner_epoch.c yudi_icc_release_source.c
            yudi_icc_lease.c)
"$CC" "${GATE_CFLAGS[@]}" "${OWNER_SRCS[@]}" \
  -o "$OUT/test-yudi-icc-owner-epoch-san"
"$OUT/test-yudi-icc-owner-epoch-san"
"$CC" "${GATE_CFLAGS[@]}" -O2 "${OWNER_SRCS[@]}" \
  -o "$OUT/test-yudi-icc-owner-epoch-o2"
"$OUT/test-yudi-icc-owner-epoch-o2"

# Phase C production path (no readiness seam): release_ready stays 0, real
# RPMH attach stays unsupported, no stage31 call.
PROD_SRCS=(test_yudi_phasec_production.c yudi_icc_release_source.c
           yudi_icc_lease.c yudi_gmu31_gate.c yudi_gmu31_xnu.c
           yudi_gmu_evidence_source.c yudi_gmu_log31.c
           yudi_rpmh_adapter.c yudi_rpmh_transport.c yudi_cmd_db.c)
"$CC" "${CFLAGS[@]}" "${PROD_SRCS[@]}" \
  -o "$OUT/test-yudi-phasec-production-san"
"$OUT/test-yudi-phasec-production-san"
"$CC" -std=c11 -O2 -Wall -Wextra -Werror -UNDEBUG \
  -DYUDI_IRS_TRUSTED_PLATFORM \
  -I "$HERE" -I "$ROOT/scripts" "${PROD_SRCS[@]}" \
  -o "$OUT/test-yudi-phasec-production-o2"
"$OUT/test-yudi-phasec-production-o2"

if [ "${YUDI_GPU_CROSS_COMPILE:-1}" = 1 ]; then
  CROSS_CC=${CROSS_CC:-clang}
  TARGET=${CROSS_TARGET:-arm64-apple-ios17.0}
  if command -v "${CROSS_CC%% *}" >/dev/null 2>&1; then
    ARCH="$OUT/arm64"
    mkdir -p "$ARCH"
    NORMAL_OBJ="$ARCH/yudi_icc_release_source.o"
    TRUSTED_OBJ="$ARCH/yudi_icc_release_source-trusted.o"
    "$CROSS_CC" -target "$TARGET" -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding \
      -I "$HERE" -I "$ROOT/scripts" \
      -c "$HERE/yudi_icc_release_source.c" -o "$NORMAL_OBJ"
    "$CROSS_CC" -target "$TARGET" -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding -DYUDI_IRS_TRUSTED_PLATFORM \
      -I "$HERE" -I "$ROOT/scripts" \
      -c "$HERE/yudi_icc_release_source.c" -o "$TRUSTED_OBJ"
    if command -v file >/dev/null 2>&1; then
      file "$NORMAL_OBJ" "$TRUSTED_OBJ"
    fi

    # GNU nm cannot read Mach-O. Prefer llvm-nm (including versioned names),
    # verify it actually parses the object, and only then accept NM.
    nm_candidates=()
    if [ -n "${NM:-}" ]; then nm_candidates+=("$NM"); fi
    nm_candidates+=(llvm-nm llvm-nm-19 nm /usr/lib/llvm-*/bin/llvm-nm)
    NM_BIN=
    for candidate in "${nm_candidates[@]}"; do
      if command -v "$candidate" >/dev/null 2>&1 &&
          "$candidate" -g "$NORMAL_OBJ" >/dev/null 2>&1; then
        NM_BIN=$candidate
        break
      fi
    done
    if [ -z "$NM_BIN" ]; then
      echo "arm64 attach-symbol gate: FAIL (no Mach-O capable nm; set NM=llvm-nm)" >&2
      exit 1
    fi

    normal_symbols=$("$NM_BIN" -g "$NORMAL_OBJ")
    if grep -q 'yudi_irs_attach_snapshot_source' <<<"$normal_symbols"; then
      echo "arm64 attach-symbol gate: FAIL (attach exported without trusted macro)" >&2
      exit 1
    fi
    trusted_symbols=$("$NM_BIN" -g "$TRUSTED_OBJ")
    if ! grep -q 'yudi_irs_attach_snapshot_source' <<<"$trusted_symbols"; then
      echo "arm64 attach-symbol gate: FAIL (trusted object lost attach)" >&2
      exit 1
    fi
    if ! grep -q 'yudi_irs_revalidate' <<<"$normal_symbols"; then
      echo "arm64 revalidate-symbol gate: FAIL (normal stub missing)" >&2
      exit 1
    fi
    if ! grep -q 'yudi_irs_revalidate' <<<"$trusted_symbols"; then
      echo "arm64 revalidate-symbol gate: FAIL (trusted revalidate missing)" >&2
      exit 1
    fi
    for syms in "$normal_symbols" "$trusted_symbols"; do
      if grep -q 'yudi_irs_test_' <<<"$syms"; then
        echo "arm64 readiness-symbol gate: FAIL (test seam in production object)" >&2
        exit 1
      fi
    done
    GATE_OBJ="$ARCH/yudi_gmu31_gate.o"
    "$CROSS_CC" -target "$TARGET" -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding -DYUDI_IRS_TRUSTED_PLATFORM \
      -I "$HERE" -I "$ROOT/scripts" \
      -c "$HERE/yudi_gmu31_gate.c" -o "$GATE_OBJ"
    if command -v file >/dev/null 2>&1; then
      file "$GATE_OBJ"
    fi
    for syms in "$normal_symbols" "$trusted_symbols"; do
      if grep -q 'yudi_gmu31_test_' <<<"$syms"; then
        echo "arm64 gate-symbol gate: FAIL (gate test seam in production object)" >&2
        exit 1
      fi
    done
    gate_symbols=$("$NM_BIN" -g "$GATE_OBJ")
    if grep -q 'yudi_gmu31_test_\|yudi_irs_test_' <<<"$gate_symbols"; then
      echo "arm64 gate-symbol gate: FAIL (test seam in gate production object)" >&2
      exit 1
    fi
    echo "arm64 attach-symbol gate: PASS ($NM_BIN; normal absent, trusted present)"
    echo "arm64 readiness-symbol gate: PASS (no test seam symbols in production objects)"
  else
    printf 'SKIP: arm64 object check (%s not found)\n' "$CROSS_CC" >&2
  fi
fi
