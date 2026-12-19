#!/bin/bash
# GMU31 read-only owner observation core: host build and unit tests.
#
# Self-contained on purpose: no UniXNU checkout, no firmware cache, no network
# and no device access, so this gate can run anywhere the C compiler is
# available. It also lints the two probe files for the property the module
# claims: no function pointer parameter of any kind, therefore no write
# callback, and no reference to the owner readiness registry.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}
CC=${CC:-clang}
mkdir -p "$OUT"

PROBE_H=$HERE/yudi_gmu31_owner_probe.h
PROBE_C=$HERE/yudi_gmu31_owner_probe.c
TEST_C=$HERE/test_yudi_gmu31_owner_probe.c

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

SAN=${YUDI_OWNER_PROBE_SAN:-undefined}
case "$SAN" in
  undefined) SAN_FLAGS="-fsanitize=undefined -fno-sanitize-recover=undefined" ;;
  address,undefined) SAN_FLAGS="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer" ;;
  none) SAN_FLAGS="" ;;
  *) echo "YUDI_OWNER_PROBE_SAN must be undefined, address,undefined or none" >&2
     exit 2 ;;
esac

BIN=$OUT/test-yudi-gmu31-owner-probe
# shellcheck disable=SC2086
"$CC" -std=c11 -Wall -Wextra -Werror $SAN_FLAGS -I "$HERE" \
  "$TEST_C" "$PROBE_C" "$HERE/yudi_gmu31_ready.c" \
  -o "$BIN"
"$BIN"
echo "owner probe host gate: PASS (sanitizer=$SAN)"
