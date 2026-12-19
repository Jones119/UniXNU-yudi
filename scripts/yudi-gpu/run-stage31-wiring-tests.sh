#!/bin/bash
# Host-only checks for the stage31-only XNU wiring candidate.
#
# Runs the insertion-script tests (pure Python) and then, when a C compiler is
# available, the behavior test of the exact inserted block: boot-arg negatives,
# single attempt, retained failure without retry and stage32 unreachability.
# Never touches a device, kernel image or real XNU tree.
# Exit codes: 0 = passed (NOT_RUN lines are explicit), 1 = failed,
#             77 = required toolchain/runtime NOT_RUN.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}/stage31-wiring
CC_CMD=${CC:-clang}
read -r -a CC_ARR <<< "$CC_CMD"
NOT_RUN_EXIT=77
SAN_STATUS=none
mkdir -p "$OUT"

python3 "$HERE/test-stage31-wiring-script.py"

if ! command -v "${CC_ARR[0]}" >/dev/null 2>&1; then
  echo "NOT_RUN: C compiler not found: ${CC_ARR[0]}" >&2
  exit "$NOT_RUN_EXIT"
fi

# Emit the exact block the script inserts; the C test includes it verbatim.
python3 - "$HERE/apply-stage31-wiring.py" "$OUT/stage31_block.inc" <<'PY'
import importlib.util
import sys

spec = importlib.util.spec_from_file_location("apply_stage31_wiring", sys.argv[1])
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
with open(sys.argv[2], "w", encoding="utf-8", newline="\n") as handle:
    handle.write(module.STAGE31_BLOCK)
PY

COMMON=(-std=c11 -Wall -Wextra -Werror -O2 -D__arm64__ -Dweak_import=weak
        -I "$OUT" -I "$HERE")
SAN=(-fsanitize=undefined -fno-sanitize-recover=all)

build() {
  local output=$1
  shift
  "${CC_ARR[@]}" "$@" -o "$output"
}

if build "$OUT/test-stage31-wiring" "${COMMON[@]}" "${SAN[@]}" \
    "$HERE/test_yudi_gmu31_stage31_wiring.c" \
    "$HERE/test_yudi_gmu31_stage31_wiring_stub.c" 2>"$OUT/san-build.log"; then
  SAN_STATUS=UBSan
  build "$OUT/test-stage31-wiring-entry-absent" "${COMMON[@]}" "${SAN[@]}" \
    -DYUDI_STAGE31_STUB_PRESENT=0 \
    "$HERE/test_yudi_gmu31_stage31_wiring.c" \
    "$HERE/test_yudi_gmu31_stage31_wiring_stub.c"
else
  echo "NOT_RUN: UBSan runtime unavailable (plain build used)" >&2
  build "$OUT/test-stage31-wiring" "${COMMON[@]}" \
    "$HERE/test_yudi_gmu31_stage31_wiring.c" \
    "$HERE/test_yudi_gmu31_stage31_wiring_stub.c"
  build "$OUT/test-stage31-wiring-entry-absent" "${COMMON[@]}" \
    -DYUDI_STAGE31_STUB_PRESENT=0 \
    "$HERE/test_yudi_gmu31_stage31_wiring.c" \
    "$HERE/test_yudi_gmu31_stage31_wiring_stub.c"
fi

expect() {
  local scenario=$1
  local pattern=$2
  local output
  output=$("$OUT/test-stage31-wiring" "$scenario")
  if ! grep -Eq "$pattern" <<< "$output"; then
    printf 'FAIL: %s did not print %s\n%s\n' "$scenario" "$pattern" "$output" >&2
    exit 1
  fi
}

expect_quiet() {
  local scenario=$1
  local output
  output=$("$OUT/test-stage31-wiring" "$scenario")
  if grep -q "yudi-gmu31:" <<< "$output"; then
    printf 'FAIL: %s entered the stage31 block\n%s\n' "$scenario" "$output" >&2
    exit 1
  fi
  grep -q "stage31_calls=0 stage32_calls=0" <<< "$output" || {
    printf 'FAIL: %s call counts\n%s\n' "$scenario" "$output" >&2
    exit 1
  }
}

# Default off: absent, 0, 2 and -1 must not reach stage31.
expect_quiet absent
expect_quiet zero
expect_quiet two
expect_quiet negative

# One attempt; success is not repeated and never mentions a stage32 call.
expect once-ok "stage31 rc=0 stage32=unwired stage31_release_eligible=0"
expect once-ok "one-shot already attempted=1"
expect once-ok "stage31_calls=1 stage32_calls=0"

# Failure is retained for the boot and never retried.
expect once-fail "stage31 rc=-23 retained=1 stage32=unwired"
expect once-fail "one-shot already attempted=1 retained=1"
expect once-fail "stage31_calls=1 stage32_calls=0"

# Weak entry absent: fail closed with retained, no call.
absent_output=$("$OUT/test-stage31-wiring-entry-absent" entry-absent)
grep -q "stage31 entry absent; retained=1 stage32=unwired" <<< "$absent_output" || {
  printf 'FAIL: weak entry-absent path\n%s\n' "$absent_output" >&2
  exit 1
}
grep -q "stage31_calls=0 stage32_calls=0" <<< "$absent_output" || {
  printf 'FAIL: weak entry-absent counts\n%s\n' "$absent_output" >&2
  exit 1
}

echo "PASS: stage31 wiring candidate suite ($SAN_STATUS; host-only, no device)"
