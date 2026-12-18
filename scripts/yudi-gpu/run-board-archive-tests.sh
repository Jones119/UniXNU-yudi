#!/bin/bash
# Host-only checks for the stage31/stage32 board archive entry contract.
# Never touches a device, kernel image, archive or board config.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}/board-archive
CC_CMD=${CC:-clang}
read -r -a CC_ARR <<< "$CC_CMD"
mkdir -p "$OUT"

COMMON=(-std=c11 -Wall -Wextra -Werror
        -fsanitize=address,undefined -fno-sanitize-recover=all
        -fno-omit-frame-pointer
        -DYUDI_IRS_TRUSTED_PLATFORM -DYUDI_IRS_HOST_TEST_READINESS
        -DYUDI_GMU31_ARCHIVE_HOST_TEST
        -I "$HERE" -I "$ROOT/scripts")
SOURCES=("$HERE/test_yudi_gmu31_board_archive.c"
         "$HERE/yudi_gmu31_board_archive.c"
         "$HERE/yudi_gmu31_gate.c"
         "$HERE/yudi_gmu31_xnu.c"
         "$HERE/yudi_gmu_evidence_source.c"
         "$HERE/yudi_gmu_log31.c"
         "$HERE/yudi_icc_release_source.c"
         "$HERE/yudi_icc_lease.c"
         "$HERE/yudi_hfi_contract.c"
         "$HERE/yudi_hfi.c")

"${CC_ARR[@]}" "${COMMON[@]}" "${SOURCES[@]}" \
  -o "$OUT/test-yudi-gmu31-board-archive"
"$OUT/test-yudi-gmu31-board-archive"

"${CC_ARR[@]}" "${COMMON[@]}" -O2 "${SOURCES[@]}" \
  -o "$OUT/test-yudi-gmu31-board-archive-o2"
"$OUT/test-yudi-gmu31-board-archive-o2"

# Production probe: no host-test macro, no registered backend.
PROD_SOURCES=("$HERE/test_yudi_gmu31_board_archive_production.c"
              "$HERE/yudi_gmu31_board_archive.c"
              "$HERE/yudi_gmu31_gate.c"
              "$HERE/yudi_gmu31_xnu.c"
              "$HERE/yudi_gmu_evidence_source.c"
              "$HERE/yudi_gmu_log31.c"
              "$HERE/yudi_icc_release_source.c"
              "$HERE/yudi_icc_lease.c"
              "$HERE/yudi_hfi_contract.c"
              "$HERE/yudi_hfi.c")
"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror \
  -fsanitize=address,undefined -fno-sanitize-recover=all \
  -fno-omit-frame-pointer -DYUDI_IRS_TRUSTED_PLATFORM \
  -I "$HERE" -I "$ROOT/scripts" "${PROD_SOURCES[@]}" \
  -o "$OUT/test-yudi-gmu31-board-archive-production"
"$OUT/test-yudi-gmu31-board-archive-production"

# Verify production object symbols and weak resolution.
"${CC_ARR[@]}" -std=c11 -O2 -Wall -Wextra -Werror \
  -I "$HERE" -I "$ROOT/scripts" \
  -c "$HERE/yudi_gmu31_board_archive.c" \
  -o "$OUT/yudi_gmu31_board_archive_prod_host.o"

check_elf_symbols() {
  python3 - "$1" <<'PY'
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
        if not name:
            continue
        symbols.append({
            "name": name,
            "bind": info >> 4,
            "type": info & 0xf,
            "vis": other & 3,
            "shndx": shndx,
            "value": value,
            "size": size,
        })
entries = {"yudi_gmu31_xnu_stage31", "yudi_gmu31_xnu_stage32"}
global_defined = [s for s in symbols if s["shndx"] != 0 and s["bind"] in (1, 2)]
names = {s["name"] for s in global_defined}
if names != entries:
    print(f"unexpected production global symbols: {sorted(names)}", file=sys.stderr)
    sys.exit(1)
for s in global_defined:
    if s["bind"] != 1 or s["type"] != 2 or s["vis"] != 0:
        print(f"bad ABI symbol properties: {s}", file=sys.stderr)
        sys.exit(1)
for s in symbols:
    if "yudi_gmu31_archive_test_" in s["name"]:
        print(f"host test symbol leaked into production object: {s['name']}",
              file=sys.stderr)
        sys.exit(1)
print("production symbol gate: PASS (2 global FUNC symbols, default visibility, no test seam)")
PY
}

check_elf_symbols "$OUT/yudi_gmu31_board_archive_prod_host.o"

# Weak-resolution fixture matching XNU weak_import behavior: absent resolves
# NULL; linked production object resolves strongly and fails closed.
cat > "$OUT/weak-probe.c" <<'EOF'
#include <stdio.h>
extern int yudi_gmu31_xnu_stage31(void) __attribute__((weak));
extern int yudi_gmu31_xnu_stage32(void) __attribute__((weak));
int main(void)
{
    if (!yudi_gmu31_xnu_stage31 || !yudi_gmu31_xnu_stage32) {
        puts("weak-absent");
        return 10;
    }
    int rc31 = yudi_gmu31_xnu_stage31();
    int rc32 = yudi_gmu31_xnu_stage32();
    if (rc31 != -2 || rc32 != -2) {
        fprintf(stderr, "unexpected rc31=%d rc32=%d\n", rc31, rc32);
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
"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror "$OUT/weak-probe.c" \
  "$OUT/yudi_gmu31_board_archive_prod_host.o" -o "$OUT/weak-probe-present"
"$OUT/weak-probe-present"
echo "weak-resolution gate: PASS (absent NULL, present strong fail-closed)"

if [ "${YUDI_ARCHIVE_ARM64:-1}" = 1 ]; then
  CROSS_CC_CMD=${CROSS_CC:-$CC_CMD}
  read -r -a CROSS_ARR <<< "$CROSS_CC_CMD"
  CROSS_TARGET=${CROSS_TARGET:-arm64-apple-ios17.0}
  if command -v "${CROSS_ARR[0]}" >/dev/null 2>&1; then
    mkdir -p "$OUT/arm64"
    if "${CROSS_ARR[@]}" -target "$CROSS_TARGET" -std=c11 -O2 \
        -Wall -Wextra -Werror -ffreestanding -Wno-incompatible-sysroot \
        -I "$HERE" -I "$ROOT/scripts" \
        -c "$HERE/yudi_gmu31_board_archive.c" \
        -o "$OUT/arm64/yudi_gmu31_board_archive.o"; then
      check_elf_symbols "$OUT/arm64/yudi_gmu31_board_archive.o"
    else
      echo "NOT_RUN: arm64 object check on $CROSS_TARGET failed" >&2
      exit 1
    fi
  else
    echo "NOT_RUN: arm64 object check (no cross compiler)" >&2
    exit 1
  fi
fi

echo "PASS: board archive contract suite"
