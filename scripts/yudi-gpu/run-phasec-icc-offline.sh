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

run_case test-icc-release-provider -DYUDI_IRS_TRUSTED_PLATFORM \
  test_yudi_icc_release_provider.c yudi_icc_release_provider.c \
  yudi_icc_release_source.c yudi_icc_lease.c yudi_cmd_db.c

run_case test-icc-cmd-plan -DYUDI_IRS_TRUSTED_PLATFORM \
  test_yudi_icc_cmd_plan.c yudi_icc_cmd_plan.c yudi_voter_model.c \
  yudi_icc_release_provider.c yudi_icc_release_source.c \
  yudi_icc_lease.c yudi_cmd_db.c

run_case test-icc-owner-epoch -DYUDI_IRS_TRUSTED_PLATFORM \
  -DYUDI_IRS_HOST_TEST_READINESS -DYUDI_IRS_HOST_TEST_SEAM \
  test_yudi_icc_owner_epoch.c yudi_icc_release_source.c yudi_icc_lease.c

run_case test-gmu31-gate -DYUDI_IRS_TRUSTED_PLATFORM \
  -DYUDI_IRS_HOST_TEST_READINESS -DYUDI_IRS_HOST_TEST_SEAM \
  test_yudi_gmu31_gate.c yudi_icc_release_source.c yudi_icc_lease.c \
  yudi_gmu31_gate.c yudi_gmu31_xnu.c yudi_gmu_evidence_source.c \
  yudi_gmu_log31.c

run_case test-phasec-production -DYUDI_IRS_TRUSTED_PLATFORM \
  test_yudi_phasec_production.c yudi_icc_release_source.c yudi_icc_lease.c \
  yudi_gmu31_gate.c yudi_gmu31_xnu.c yudi_gmu_evidence_source.c \
  yudi_gmu_log31.c yudi_rpmh_adapter.c yudi_rpmh_transport.c yudi_cmd_db.c

run_case test-rpmh-transport \
  test_yudi_rpmh_transport.c yudi_rpmh_transport.c

run_case test-rpmh-adapter -DYUDI_RPMH_ADAPTER_HOST_TEST \
  test_yudi_rpmh_adapter.c yudi_rpmh_adapter.c yudi_cmd_db.c \
  yudi_rpmh_transport.c

run_case test-icc-lease \
  test_yudi_icc_lease.c yudi_icc_lease.c

# Gated ICC -> RPMh commit backend: read-only default, explicit authorization,
# ACK/timeout/partial/duplicate/cleanup fault injection over a simulated RSC
# register window. No real MMIO, no hardware write.
run_case test-icc-commit-rpmh \
  test_yudi_icc_commit_rpmh.c yudi_icc_commit_rpmh.c yudi_icc_commit.c \
  yudi_icc_txn.c yudi_provider_ledger.c yudi_voter_model.c \
  yudi_rpmh_transport.c

# Test seam visibility probes: production headers do not declare the construct
# seam, and test-only headers refuse to compile without all test macros.
PROBE_SEAM="$OUT/probe-production-seam.c"
PROBE_RELEASE_TEST_H="$OUT/probe-release-test-header.c"
PROBE_GATE_TEST_H="$OUT/probe-gate-test-header.c"
PROBE_ADAPTER_TEST_H="$OUT/probe-adapter-test-header.c"
cat > "$PROBE_SEAM" <<'EOF'
#include "yudi_icc_release_source.h"
int main(void)
{
    YudiIccReleaseSource *s = 0;
    return yudi_irs_test_binding_construct(s, 0, 0, 0);
}
EOF
cat > "$PROBE_RELEASE_TEST_H" <<'EOF'
#include "yudi_icc_release_source_test.h"
int main(void) { return 0; }
EOF
cat > "$PROBE_GATE_TEST_H" <<'EOF'
#include "yudi_gmu31_gate_test.h"
int main(void) { return 0; }
EOF
cat > "$PROBE_ADAPTER_TEST_H" <<'EOF'
#include "yudi_rpmh_adapter_test.h"
int main(void) { return 0; }
EOF
if "${CC_CMD[@]}" -std=c11 -Wall -Wextra -Werror \
    -Werror=implicit-function-declaration -I "$HERE" -I "$ROOT/scripts" \
    "$PROBE_SEAM" -o "$OUT/probe-production-seam" >/dev/null 2>&1; then
  echo "production seam visibility probe: FAIL (public header exposes construct)" >&2
  exit 1
fi
for header_probe in "$PROBE_RELEASE_TEST_H" "$PROBE_GATE_TEST_H" \
                    "$PROBE_ADAPTER_TEST_H"; do
  if "${CC_CMD[@]}" -std=c11 -Wall -Wextra -Werror \
      -I "$HERE" -I "$ROOT/scripts" "$header_probe" \
      -o "$OUT/probe-test-header" >/dev/null 2>&1; then
    echo "test header macro probe: FAIL ($header_probe compiled without macros)" >&2
    exit 1
  fi
