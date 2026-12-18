#!/bin/bash
# Host-only checks for the stage40 read-only census board registration.
# Never touches a device, kernel image, archive or board config.
# Exit codes: 0 = required host checks passed; 1 = failure; 77 = toolchain NOT_RUN.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}/stage40-board
CC_CMD=${CC:-clang}
read -r -a CC_ARR <<< "$CC_CMD"
NOT_RUN_EXIT=77
mkdir -p "$OUT"

if ! command -v "${CC_ARR[0]}" >/dev/null 2>&1; then
  echo "NOT_RUN: C compiler not found: ${CC_ARR[0]}" >&2
  exit "$NOT_RUN_EXIT"
fi

# Detect sanitizer enforcement instead of assuming compiler support.
cat > "$OUT/ubsan-probe.c" <<'EOF'
int main(void) { int x = 2147483647; x += 1; return x == 0 ? 0 : 0; }
EOF
cat > "$OUT/asan-probe.c" <<'EOF'
#include <stdlib.h>
int main(void) { char *p = malloc(4); if (!p) return 0; p[4] = 1; free(p); return 0; }
EOF
if ! "${CC_ARR[@]}" -std=c11 -fsanitize=undefined -fno-sanitize-recover=all \
    "$OUT/ubsan-probe.c" -o "$OUT/ubsan-probe" >/dev/null 2>&1; then
  echo "NOT_RUN: UBSan runtime unavailable" >&2
  exit "$NOT_RUN_EXIT"
fi
set +e
"$OUT/ubsan-probe" >/dev/null 2>&1
ubsan_rc=$?
set -e
if [ "$ubsan_rc" -eq 0 ]; then
  echo "NOT_RUN: UBSan instrumentation not enforced" >&2
  exit "$NOT_RUN_EXIT"
fi
ASAN_AVAILABLE=0
if "${CC_ARR[@]}" -std=c11 -fsanitize=address -fno-sanitize-recover=all \
    "$OUT/asan-probe.c" -o "$OUT/asan-probe" >/dev/null 2>&1; then
  set +e
  "$OUT/asan-probe" >/dev/null 2>&1
  asan_rc=$?
  set -e
  if [ "$asan_rc" -ne 0 ]; then ASAN_AVAILABLE=1; fi
fi
if [ "$ASAN_AVAILABLE" -eq 1 ]; then
  SAN_FLAGS=(-fsanitize=address,undefined -fno-sanitize-recover=all
             -fno-omit-frame-pointer)
  echo "SANITIZER: ASan+UBSan enforced"
else
  SAN_FLAGS=(-fsanitize=undefined -fno-sanitize-recover=all
             -fno-omit-frame-pointer)
  echo "NOT_RUN: ASan (compiler does not link/enforce -fsanitize=address)"
  echo "SANITIZER: UBSan only"
fi

python3 "$HERE/test_stage40_board_contract.py"

COMMON=(-std=c11 -Wall -Wextra -Werror "${SAN_FLAGS[@]}"
        -I "$HERE" -I "$ROOT/scripts" -I "$ROOT/scripts/yudi-gpu")
CORE=("$HERE/yudi_stage40_platform.c"
      "$HERE/yudi_stage40_mmio.c"
      "$HERE/yudi_icc.c"
      "$HERE/yudi_cmd_db.c"
      "$HERE/yudi_cx_power.c")

"${CC_ARR[@]}" "${COMMON[@]}" -DYUDI_STAGE40_BOARD_HOST_TEST \
  "$HERE/test_yudi_stage40_board_archive.c" \
  "$HERE/yudi_stage40_board_archive.c" \
  "${CORE[@]}" -o "$OUT/test-yudi-stage40-board"
"$OUT/test-yudi-stage40-board"

"${CC_ARR[@]}" "${COMMON[@]}" -O2 -DYUDI_STAGE40_BOARD_HOST_TEST \
  "$HERE/test_yudi_stage40_board_archive.c" \
  "$HERE/yudi_stage40_board_archive.c" \
  "${CORE[@]}" -o "$OUT/test-yudi-stage40-board-o2"
