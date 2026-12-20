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

# Anti-forgery gate for this stage: production sources may not grow a test
# symbol, a host-test seam, a ready registry write, a prepared=1 or a default-on
# stage31 boot argument. The mutation suite proves every rule can turn red.
python3 "$HERE/check-stage31-no-forgery.py"
python3 "$HERE/test-stage31-no-forgery.py"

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

# Platform-resolution diagnostics: the real yudi_gmu31_platform_xnu.cpp over a
# fake ADT tree, plus the one-shot line and its formatter. Sanitizer use is
# attempted and reported, never assumed.
detect_cxx() {
  local candidate
  for candidate in "${CXX:-}" clang++ g++ c++ "python3 -m ziglang c++"; do
    [ -n "$candidate" ] || continue
    local words
    read -r -a words <<< "$candidate"
    if command -v "${words[0]}" >/dev/null 2>&1; then
      case "$candidate" in
        "python3 -m ziglang c++")
          python3 -m ziglang version >/dev/null 2>&1 || continue ;;
      esac
      printf '%s' "$candidate"
      return 0
    fi
  done
  return 1
}

if CXX_CMD=$(detect_cxx); then
  read -r -a CXX_ARR <<< "$CXX_CMD"
  DIAG_OUT=$OUT/diag
  mkdir -p "$DIAG_OUT"
  DIAG_SRCS=(yudi_gmu31_platform yudi_gmu31_stage5 yudi_gmu31_ready
             yudi_gmu_platform yudi_gmu31_diag yudi_gmu31_cx_read
             yudi_gmu31_cx_enable yudi_gmu31_clock_ready
             yudi_gmu31_clk_read_ext yudi_gmu31_clock_write)

  build_diag() {
    local output=$1
    shift
    local objects=()
    local src
    for src in "${DIAG_SRCS[@]}"; do
      "${CC_ARR[@]}" -std=c11 "$@" -Wall -Wextra -Werror \
        -I "$HERE" -I "$ROOT/scripts" \
        -c "$HERE/$src.c" -o "$DIAG_OUT/$src.o" || return 1
      objects+=("$DIAG_OUT/$src.o")
    done
    "${CXX_ARR[@]}" -std=c++14 "$@" -Wall -Wextra -Werror \
      -I "$HERE/test-xnu-stubs/include" -I "$HERE" -I "$ROOT/scripts" \
      "$HERE/test_yudi_gmu31_platform_diag_host.cpp" \
      "$HERE/yudi_gmu31_platform_xnu.cpp" \
      "$HERE/yudi_gmu31_cx_read_xnu.cpp" \
      "$HERE/yudi_gmu31_cx_enable_xnu.cpp" \
      "$HERE/yudi_gmu31_clock_ready_xnu.cpp" \
      "$HERE/yudi_gmu31_clk_read_ext_xnu.cpp" \
      "$HERE/yudi_gmu31_clock_write_xnu.cpp" "${objects[@]}" -o "$output"
  }

  # Sanitizers are probed, not assumed: zig links -fsanitize=address but does
  # not enforce it, so a linked binary alone is NOT_RUN, never a pass.
  cat > "$DIAG_OUT/ubsan-probe.c" <<'EOF'
int main(void)
{
    int x = 2147483647;
    x += 1;
    return x == 0 ? 0 : 0;
}
EOF
  cat > "$DIAG_OUT/asan-probe.c" <<'EOF'