done
rm -f "$PROBE_SEAM" "$PROBE_RELEASE_TEST_H" "$PROBE_GATE_TEST_H" \
      "$PROBE_ADAPTER_TEST_H" "$OUT/probe-production-seam" \
      "$OUT/probe-test-header"
echo "test seam visibility/header probes: PASS"

if [ "${YUDI_PHASEC_SKIP_MUTATIONS:-0}" != 1 ]; then
  CC="$CC" python3 "$HERE/mutate-yudi-icc-owner-epoch.py"
  CC="$CC" python3 "$HERE/mutate-yudi-rpmh-adapter.py"
  CC="$CC" python3 "$HERE/mutate-yudi-icc-authority-binding.py"
  CC="$CC" python3 "$HERE/mutate-yudi-icc-commit-rpmh.py"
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
      -Wno-incompatible-sysroot -ffreestanding -I "$HERE" -I "$ROOT/scripts" \
      -c yudi_icc_commit_rpmh.c -o "$ARCH/yudi_icc_commit_rpmh.o"
    "${CC_CMD[@]}" -target "$TARGET_OK" -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding -DYUDI_IRS_TRUSTED_PLATFORM \
      -I "$HERE" -I "$ROOT/scripts" -c yudi_gmu31_gate.c \
      -o "$ARCH/yudi_gmu31_gate.o"
    if grep -aq 'yudi_irs_test_' \
        "$ARCH/yudi_icc_release_source.o" \
        "$ARCH/yudi_icc_release_source-trusted.o" \
        "$ARCH/yudi_gmu31_gate.o" \
        "$ARCH/yudi_rpmh_adapter.o" "$ARCH/yudi_icc_commit_rpmh.o"; then
      echo "arm64 readiness-symbol gate: FAIL (ICC test seam in production)" >&2
      exit 1
    fi
    if grep -aq 'yudi_gmu31_test_' \
        "$ARCH/yudi_icc_release_source.o" \
        "$ARCH/yudi_icc_release_source-trusted.o" \
        "$ARCH/yudi_gmu31_gate.o" \
        "$ARCH/yudi_rpmh_adapter.o" "$ARCH/yudi_icc_commit_rpmh.o"; then
      echo "arm64 gate-symbol gate: FAIL (gate test seam in production)" >&2
      exit 1
    fi
    if grep -aq 'yudi_rpmh_adapter_test_' \
        "$ARCH/yudi_icc_release_source.o" \
        "$ARCH/yudi_icc_release_source-trusted.o" \
        "$ARCH/yudi_gmu31_gate.o" \
        "$ARCH/yudi_rpmh_adapter.o" "$ARCH/yudi_icc_commit_rpmh.o"; then
      echo "arm64 adapter-symbol gate: FAIL (adapter test backend in production)" >&2
      exit 1
    fi
    echo "arm64 object/symbol check: PASS (target $TARGET_OK; no yudi_*_test_* in production objects)"
  else
    echo "arm64 object/symbol check: NOT_RUN (no arm64 iOS target)"
  fi
fi
# XNU platform glue stub compile (ICC release XNU provider). Not real XNU.
CXX_CMD=${CXX:-}
if [ -z "$CXX_CMD" ]; then
  case "$CC_CMD" in
    *"ziglang cc"*) CXX_CMD="${CC_CMD%cc}c++" ;;
    *clang*) CXX_CMD="${CC_CMD%clang}clang++" ;;
    *gcc*) CXX_CMD="${CC_CMD%gcc}g++" ;;
    *) CXX_CMD="c++" ;;
  esac
fi
read -r -a CXX_ARR <<< "$CXX_CMD"
if command -v "${CXX_ARR[0]}" >/dev/null 2>&1; then
  if ! "${CXX_ARR[@]}" -std=c++14 -O2 -Wall -Wextra -Werror \
      -Wno-unused-command-line-argument \
      -I "$HERE/test-xnu-stubs/include" -I "$HERE" -I "$ROOT/scripts" \
      -DYUDI_IRS_TRUSTED_PLATFORM \
      -c "$HERE/yudi_icc_release_xnu.cpp" \
      -o "$OUT/yudi_icc_release_xnu_stub.o"; then
    echo "FAIL: ICC release XNU provider stub compile failed" >&2
    exit 1
  fi
  echo "ICC release XNU provider stub compile: PASS (stub headers; NOT real XNU)"
  if ! "${CXX_ARR[@]}" -std=c++14 -O2 -Wall -Wextra -Werror \
      -Wno-unused-command-line-argument \
      -I "$HERE/test-xnu-stubs/include" -I "$HERE" -I "$ROOT/scripts" \
      -c "$HERE/yudi_rpmh_xnu.cpp" \
      -o "$OUT/yudi_rpmh_xnu_stub.o"; then
    echo "FAIL: RPMh XNU backend stub compile failed" >&2
    exit 1
  fi
  echo "RPMh XNU backend stub compile: PASS (stub headers; NOT real XNU)"