"$OUT/test-yudi-stage40-board-o2"

PROD_CORE=("$HERE/yudi_stage40_board_archive.c"
           "$HERE/yudi_stage40_platform.c"
           "$HERE/yudi_stage40_mmio.c"
           "$HERE/yudi_icc.c"
           "$HERE/yudi_cmd_db.c"
           "$HERE/yudi_cx_power.c"
           "$HERE/yudi_gmu31_board_archive.c"
           "$HERE/yudi_gmu31_gate.c"
           "$HERE/yudi_gmu31_xnu.c"
           "$HERE/yudi_gmu_evidence_source.c"
           "$HERE/yudi_gmu_log31.c"
           "$HERE/yudi_icc_release_source.c"
           "$HERE/yudi_icc_lease.c"
           "$HERE/yudi_hfi_contract.c"
           "$HERE/yudi_hfi.c")
"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror "${SAN_FLAGS[@]}" \
  -DYUDI_IRS_TRUSTED_PLATFORM -I "$HERE" -I "$ROOT/scripts" \
  "$HERE/test_yudi_stage40_board_archive_production.c" \
  "${PROD_CORE[@]}" -o "$OUT/test-yudi-stage40-board-production"
"$OUT/test-yudi-stage40-board-production"

# Production object must export only the weak-importable entry symbol and leak
# no host-test seam.
"${CC_ARR[@]}" -std=c11 -O2 -Wall -Wextra -Werror \
  -I "$HERE" -I "$ROOT/scripts" \
  -c "$HERE/yudi_stage40_board_archive.c" \
  -o "$OUT/yudi_stage40_board_archive_prod_host.o"
python3 - "$OUT/yudi_stage40_board_archive_prod_host.o" <<'PY'
import struct
import sys

path = sys.argv[1]
data = open(path, "rb").read()
if data[:4] != b"\x7fELF" or data[4] != 2:
    print(f"symbol check: {path}: not ELF64", file=sys.stderr)
    sys.exit(1)
endian = "<" if data[5] == 1 else ">"
shoff = struct.unpack_from(endian + "Q", data, 40)[0]
shentsize, shnum = struct.unpack_from(endian + "HH", data, 58)
secs = []
for i in range(shnum):
    off = shoff + i * shentsize
    secs.append(struct.unpack_from(endian + "IIQQQQIIQQ", data, off))
