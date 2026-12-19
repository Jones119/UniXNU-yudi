#!/bin/bash
# GMU31 read-only owner observation core: host build and unit tests.
#
# Self-contained on purpose: no UniXNU checkout, no firmware cache, no network
# and no device access, so this gate can run anywhere the C compiler is
# available. It also lints the two probe files for the property the module
# claims: no function pointer parameter of any kind, therefore no write
# callback, and no reference to the owner readiness registry.
#
# A missing C compiler is reported as NOT_RUN (77) after the two offline lints,
# not as a pass, so a shared host suite can skip instead of turning red.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
# Resolve the build root before changing directory: a relative YUDI_GPU_BUILD
# must stay relative to the caller, not to this script.
OUT_BASE=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}
case "$OUT_BASE" in
  /*) ;;
  *) OUT_BASE="$PWD/$OUT_BASE" ;;
esac
OUT="$OUT_BASE"
# Unset CC means the default compiler; an explicitly empty CC stays empty and
# is reported as NOT_RUN instead of silently falling back.
CC=${CC-cc}

PROBE_H=yudi_gmu31_owner_probe.h
PROBE_C=yudi_gmu31_owner_probe.c
TEST_C=test_yudi_gmu31_owner_probe.c

# Compile from this directory: the lint and build below use bare file names, so
# the gate must not depend on the caller's cwd (repo root, run-host-tests.sh,
# CI).
cd "$HERE"
for f in "$PROBE_H" "$PROBE_C" "$TEST_C"; do
  if [ ! -f "$f" ]; then
    echo "missing $f" >&2
    exit 2
  fi
done

# Lint 1: no function pointer declaration in the production pair. A write
# callback would have to be one, so its absence is checkable. The pattern needs
# the parameter list that follows a declarator, so a plain dereference such as
# "(*probe)" does not match.
if grep -nE '\([[:space:]]*\*[[:space:]]*[A-Za-z_][A-Za-z0-9_]*[[:space:]]*\)[[:space:]]*\(' \
    "$PROBE_H" "$PROBE_C"; then
  echo "owner probe core declares a function pointer; it must not" >&2
  exit 3
fi

# Lint 2: the core must not mention the readiness registry beyond naming bits,
# and must never call the report entry that could set one.
if grep -nE 'ready_report|gReadyMask|prepared' "$PROBE_C"; then
  echo "owner probe core references readiness state; it must not" >&2
  exit 4
fi

if ! command -v "$CC" >/dev/null 2>&1; then
  printf 'NOT_RUN: no C compiler (%s); owner probe C host tests were not executed\n' \
    "$CC" >&2
  exit 77
fi

SAN=${YUDI_OWNER_PROBE_SAN:-undefined}
case "$SAN" in
  undefined) SAN_FLAGS="-fsanitize=undefined -fno-sanitize-recover=undefined" ;;
  address,undefined) SAN_FLAGS="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer" ;;
  none) SAN_FLAGS="" ;;
  *) echo "YUDI_OWNER_PROBE_SAN must be undefined, address,undefined or none" >&2
     exit 2 ;;
esac

# The sanitizer flags are only effective where the toolchain instruments them.
# zig 0.16 instruments UBSan but not ASan, so "flag present" must never be read
# as "ASan coverage exists" in the result log.
printf 'note: sanitizer=%s; flag presence is not proof of instrumentation\n' \
  "$SAN"

mkdir -p "$OUT"
BIN=$OUT/test-yudi-gmu31-owner-probe
# shellcheck disable=SC2086
"$CC" -std=c11 -Wall -Wextra -Werror $SAN_FLAGS -I "$HERE" \
  "$TEST_C" "$PROBE_C" yudi_gmu31_ready.c \
  -o "$BIN"
"$BIN"
echo "owner probe host gate: PASS (sanitizer=$SAN)"