else
  echo "NOT_RUN: ICC release XNU provider stub compile (C++ compiler not found)" >&2
fi

# Host execution of the ICC release XNU provider glue over a fake ADT tree and
# a fake read-only cmd-db mapping. Proves the fail-closed reason codes, the
# boot-lifetime poison and the frozen session/topology/cmd-db hashes without a
# device. NOT real XNU and NOT hardware evidence.
if command -v "${CXX_ARR[0]}" >/dev/null 2>&1; then
  xnu_host_build() {
    local tag=$1
    shift
    local -a objs=()
    local src
    for src in yudi_icc_release_provider yudi_icc_release_source \
               yudi_icc_lease yudi_cmd_db yudi_session_id; do
      "${CC_CMD[@]}" -std=c11 -Wall -Wextra -Werror -UNDEBUG "$@" \
        -DYUDI_IRS_TRUSTED_PLATFORM -I "$HERE" -I "$ROOT/scripts" \
        -c "$HERE/$src.c" -o "$OUT/$src-xnu-host-$tag.o"
      objs+=("$OUT/$src-xnu-host-$tag.o")
    done
    "${CXX_ARR[@]}" -std=c++14 -Wall -Wextra -Werror -UNDEBUG "$@" \
      -DYUDI_IRS_TRUSTED_PLATFORM \
      -I "$HERE/test-xnu-stubs/include" -I "$HERE" -I "$ROOT/scripts" \
      "$HERE/test_yudi_icc_release_xnu_host.cpp" \
      "$HERE/yudi_icc_release_xnu.cpp" "${objs[@]}" \
      -o "$OUT/test-icc-release-xnu-host-$tag"
  }
  xnu_host_build san "${SAN_FLAGS[@]}"
  "$OUT/test-icc-release-xnu-host-san"
  xnu_host_build o2 -O2
  "$OUT/test-icc-release-xnu-host-o2"
else
  echo "NOT_RUN: ICC release XNU host ADT test (C++ compiler not found)" >&2
fi

# Host execution of the real RPMh XNU MMIO backend: fake ADT tree, fake DRV
# window, virtual time. Proves bind/error codes, mapped read/write and the
# bounded completion wait refusing fake success. NOT real XNU/hardware.
if command -v "${CXX_ARR[0]}" >/dev/null 2>&1; then
  rpmh_xnu_host_build() {
    local tag=$1
    shift
    local -a objs=()
    local src
    for src in yudi_icc_release_provider yudi_icc_release_source \
               yudi_icc_lease yudi_cmd_db yudi_session_id yudi_rpmh_transport \
               yudi_gmu31_rpmh_ready yudi_gmu31_ready; do
      "${CC_CMD[@]}" -std=c11 -Wall -Wextra -Werror -UNDEBUG "$@" \
        -DYUDI_IRS_TRUSTED_PLATFORM -I "$HERE" -I "$ROOT/scripts" \
        -c "$HERE/$src.c" -o "$OUT/$src-rpmh-xnu-host-$tag.o"
      objs+=("$OUT/$src-rpmh-xnu-host-$tag.o")
    done
    "${CXX_ARR[@]}" -std=c++14 -Wall -Wextra -Werror -UNDEBUG "$@" \
      -Wno-unused-command-line-argument -DYUDI_IRS_TRUSTED_PLATFORM \
      -I "$HERE/test-xnu-stubs/include" -I "$HERE" -I "$ROOT/scripts" \
      "$HERE/test_yudi_rpmh_xnu_host.cpp" \
      "$HERE/yudi_rpmh_xnu.cpp" "$HERE/yudi_gmu31_rpmh_ready_xnu.cpp" \
      "$HERE/yudi_icc_release_xnu.cpp" \
      "${objs[@]}" -o "$OUT/test-rpmh-xnu-host-$tag"
  }
  rpmh_xnu_host_build san "${SAN_FLAGS[@]}"
  "$OUT/test-rpmh-xnu-host-san"
  rpmh_xnu_host_build o2 -O2
  "$OUT/test-rpmh-xnu-host-o2"
else
  echo "NOT_RUN: RPMh XNU host ADT/MMIO test (C++ compiler not found)" >&2
fi

echo "phase C offline tests: PASS"