symbols = []
for sh in secs:
    if sh[1] != 2:
        continue
    strtab = secs[sh[6]]
    entsize = sh[9]
    for j in range(1, sh[5] // entsize):
        st = struct.unpack_from(endian + "IBBHQQ", data, sh[4] + j * entsize)
        name_off, info, other, shndx, value, size = st
        end = data.index(b"\0", strtab[4] + name_off)
        name = data[strtab[4] + name_off:end].decode()
        if name:
            symbols.append({
                "name": name,
                "bind": info >> 4,
                "type": info & 0xf,
                "vis": other & 3,
                "shndx": shndx,
            })
defined = [s for s in symbols if s["shndx"] != 0 and s["bind"] in (1, 2)]
names = {s["name"] for s in defined}
if names != {"yudi_stage40_xnu_census"}:
    print(f"unexpected production global symbols: {sorted(names)}",
          file=sys.stderr)
    sys.exit(1)
for s in defined:
    if s["bind"] != 1 or s["type"] != 2 or s["vis"] != 0:
        print(f"bad ABI symbol properties: {s}", file=sys.stderr)
        sys.exit(1)
for s in symbols:
    if "yudi_stage40_board_test_" in s["name"]:
        print(f"host test symbol leaked into production object: {s['name']}",
              file=sys.stderr)
        sys.exit(1)
print("production ELF symbol gate: PASS (1 entry symbol, no test seam)")
PY

# Weak-resolution gate: absent entry resolves NULL; present production entry
# returns UNSUPPORTED without the XNU platform provider.
cat > "$OUT/weak-probe.c" <<'EOF'
#include <stdio.h>
extern int yudi_stage40_xnu_census(void) __attribute__((weak));
int main(void)
{
    if (!yudi_stage40_xnu_census) {
        puts("weak-absent");
        return 10;
    }
    int rc = yudi_stage40_xnu_census();
    if (rc != -2) {
        fprintf(stderr, "unexpected rc=%d\n", rc);
        return 1;
    }
    puts("weak-present-strong-fail-closed");
    return 0;
}
EOF
"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror "$OUT/weak-probe.c" \
  -o "$OUT/weak-probe-absent"
set +e
"$OUT/weak-probe-absent"
weak_absent_rc=$?
set -e
if [ "$weak_absent_rc" -ne 10 ]; then
  echo "weak-resolution gate: FAIL (absent rc=$weak_absent_rc)" >&2
  exit 1
fi
for src in yudi_stage40_platform yudi_stage40_mmio yudi_icc yudi_cmd_db yudi_cx_power; do
  "${CC_ARR[@]}" -std=c11 -O2 -Wall -Wextra -Werror \
    -I "$HERE" -I "$ROOT/scripts" \
    -c "$HERE/$src.c" -o "$OUT/${src}_prod_host.o"
done
"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror "$OUT/weak-probe.c" \
  "$OUT/yudi_stage40_board_archive_prod_host.o" \
  "$OUT/yudi_stage40_platform_prod_host.o" \
  "$OUT/yudi_stage40_mmio_prod_host.o" \
  "$OUT/yudi_icc_prod_host.o" \
  "$OUT/yudi_cmd_db_prod_host.o" \
  "$OUT/yudi_cx_power_prod_host.o" \
  -o "$OUT/weak-probe-present"
"$OUT/weak-probe-present"
echo "weak-resolution gate: PASS (absent NULL, present strong fail-closed)"

ARM64_STATUS="NOT_RUN (disabled)"
if [ "${YUDI_ARCHIVE_ARM64:-1}" = 1 ]; then
  CROSS_CC_CMD=${CROSS_CC:-$CC_CMD}
  read -r -a CROSS_ARR <<< "$CROSS_CC_CMD"
  if [ -z "${CROSS_TARGET:-}" ]; then
    case "$CROSS_CC_CMD" in
      *zig*|*ziglang*) CROSS_TARGET=aarch64-freestanding ;;
      *)
        if [ "$(uname -s)" = "Darwin" ]; then
          CROSS_TARGET=arm64-apple-ios17.0
        else
          CROSS_TARGET=aarch64-linux-gnu
        fi ;;
    esac
  fi
  if ! command -v "${CROSS_ARR[0]}" >/dev/null 2>&1; then
    echo "NOT_RUN: arm64 object check (cross compiler not found)" >&2
  else
    mkdir -p "$OUT/arm64"
    for src in yudi_stage40_board_archive yudi_stage40_platform yudi_stage40_mmio yudi_stage40_census_adapter; do
      if ! "${CROSS_ARR[@]}" -target "$CROSS_TARGET" -std=c11 -O2 \
          -Wall -Wextra -Werror -ffreestanding -Wno-incompatible-sysroot \
          -I "$HERE" -I "$ROOT/scripts" \
          -c "$HERE/$src.c" -o "$OUT/arm64/$src.o"; then
        echo "FAIL: arm64 object compile failed for $src" >&2
        exit 1
      fi
    done
    ARM64_STATUS="PASS ($CROSS_TARGET)"
  fi
fi

if [ "$ASAN_AVAILABLE" -eq 1 ]; then
  echo "PASS: stage40 board suite (ASan+UBSan; arm64: $ARM64_STATUS)"
else
  echo "PASS: stage40 board suite (UBSan); NOT_RUN: ASan runtime unavailable; arm64: $ARM64_STATUS"
fi
