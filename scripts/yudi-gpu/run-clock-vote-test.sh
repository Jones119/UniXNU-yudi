#!/bin/bash
# Host test for the clock common-CX-vote lease adapter.
#
# Linux lld/GNU ld only apply --wrap to undefined symbols. Here the wrapped
# functions are defined in objects in the same link, so the probe uses
# objcopy symbol renames instead:
#   - provider objects export __real_<symbol>
#   - caller objects reference __wrap_<symbol>
# Production sources are not modified.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT="${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}/clock-vote"
CC=${CC:-clang}
LINK_CC=${LINK_CC:-$CC}
mkdir -p "$OUT"

FLAGS=(-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined
       -fno-omit-frame-pointer -I "$ROOT/scripts" -I "$HERE")

objcopy_cmd()
{
    if [ -n "${OBJCOPY:-}" ]; then
        "$OBJCOPY" "$@"
    elif command -v llvm-objcopy >/dev/null 2>&1; then
        llvm-objcopy "$@"
    elif command -v objcopy >/dev/null 2>&1; then
        objcopy "$@"
    elif command -v xcrun >/dev/null 2>&1; then
        xcrun llvm-objcopy "$@"
    else
        echo "clock-vote: set OBJCOPY to objcopy/llvm-objcopy" >&2
        exit 1
    fi
}

rename_symbols()
{
    local obj=$1
    shift
    local args=()
    local pair
    for pair in "$@"; do
        args+=(--redefine-sym "$pair")
    done
    objcopy_cmd "${args[@]}" "$obj"
}

"$CC" "${FLAGS[@]}" -c "$ROOT/scripts/test-yudi-clock-vote.c" \
    -o "$OUT/test.o"
"$CC" "${FLAGS[@]}" -c "$HERE/yudi_cx_lease.c" -o "$OUT/cx_lease.o"
"$CC" "${FLAGS[@]}" -c "$HERE/yudi_cx_power.c" -o "$OUT/cx_power.o"
"$CC" "${FLAGS[@]}" -c "$ROOT/scripts/yudi_rsc_runtime.c" \
    -o "$OUT/runtime.o"
"$CC" "${FLAGS[@]}" -c "$HERE/yudi_icc_lease.c" -o "$OUT/icc_lease.o"

# Providers become __real_* (including their internal calls).
rename_symbols "$OUT/cx_power.o" \
    yudi_rsc_find_active_tcs=__real_yudi_rsc_find_active_tcs \
    yudi_rsc_find_active_tcs_filtered=__real_yudi_rsc_find_active_tcs_filtered \
    yudi_rsc_send_single=__real_yudi_rsc_send_single
rename_symbols "$OUT/runtime.o" \
    yudi_rsc_runtime_acquire=__real_yudi_rsc_runtime_acquire \
    yudi_rsc_runtime_bind=__real_yudi_rsc_runtime_bind \
    yudi_rsc_runtime_release=__real_yudi_rsc_runtime_release

# Callers reference the probe's __wrap_* entry points.
for obj in "$OUT/test.o" "$OUT/cx_lease.o"; do
    rename_symbols "$obj" \
        yudi_rsc_find_active_tcs=__wrap_yudi_rsc_find_active_tcs \
        yudi_rsc_find_active_tcs_filtered=__wrap_yudi_rsc_find_active_tcs_filtered \
        yudi_rsc_send_single=__wrap_yudi_rsc_send_single \
        yudi_rsc_runtime_acquire=__wrap_yudi_rsc_runtime_acquire \
        yudi_rsc_runtime_bind=__wrap_yudi_rsc_runtime_bind \
        yudi_rsc_runtime_release=__wrap_yudi_rsc_runtime_release
done

"$LINK_CC" "${FLAGS[@]}" "$OUT/test.o" "$OUT/cx_lease.o" \
    "$OUT/cx_power.o" "$OUT/runtime.o" "$OUT/icc_lease.o" -pthread \
    -o "$OUT/test-clock-vote"
"$OUT/test-clock-vote"

echo "PASS: clock common CX vote (objcopy-linked probe)"
