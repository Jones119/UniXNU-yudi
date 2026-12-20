#!/bin/bash
# Stage 10 offline wrap-up: bounded stability, error injection and mutation
# proof. Host-only; never touches a device, MMIO, RPMh/RSC hardware, HFI queue,
# Metal/IOGPU service, Turnip driver or firmware framebuffer.
#
# Runs six stage10 matrices under a probed sanitizer:
#   - RPMh transport faults + a fixed-seed 4096-iteration loop;
#   - ICC commit second-payload failure and ICC RPMh duplicate/poison;
#   - ICC release-authority replay/generation/session/partial/hash/poison;
#   - SMMU stream conflicts/fault/detach, CP verify token and ZAP retention;
#   - stage 9 IOGPU/GOP/Turnip failures;
#   - stage31/32 HFI preparation codes.
# Every matrix is then repeated in fresh processes to catch state leaks.
# The stage31 one-shot/retained and stage32 -4-after-stage31 behaviour is
# asserted by the existing wiring suites, which this runner requires to pass.
#
# Exit codes: 0 = passed (NOT_RUN lines are explicit), 1 = failed,
#             77 = no C compiler, so the C matrices were not executed.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
case "${YUDI_GPU_BUILD:-}" in
  "") OUT_BASE="$ROOT/build/yudi-gpu-host" ;;
  /*) OUT_BASE="$YUDI_GPU_BUILD" ;;
  *) OUT_BASE="$PWD/$YUDI_GPU_BUILD" ;;
esac
OUT="$OUT_BASE/stage10"
REPEATS=${STAGE10_REPEATS:-20}
CC=${CC-cc}
CC_ARR=()
if [ -n "$CC" ]; then
  read -r -a CC_ARR <<< "$CC"
fi
mkdir -p "$OUT"
cd "$HERE"

if [ "${#CC_ARR[@]}" -eq 0 ] ||
   ! command -v "${CC_ARR[0]}" >/dev/null 2>&1; then
  printf 'NOT_RUN: no C compiler (%s); stage10 C matrices were not executed\n' \
    "$CC" >&2
  exit 77
fi

# Probe, do not assume: zig links ASan but does not enforce it, so a linked
# binary is not coverage. UBSan is the mandatory fallback; a plain build is
# reported as NOT_RUN rather than silently counted as sanitized.
cat > "$OUT/asan-probe.c" <<'EOF'
#include <stdlib.h>
int main(void) { char *p = malloc(4); if (!p) return 0; p[4] = 1; free(p); return 0; }
EOF
cat > "$OUT/ubsan-probe.c" <<'EOF'
int main(void) { int x = 2147483647; x += 1; return x != 0 ? 0 : 1; }
EOF
SAN_FLAGS=()
SAN_STATE=plain
if "${CC_ARR[@]}" -std=c11 -fsanitize=address -fno-sanitize-recover=all \
    "$OUT/asan-probe.c" -o "$OUT/asan-probe" >/dev/null 2>&1; then
  if ! "$OUT/asan-probe" >/dev/null 2>&1; then
    echo "ASan self-check: PASS (heap overflow reported)"
    SAN_STATE=ASan+UBSan
    SAN_FLAGS=(-fsanitize=address,undefined -fno-sanitize-recover=all
               -fno-omit-frame-pointer)
  else
    echo "NOT_RUN: ASan (compiler links but does not enforce -fsanitize=address)"
  fi
else
  echo "NOT_RUN: ASan (no address sanitizer runtime)"
fi
if [ "$SAN_STATE" = plain ]; then
  if "${CC_ARR[@]}" -std=c11 -fsanitize=undefined -fno-sanitize-recover=all \
      "$OUT/ubsan-probe.c" -o "$OUT/ubsan-probe" >/dev/null 2>&1; then
    if ! UBSAN_OPTIONS=halt_on_error=1 "$OUT/ubsan-probe" >/dev/null 2>&1; then
      echo "UBSan self-check: PASS (forced)"
      SAN_STATE=UBSan
      SAN_FLAGS=(-fsanitize=undefined -fno-sanitize-recover=all
                 -fno-omit-frame-pointer)
    else
      echo "NOT_RUN: UBSan (compiler links but does not report signed overflow)"
    fi
  else
    echo "NOT_RUN: UBSan (runtime unavailable)"
  fi
fi
if [ "$SAN_STATE" = plain ]; then
  echo "NOT_RUN: no enforcing sanitizer; matrices still run but UB coverage is absent"
fi
rm -f "$OUT/asan-probe.c" "$OUT/ubsan-probe.c" "$OUT/asan-probe" \
      "$OUT/ubsan-probe"

CFLAGS=(-std=c11 -Wall -Wextra -Werror -UNDEBUG "${SAN_FLAGS[@]}"
        -I "$HERE" -I "$ROOT/scripts")

build_run() {
  local name=$1
  shift
  local output="$OUT/$name"
  local log="$OUT/$name.log"
  "${CC_ARR[@]}" "${CFLAGS[@]}" "$@" -o "$output"
  "$output" > "$log"
  cat "$log"
  local i
  for ((i = 1; i < REPEATS; ++i)); do
    "$output" > /dev/null
  done
  printf 'stage10: %s repeated %d times\n' "$name" "$REPEATS"
}

build_run test-stage10-rpmh test_yudi_stage10_rpmh_matrix.c \
  yudi_rpmh_transport.c
build_run test-stage10-icc test_yudi_stage10_icc_matrix.c \
  yudi_icc_commit.c yudi_icc_txn.c yudi_provider_ledger.c \
  yudi_voter_model.c yudi_icc_commit_rpmh.c yudi_rpmh_transport.c
build_run test-stage10-icc-authority test_yudi_stage10_icc_authority_matrix.c \
  yudi_icc_release_provider.c yudi_icc_release_source.c yudi_icc_lease.c \
  yudi_cmd_db.c
build_run test-stage10-smmu-cp test_yudi_stage10_smmu_cp_matrix.c \
  yudi_smmu_streams.c yudi_stage8_authority.c yudi_cp_microcode.c yudi_zap.c
build_run test-stage10-stage9 test_yudi_stage10_stage9_matrix.c \
  yudi_iogpu_abi.c yudi_gop_present.c yudi_turnip_abi.c \
  yudi_stage9_authority.c
build_run test-stage10-hfi-prep test_yudi_stage10_hfi_prep_matrix.c \
  yudi_gmu31_hfi_prep.c yudi_hfi.c yudi_hfi_contract.c yudi_gmu_platform.c

# The stage31/32 wiring behaviour suites own the single-attempt/retained and
# stage32 -4-after-stage31 assertions; require their PASS sentinels here.
DELEGATED="$OUT/delegated"
mkdir -p "$DELEGATED"
for suite in stage31 stage32; do
  log="$OUT/$suite-wiring.log"
  CC="$CC" YUDI_GPU_BUILD="$DELEGATED" YUDI_GPU_CROSS_COMPILE=0 \
    bash "$HERE/run-$suite-wiring-tests.sh" > "$log" 2>&1
  grep -q "PASS: $suite wiring candidate suite" "$log" || {
    cat "$log" >&2
    printf 'FAIL: %s wiring suite did not reach its PASS sentinel\n' "$suite" \
      >&2
    exit 1
  }
  printf 'stage10: %s wiring suite PASS (scenario assertions inside the suite)\n' \
    "$suite"
done
# The wiring suites take stage32 rc=-4 as a scenario input and assert that no
# stage31 call happened; they do not prove the stage31-failure -> stage32 -4
# causality. That causal assertion lives in the board-archive suite, which this
# entry point does not run.
printf 'NOT_RUN: stage32 -4-after-stage31 causality (board-archive suite not executed here; wiring suites take -4 as input)\n'

# Mutation proof: every matrix guard must be able to turn red.
set +e
CC="$CC" python3 "$HERE/mutate-stage10-matrix.py"
MUT_RC=$?
set -e
case "$MUT_RC" in
  0) ;;
  77) echo "NOT_RUN: stage10 mutations (no C compiler)" >&2 ;;
  *) echo "FAIL: stage10 mutation survivors" >&2; exit 1 ;;
esac

# Evidence record consistency: format/semantics/uniqueness only. This does not
# change a conclusion and is not a hardware test. The negative test proves the
# eligibility guard catches 1, 1u, 2, 0x1 and true, not only "= 1". A missing
# `stage31_eligible=0;` anchor is record drift, so that negative test exits 1
# here instead of 77: it can never be reported as "no C compiler".
python3 "$HERE/check-evidence-consistency.py" --porting "$ROOT/porting.toml"
python3 "$HERE/test-check-evidence-consistency.py"

printf 'PASS: stage10 offline wrap-up (sanitizer=%s, repeats=%d, rpmh_iterations=4096)\n' \
  "$SAN_STATE" "$REPEATS"