#include <stdlib.h>
int main(void)
{
    char *p = malloc(4);
    if (!p) return 0;
    p[4] = 1;
    free(p);
    return 0;
}
EOF
  DIAG_SAN=UBSan
  DIAG_SAN_FLAGS=(-fsanitize=undefined -fno-sanitize-recover=all)
  if "${CC_ARR[@]}" -std=c11 -fsanitize=undefined -fno-sanitize-recover=all \
      "$DIAG_OUT/ubsan-probe.c" -o "$DIAG_OUT/ubsan-probe" >/dev/null 2>&1; then
    set +e
    ubsan_rc=$(bash -c '"$1" >/dev/null 2>&1; printf "%s" "$?"' \
      _ "$DIAG_OUT/ubsan-probe" 2>/dev/null)
    set -e
    if [ "$ubsan_rc" -eq 0 ]; then
      DIAG_SAN=plain
      DIAG_SAN_FLAGS=()
      echo "NOT_RUN: platform diag UBSan (compiler links but does not enforce -fsanitize=undefined)" >&2
    fi
  else
    DIAG_SAN=plain
    DIAG_SAN_FLAGS=()
    echo "NOT_RUN: platform diag UBSan (runtime unavailable)" >&2
  fi
  if [ "$DIAG_SAN" = UBSan ] &&
     "${CC_ARR[@]}" -std=c11 -fsanitize=address "$DIAG_OUT/asan-probe.c" \
      -o "$DIAG_OUT/asan-probe" >/dev/null 2>&1; then
    set +e
    asan_rc=$(bash -c '"$1" >/dev/null 2>&1; printf "%s" "$?"' \
      _ "$DIAG_OUT/asan-probe" 2>/dev/null)
    set -e
    if [ "$asan_rc" -ne 0 ]; then
      DIAG_SAN=ASan+UBSan
      DIAG_SAN_FLAGS=(-fsanitize=address,undefined -fno-sanitize-recover=all)
    else
      echo "NOT_RUN: platform diag ASan (compiler links but does not enforce -fsanitize=address)" >&2
    fi
  elif [ "$DIAG_SAN" = UBSan ]; then
    echo "NOT_RUN: platform diag ASan (runtime unavailable)" >&2
  fi

  if build_diag "$DIAG_OUT/test-diag-san" "${DIAG_SAN_FLAGS[@]}" \
      2>"$DIAG_OUT/san-build.log"; then
    DIAG_BIN=$DIAG_OUT/test-diag-san
  else
    DIAG_SAN=plain
    build_diag "$DIAG_OUT/test-diag" || {
      echo "FAIL: platform diag host test did not build" >&2
      exit 1
    }
    DIAG_BIN=$DIAG_OUT/test-diag
    echo "NOT_RUN: platform diag UBSan build (plain build used)" >&2
  fi

  "$DIAG_BIN" > "$DIAG_OUT/run.log" || {
    cat "$DIAG_OUT/run.log" >&2
    echo "FAIL: platform diag host test failed" >&2
    exit 1
  }
  grep -qx 'PASS: 7 GMU31 platform diag host cases' "$DIAG_OUT/run.log" || {
    cat "$DIAG_OUT/run.log" >&2
    echo "FAIL: platform diag cases did not reach their sentinel" >&2
    exit 1
  }
  grep -qx 'PASS: 7 GMU31 platform diag unit checks' "$DIAG_OUT/run.log" || {
    cat "$DIAG_OUT/run.log" >&2
    echo "FAIL: platform diag unit checks did not reach their sentinel" >&2
    exit 1
  }
  echo "PASS: GMU31 platform diag host test (7 cases + 7 unit checks; $DIAG_SAN)"

  # Minimal link case: the force-loaded archive reaches the kernel link as a
  # whole, so the glue and its diagnostic module must close together. Runs the
  # real link twice (with and without yudi_gmu31_diag.o).
  set +e
  CC="$CC_CMD" CXX="$CXX_CMD" python3 "$HERE/test-stage31-diag-link.py"
  link_rc=$?
  set -e
  case "$link_rc" in
    0) ;;
    77) echo "NOT_RUN: stage31 diagnostic minimal link case (no C/C++ compiler)" >&2 ;;
    *) echo "FAIL: stage31 diagnostic minimal link case" >&2; exit 1 ;;
  esac
else
  echo "NOT_RUN: GMU31 platform diag host test (C++ compiler not found)" >&2
fi
