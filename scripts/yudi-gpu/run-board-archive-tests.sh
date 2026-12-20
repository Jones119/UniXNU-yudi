#!/bin/bash
# Host-only checks for the stage31/stage32 board archive entry contract.
# Never touches a device, kernel image, archive or board config.
# Exit codes: 0 = required host checks passed (NOT_RUN lines are explicit);
#             1 = a check failed; 77 = required toolchain/runtime NOT_RUN.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}/board-archive
CC_CMD=${CC:-clang}
read -r -a CC_ARR <<< "$CC_CMD"
NOT_RUN_EXIT=77
API_GATE_STATUS=NOT_RUN
mkdir -p "$OUT"

if ! command -v "${CC_ARR[0]}" >/dev/null 2>&1; then
  echo "NOT_RUN: C compiler not found: ${CC_ARR[0]}" >&2
  exit "$NOT_RUN_EXIT"
fi

# Detect sanitizer capabilities instead of assuming -fsanitize=address works.
cat > "$OUT/ubsan-probe.c" <<'EOF'
int main(void)
{
    int x = 2147483647;
    x += 1;
    return x == 0 ? 0 : 0;
}
EOF
cat > "$OUT/asan-probe.c" <<'EOF'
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
if ! "${CC_ARR[@]}" -std=c11 -fsanitize=undefined -fno-sanitize-recover=all \
    "$OUT/ubsan-probe.c" -o "$OUT/ubsan-probe" >/dev/null 2>&1; then
  echo "NOT_RUN: UBSan runtime unavailable" >&2
  exit "$NOT_RUN_EXIT"
fi
set +e
ubsan_rc=$(bash -c '"$1" >/dev/null 2>&1; printf "%s" "$?"' \
  _ "$OUT/ubsan-probe" 2>/dev/null)
set -e
if [ "$ubsan_rc" -eq 0 ]; then
  echo "NOT_RUN: UBSan instrumentation not enforced" >&2
  exit "$NOT_RUN_EXIT"
fi

ASAN_AVAILABLE=0
if "${CC_ARR[@]}" -std=c11 -fsanitize=address -fno-sanitize-recover=all \
    "$OUT/asan-probe.c" -o "$OUT/asan-probe" >/dev/null 2>&1; then
  set +e
  asan_rc=$(bash -c '"$1" >/dev/null 2>&1; printf "%s" "$?"' \
    _ "$OUT/asan-probe" 2>/dev/null)
  set -e
  if [ "$asan_rc" -ne 0 ]; then
    ASAN_AVAILABLE=1
  fi
else
  # Record the combined-flag behavior on a heap-only probe: zig links the
  # binary but does not enforce ASan, so the overflow returns 0.
  if "${CC_ARR[@]}" -std=c11 -fsanitize=address,undefined \
      -fno-sanitize-recover=all "$OUT/asan-probe.c" \
      -o "$OUT/asan-probe-combined" >/dev/null 2>&1; then
    set +e
    combined_rc=$(bash -c '"$1" >/dev/null 2>&1; printf "%s" "$?"' \
      _ "$OUT/asan-probe-combined" 2>/dev/null)
    set -e
    echo "ASAN_PROBE: combined heap-only rc=$combined_rc (0 means ASan not enforced)"
  fi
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

COMMON=(-std=c11 -Wall -Wextra -Werror
        "${SAN_FLAGS[@]}"
        -DYUDI_IRS_TRUSTED_PLATFORM -DYUDI_IRS_HOST_TEST_READINESS
        -DYUDI_GMU31_ARCHIVE_HOST_TEST
        -I "$HERE" -I "$ROOT/scripts")

# GMU31 platform record validation: every missing node/value/prerequisite must
# produce its own fixed code, and a complete host-only record must be the only
# input that reports prepared=1.
PLATFORM_SOURCES=("$HERE/test_yudi_gmu31_platform_resolve.c"
                  "$HERE/yudi_gmu31_platform.c"
                  "$HERE/yudi_gmu_platform.c")
"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror "${SAN_FLAGS[@]}" \
  -I "$HERE" -I "$ROOT/scripts" "${PLATFORM_SOURCES[@]}" \
  -o "$OUT/test-yudi-gmu31-platform-resolve"
# The binary prints one PASS line per case and a final sentinel line; the
# sentinel is what gates the run (a truncated test never reaches it), and the
# count is only reported. No case count is duplicated here.
"$OUT/test-yudi-gmu31-platform-resolve" > "$OUT/gmu31-platform-resolve.log"
if ! grep -qx 'PASS: gmu31 platform record validation' \
    "$OUT/gmu31-platform-resolve.log"; then
  echo "FAIL: gmu31 platform validation did not reach its sentinel" >&2
  cat "$OUT/gmu31-platform-resolve.log" >&2
  exit 1
fi
platform_lines=$(grep -c '^PASS:' "$OUT/gmu31-platform-resolve.log")
echo "gmu31 platform record validation: PASS ($platform_lines PASS lines)"

"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror "${SAN_FLAGS[@]}" -O2 \
  -I "$HERE" -I "$ROOT/scripts" "${PLATFORM_SOURCES[@]}" \
  -o "$OUT/test-yudi-gmu31-platform-resolve-o2"
"$OUT/test-yudi-gmu31-platform-resolve-o2" > /dev/null

# Stage5 platform preparation: RSCC/PDC/AO windows, HFI/GPU interrupts, the
# clock/power name lists and the owner readiness registry. The registry reset
# seam is compiled only into this host-test build.
STAGE5_SOURCES=("$HERE/test_yudi_gmu31_stage5.c"
                "$HERE/yudi_gmu31_stage5.c"
                "$HERE/yudi_gmu31_ready.c"
                "$HERE/yudi_gmu31_platform.c"
                "$HERE/yudi_gmu_platform.c")
"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror "${SAN_FLAGS[@]}" \
  -DYUDI_GMU31_READY_HOST_TEST \
  -I "$HERE" -I "$ROOT/scripts" "${STAGE5_SOURCES[@]}" \
  -o "$OUT/test-yudi-gmu31-stage5"
"$OUT/test-yudi-gmu31-stage5" > "$OUT/gmu31-stage5.log"
if ! grep -qx 'PASS: gmu31 stage5 platform preparation' \
    "$OUT/gmu31-stage5.log"; then
  echo "FAIL: gmu31 stage5 validation did not reach its sentinel" >&2
  cat "$OUT/gmu31-stage5.log" >&2
  exit 1
fi
stage5_lines=$(grep -c '^PASS:' "$OUT/gmu31-stage5.log")
echo "gmu31 stage5 platform preparation: PASS ($stage5_lines PASS lines)"

"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror "${SAN_FLAGS[@]}" -O2 \
  -DYUDI_GMU31_READY_HOST_TEST \
  -I "$HERE" -I "$ROOT/scripts" "${STAGE5_SOURCES[@]}" \
  -o "$OUT/test-yudi-gmu31-stage5-o2"
"$OUT/test-yudi-gmu31-stage5-o2" > /dev/null

# Stage32 HFI queue preparation: firmware name, table IOVA/extent, the S2
# contract layout and empty rings.
HFI_PREP_SOURCES=("$HERE/test_yudi_gmu31_hfi_prep.c"
                  "$HERE/yudi_gmu31_hfi_prep.c"
                  "$HERE/yudi_hfi_contract.c"
                  "$HERE/yudi_hfi.c"
                  "$HERE/yudi_gmu_platform.c")
"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror "${SAN_FLAGS[@]}" \
  -I "$HERE" -I "$ROOT/scripts" "${HFI_PREP_SOURCES[@]}" \
  -o "$OUT/test-yudi-gmu31-hfi-prep"
"$OUT/test-yudi-gmu31-hfi-prep" > "$OUT/gmu31-hfi-prep.log"
if ! grep -qx 'PASS: gmu31 hfi queue preparation' \
    "$OUT/gmu31-hfi-prep.log"; then
  echo "FAIL: gmu31 hfi preparation did not reach its sentinel" >&2
  cat "$OUT/gmu31-hfi-prep.log" >&2
  exit 1
fi
hfi_prep_lines=$(grep -c '^PASS:' "$OUT/gmu31-hfi-prep.log")
echo "gmu31 hfi queue preparation: PASS ($hfi_prep_lines PASS lines)"

"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror "${SAN_FLAGS[@]}" -O2 \
  -I "$HERE" -I "$ROOT/scripts" "${HFI_PREP_SOURCES[@]}" \
  -o "$OUT/test-yudi-gmu31-hfi-prep-o2"
"$OUT/test-yudi-gmu31-hfi-prep-o2" > /dev/null

# DTS structural check for the five stage5 descriptor nodes. dtc and the
# pinned sm8475.dtsi are not part of this sandbox, so the script reports dtc
# as NOT_RUN instead of claiming a device-tree compile.
python3 "$HERE/test-yudi-stage5-dts.py"

SOURCES=("$HERE/test_yudi_gmu31_board_archive.c"
         "$HERE/yudi_gmu31_board_archive.c"
         "$HERE/yudi_gmu31_gate.c"
         "$HERE/yudi_gmu31_xnu.c"
         "$HERE/yudi_gmu_evidence_source.c"
         "$HERE/yudi_gmu_log31.c"
         "$HERE/yudi_icc_release_source.c"
         "$HERE/yudi_icc_lease.c"
         "$HERE/yudi_hfi_contract.c"
         "$HERE/yudi_gmu31_hfi_prep.c"
         "$HERE/yudi_gmu_platform.c"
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
              "$HERE/yudi_gmu31_hfi_prep.c"
              "$HERE/yudi_gmu_platform.c"
              "$HERE/yudi_hfi.c")
"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror \
  "${SAN_FLAGS[@]}" -DYUDI_IRS_TRUSTED_PLATFORM \
  -I "$HERE" -I "$ROOT/scripts" "${PROD_SOURCES[@]}" \
  -o "$OUT/test-yudi-gmu31-board-archive-production"
"$OUT/test-yudi-gmu31-board-archive-production"

# Weak XNU provider path: a strong platform provider is resolved lazily by
# the production archive; disabled/not-prepared/order/malformed providers must
# all fail closed before any gate or CM3/HFI call.
PROVIDER_SOURCES=("$HERE/test_yudi_gmu31_platform_backend.c"
                  "$HERE/yudi_gmu31_board_archive.c"
                  "$HERE/yudi_gmu31_gate.c"
                  "$HERE/yudi_gmu31_xnu.c"
                  "$HERE/yudi_gmu_evidence_source.c"
                  "$HERE/yudi_gmu_log31.c"
                  "$HERE/yudi_icc_release_source.c"
                  "$HERE/yudi_icc_lease.c"
                  "$HERE/yudi_hfi_contract.c"
                  "$HERE/yudi_gmu31_hfi_prep.c"
                  "$HERE/yudi_gmu_platform.c"
                  "$HERE/yudi_hfi.c")
"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror \
  "${SAN_FLAGS[@]}" -DYUDI_IRS_TRUSTED_PLATFORM \
  -I "$HERE" -I "$ROOT/scripts" "${PROVIDER_SOURCES[@]}" \
  -o "$OUT/test-yudi-gmu31-platform-backend"
for case_name in disabled not_prepared order bad_provider null_provider \
                 invalid_backend; do
  "$OUT/test-yudi-gmu31-platform-backend" "$case_name"
done
echo "weak-provider fail-closed ordering: PASS (disabled/not-prepared/order/bad provider)"

# XNU platform glue stub compile: validates syntax/types with local stub
# headers only. This is explicitly NOT a compile against real XNU headers.
CXX_CMD=${CXX:-}
if [ -z "$CXX_CMD" ]; then
  case "$CC_CMD" in
    *zig*c*) CXX_CMD="${CC_CMD%cc}c++" ;;
    *clang*) CXX_CMD="${CC_CMD%clang}clang++" ;;
    *gcc*) CXX_CMD="${CC_CMD%gcc}g++" ;;
    *) CXX_CMD="c++" ;;
  esac
fi
read -r -a CXX_ARR <<< "$CXX_CMD"
# Remove any leftover object from an earlier run: the export gate below only
# accepts a stub object this run actually produced, never a stale one.
rm -f "$OUT/yudi_gmu31_platform_xnu_stub.o"
if command -v "${CXX_ARR[0]}" >/dev/null 2>&1; then
  if ! "${CXX_ARR[@]}" -std=c++14 -O2 -Wall -Wextra -Werror \
      -Wno-unused-command-line-argument \
      -I "$HERE/test-xnu-stubs/include" -I "$HERE" -I "$ROOT/scripts" \
      -c "$HERE/yudi_gmu31_platform_xnu.cpp" \
      -o "$OUT/yudi_gmu31_platform_xnu_stub.o"; then
    echo "FAIL: GMU31 XNU platform glue stub compile failed" >&2
    exit 1
  fi
  echo "GMU31 XNU platform glue stub compile: PASS (stub headers; NOT real XNU)"
else
  echo "NOT_RUN: GMU31 XNU platform glue stub compile (C++ compiler not found)" >&2
fi

# Host execution of the same glue over a fake device tree: 1/3/4-cell
# interrupt specifiers, width derived from the interrupt-names count, non-SPI
# rejection and the name-index regression. No device, no MMIO, no CM3/HFI.
if command -v "${CXX_ARR[0]}" >/dev/null 2>&1; then
  IRQ_OBJS=()
  for src in yudi_gmu31_platform yudi_gmu31_stage5 yudi_gmu31_ready \
             yudi_gmu31_diag yudi_gmu_platform yudi_gmu31_cx_read \
             yudi_gmu31_cx_enable yudi_gmu31_clock_ready \
             yudi_gmu31_clk_read_ext yudi_gmu31_clock_write; do
    "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror "${SAN_FLAGS[@]}" \
      -I "$HERE" -I "$ROOT/scripts" \
      -c "$HERE/$src.c" -o "$OUT/$src-irq-host.o"
    IRQ_OBJS+=("$OUT/$src-irq-host.o")
  done
  "${CXX_ARR[@]}" -std=c++14 -Wall -Wextra -Werror \
    -Wno-unused-command-line-argument "${SAN_FLAGS[@]}" \
    -I "$HERE/test-xnu-stubs/include" -I "$HERE" -I "$ROOT/scripts" \
    "$HERE/test_yudi_gmu31_platform_xnu_irq_host.cpp" \
    "$HERE/yudi_gmu31_platform_xnu.cpp" \
    "$HERE/yudi_gmu31_cx_read_xnu.cpp" \
    "$HERE/yudi_gmu31_cx_enable_xnu.cpp" \
    "$HERE/yudi_gmu31_clock_ready_xnu.cpp" \
    "$HERE/yudi_gmu31_clk_read_ext_xnu.cpp" \
    "$HERE/yudi_gmu31_clock_write_xnu.cpp" "${IRQ_OBJS[@]}" \
    -o "$OUT/test-yudi-gmu31-platform-xnu-irq"
  "$OUT/test-yudi-gmu31-platform-xnu-irq" > "$OUT/gmu31-platform-xnu-irq.log"
  if ! grep -qx 'PASS: 11 GMU31 interrupt specifier host cases' \
      "$OUT/gmu31-platform-xnu-irq.log"; then
    echo "FAIL: GMU31 interrupt specifier host test did not reach its sentinel" >&2
    cat "$OUT/gmu31-platform-xnu-irq.log" >&2
    exit 1
  fi
  echo "GMU31 interrupt specifier host test: PASS (11 cases; fake tree)"
else
  echo "NOT_RUN: GMU31 interrupt specifier host test (C++ compiler not found)" >&2
fi

# Verify production object symbols, format-specific, and weak resolution.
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
print("production ELF symbol gate: PASS (2 global FUNC symbols, default visibility, no test seam)")
PY
}

check_macho_symbols() {
  local obj=$1
  local -a tool
  if command -v llvm-nm >/dev/null 2>&1; then
    tool=(llvm-nm)
  elif command -v xcrun >/dev/null 2>&1 && \
       xcrun --find llvm-nm >/dev/null 2>&1; then
    tool=(xcrun llvm-nm)
  elif [ "$(uname -s)" = "Darwin" ] && command -v nm >/dev/null 2>&1; then
    tool=(nm)
  else
    echo "NOT_RUN: Mach-O symbol check ($obj): llvm-nm/xcrun/nm unavailable" >&2
    return "$NOT_RUN_EXIT"
  fi
  local nmout="$OUT/macho-nm.txt"
  if ! "${tool[@]}" -g "$obj" > "$nmout" 2> "$OUT/macho-nm.err"; then
    echo "Mach-O symbol check failed for $obj:" >&2
    cat "$OUT/macho-nm.err" >&2
    return 1
  fi
  python3 - "$obj" "$nmout" <<'PY'
import sys
obj = sys.argv[1]
text = open(sys.argv[2], "r", encoding="utf-8", errors="replace").read()
entries = {"_yudi_gmu31_xnu_stage31", "_yudi_gmu31_xnu_stage32"}
allowed_weak = {"_yudi_gmu31_xnu_platform_backend"}
defined = {}
undefined = set()
for line in text.splitlines():
    if "yudi_gmu31_archive_test_" in line:
        print(f"host test symbol leaked into production object: {line}", file=sys.stderr)
        sys.exit(1)
    parts = line.split()
    if len(parts) < 2:
        continue
    if len(parts) == 2 and parts[0] in ("U", "w"):
        undefined.add(parts[1])
        continue
    if len(parts) == 2 and parts[1] in ("U", "w"):
        undefined.add(parts[0])
        continue
    if len(parts) >= 3 and parts[-2] in ("U", "w"):
        undefined.add(parts[-1])
        continue
    if len(parts) >= 3:
        typ, name = parts[-2], parts[-1]
        defined[name] = typ
if set(defined) != entries:
    print(f"unexpected production Mach-O symbol set for {obj}: {sorted(defined)}",
          file=sys.stderr)
    sys.exit(1)
for name, typ in defined.items():
    if typ != "T":
        print(f"unexpected Mach-O symbol type for {name}: {typ}", file=sys.stderr)
        sys.exit(1)
if undefined - allowed_weak:
    print(f"unresolved global symbols in production object: {sorted(undefined - allowed_weak)}",
          file=sys.stderr)
    sys.exit(1)
print("production Mach-O symbol gate: PASS (2 external text definitions, weak provider import only, no test seam; visibility needs local otool/llvm-nm review)")
PY
}

check_object_symbols() {
  local obj=$1
  local fmt
  fmt=$(python3 - "$obj" <<'PY'
import sys
b = open(sys.argv[1], "rb").read(4)
if b[:4] == b"\x7fELF":
    print("elf")
elif b in (b"\xcf\xfa\xed\xfe", b"\xfe\xed\xfa\xcf",
           b"\xca\xfe\xba\xbe", b"\xbe\xba\xfe\xca"):
    print("macho")
else:
    print("unknown")
PY
)
  case "$fmt" in
    elf) check_elf_symbols "$obj" ;;
    macho) check_macho_symbols "$obj" ;;
    *) echo "symbol check: unsupported object format for $obj" >&2; return 1 ;;
  esac
}

check_object_symbols "$OUT/yudi_gmu31_board_archive_prod_host.o"

# Reviewed-API export gate for the new production objects. Each spec is
# "<object>|<comma separated exported names>"; the object must export exactly
# those global functions with default visibility and no test seam at all.
# This gate uses the built-in ELF/Mach-O readers below only and never runs nm.
# A magic byte pattern the readers do not recognise at all is NOT_RUN (77) and
# api_gate reports it without failing the suite. A recognised ELF/Mach-O object
# whose header or symbol table cannot be parsed is a real failure (1): a
# corrupted production object must not be silently skipped. The nm cross-check
# for Mach-O lives in check_macho_symbols() and covers the production archive
# object, not this export gate.
check_api_exports() {
  python3 - "$@" <<'PY'
import struct
import sys

N_STAB = 0xe0
N_PEXT = 0x10
N_TYPE = 0x0e
N_EXT = 0x01
N_SECT = 0x0e
LC_SEGMENT = 0x01
LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x02
MACHO_MAGICS = {
    b"\xcf\xfa\xed\xfe": ("<", True),
    b"\xce\xfa\xed\xfe": ("<", False),
    b"\xfe\xed\xfa\xcf": (">", True),
    b"\xfe\xed\xfa\xce": (">", False),
}


def read_elf(data):
    """Return ([(name, type, visibility)], [leaked names]) or None."""
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2:
        return None
    endian = "<" if data[5] == 1 else ">"
    shoff = struct.unpack_from(endian + "Q", data, 40)[0]
    shentsize, shnum = struct.unpack_from(endian + "HH", data, 58)
    if shentsize < 64 or shnum == 0 or shoff + shnum * shentsize > len(data):
        return None
    secs = [struct.unpack_from(endian + "IIQQQQIIQQ", data,
                               shoff + i * shentsize) for i in range(shnum)]
    defined = []
    leaked = []
    for sh in secs:
        if sh[1] != 2 or sh[6] >= len(secs) or sh[9] == 0:
            continue
        strtab = secs[sh[6]]
        if sh[4] + sh[5] > len(data) or strtab[4] + strtab[5] > len(data):
            return None
        for j in range(1, sh[5] // sh[9]):
            st = struct.unpack_from(endian + "IBBHQQ", data, sh[4] + j * sh[9])
            name_off, info, other, shndx = st[0], st[1], st[2], st[3]
            end = data.find(b"\0", strtab[4] + name_off)
            if end < 0:
                return None
            name = data[strtab[4] + name_off:end].decode("utf-8", "replace")
            if not name:
                continue
            if "_test_" in name or name.startswith("test_"):
                leaked.append(name)
            if shndx != 0 and (info >> 4) in (1, 2):
                defined.append((name, info & 0xf, other & 3))
    return defined, leaked


def read_macho(data):
    """Return ([(name, section name, private extern)], [leaked names]) or None."""
    magic = data[:4]
    if magic not in MACHO_MAGICS:
        return None
    endian, is64 = MACHO_MAGICS[magic]
    header_size = 32 if is64 else 28
    if len(data) < header_size:
        return None
    ncmds = struct.unpack_from(endian + "I", data, 16)[0]
    pos = header_size
    section_names = {}
    symtab = None
    for _ in range(ncmds):
        if pos + 8 > len(data):
            return None
        cmd, size = struct.unpack_from(endian + "II", data, pos)
        if size < 8 or pos + size > len(data):
            return None
        if cmd in (LC_SEGMENT, LC_SEGMENT_64) and (
                cmd == LC_SEGMENT_64) == is64:
            seg_header = 72 if is64 else 56
            nsects_off = 64 if is64 else 48
            sect_size = 80 if is64 else 68
            if size < seg_header:
                return None
            nsects = struct.unpack_from(endian + "I", data,
                                        pos + nsects_off)[0]
            for index in range(nsects):
                sect = pos + seg_header + index * sect_size
                if sect + 32 > pos + size:
                    return None
                raw = data[sect:sect + 16].split(b"\0", 1)[0]
                # Section indices are 1-based over all segment commands.
                section_names[len(section_names) + 1] = raw.decode(
                    "utf-8", "replace")
        elif cmd == LC_SYMTAB:
            if size < 24:
                return None
            symtab = struct.unpack_from(endian + "IIII", data, pos + 8)
        pos += size
    if symtab is None:
        return None
    symoff, nsyms, stroff, strsize = symtab
    entry = 16 if is64 else 12
    if symoff + nsyms * entry > len(data) or stroff + strsize > len(data):
        return None
    defined = []
    leaked = []
    for index in range(nsyms):
        off = symoff + index * entry
        if is64:
            strx, ntype, nsect = struct.unpack_from(endian + "IBB", data, off)
        else:
            strx, ntype, nsect = struct.unpack_from(endian + "IBB", data, off)
        end = data.find(b"\0", stroff + strx)
        if end < 0 or stroff + strx >= stroff + strsize:
            return None
        name = data[stroff + strx:end].decode("utf-8", "replace")
        if not name:
            continue
        bare = name[1:] if name.startswith("_") else name
        if "_test_" in bare or bare.startswith("test_"):
            leaked.append(bare)
        if ntype & N_STAB or not (ntype & N_EXT):
            continue
        if (ntype & N_TYPE) != N_SECT:
            continue
        defined.append((bare, section_names.get(nsect, ""),
                        bool(ntype & N_PEXT)))
    return defined, leaked


failed = False
skipped = False
for spec in sys.argv[1:]:
    path, names = spec.split("|")
    want = set(names.split(","))
    data = open(path, "rb").read()
    if data[:4] == b"\x7fELF":
        kind = "ELF"
        parsed = read_elf(data)
    elif data[:4] in MACHO_MAGICS:
        kind = "Mach-O"
        parsed = read_macho(data)
    else:
        kind = None
        parsed = None
    if parsed is None and kind is None:
        print(f"api export gate: NOT_RUN ({path}: not an ELF/Mach-O object)",
              file=sys.stderr)
        skipped = True
        continue
    if parsed is None:
        detail = ""
        if kind == "ELF" and (len(data) < 64 or data[4] != 2):
            detail = " (not a readable ELF64 header)"
        print(f"api export gate: {path}: recognised {kind} object with an "
              f"unreadable header or symbol table{detail}", file=sys.stderr)
        failed = True
        continue
    defined, leaked = parsed
    names_found = {n for n, _, _ in defined}
    spec_failed = False
    if names_found != want:
        print(f"api export gate: {path}: unexpected exports "
              f"{sorted(names_found)} (want {sorted(want)})", file=sys.stderr)
        spec_failed = True
    for name, attribute, private in defined:
        if kind == "ELF":
            is_function = attribute == 2
            is_default = private == 0
        else:
            is_function = attribute == "__text"
            is_default = not private
        if not is_function or not is_default:
            print(f"api export gate: {path}: bad ABI symbol {name} "
                  f"section/type={attribute} private={private}",
                  file=sys.stderr)
            spec_failed = True
    if leaked:
        print(f"api export gate: {path}: test seam leaked {sorted(set(leaked))}",
              file=sys.stderr)
        spec_failed = True
    if spec_failed:
        failed = True
    else:
        print(f"api export gate: PASS ({kind}; {path.rsplit('/', 1)[-1]}: "
              f"{sorted(want)})")
if failed:
    sys.exit(1)
sys.exit(77 if skipped else 0)
PY
}

# Runs one export gate, records PASS/NOT_RUN/FAIL in API_GATE_STATUS and keeps
# NOT_RUN (77) distinct from a real failure: only a format the built-in readers
# do not recognise at all skips (77) instead of failing the suite. A recognised
# but corrupt object already fails inside check_api_exports (rc 1).
api_gate() {
  local label=$1
  shift
  local rc=0
  check_api_exports "$@" || rc=$?
  case "$rc" in
    0) API_GATE_STATUS=PASS; return 0 ;;
    77) API_GATE_STATUS=NOT_RUN
        echo "NOT_RUN: $label (unsupported object format; no export check)" >&2
        return 0 ;;
    *) API_GATE_STATUS=FAIL; echo "FAIL: $label" >&2; return 1 ;;
  esac
}

"${CC_ARR[@]}" -std=c11 -O2 -Wall -Wextra -Werror \
  -I "$HERE" -I "$ROOT/scripts" \
  -c "$HERE/yudi_gmu31_platform.c" \
  -o "$OUT/yudi_gmu31_platform_prod_host.o"
api_gate "platform core export gate" \
  "$OUT/yudi_gmu31_platform_prod_host.o|yudi_gmu31_platform_evaluate,yudi_gmu31_platform_error_name,yudi_gmu31_platform_required_ready"

# Stage5 production objects. yudi_gmu31_ready.c is compiled without the host
# reset macro, so the production object has no reset seam at all.
for src in yudi_gmu31_stage5 yudi_gmu31_ready yudi_gmu31_hfi_prep; do
  "${CC_ARR[@]}" -std=c11 -O2 -Wall -Wextra -Werror \
    -I "$HERE" -I "$ROOT/scripts" \
    -c "$HERE/$src.c" -o "$OUT/${src}_prod_host.o"
done
api_gate "stage5 core export gate" \
  "$OUT/yudi_gmu31_stage5_prod_host.o|yudi_gmu31_stage5_evaluate,yudi_gmu31_stage5_error_name,yudi_gmu31_stage5_required_ready"
api_gate "ready registry export gate" \
  "$OUT/yudi_gmu31_ready_prod_host.o|yudi_gmu31_ready_report,yudi_gmu31_ready_mask,yudi_gmu31_ready_required,yudi_gmu31_ready_error_name"
api_gate "hfi prep export gate" \
  "$OUT/yudi_gmu31_hfi_prep_prod_host.o|yudi_gmu31_hfi_prep,yudi_gmu31_hfi_prep_error_name"

if [ -f "$OUT/yudi_gmu31_platform_xnu_stub.o" ]; then
  api_gate "XNU platform provider export gate" \
    "$OUT/yudi_gmu31_platform_xnu_stub.o|yudi_gmu31_xnu_platform_backend,yudi_gmu31_xnu_platform_status,yudi_gmu31_xnu_platform_stage5_status,yudi_gmu31_xnu_platform_diag"
else
  echo "NOT_RUN: XNU platform provider export gate (no fresh stub object)" >&2
fi

# Weak-resolution fixture matching XNU weak_import behavior: absent resolves
# NULL; linked production object resolves strongly and fails closed.
cat > "$OUT/weak-probe-support.c" <<'EOF'
/* Link-time stubs for the real gate's low-level calls; the weak-present
 * production archive returns UNSUPPORTED before reaching either symbol. */
#include "yudi_gmu.h"
#include <string.h>
YudiGmuStatus yudi_gmu_start_stage31(YudiGmuDevice *d, const YudiGmuOps *ops,
                                     const YudiGmuReleaseExpected *want,
                                     const YudiGmuReleaseEvidence *ev,
                                     unsigned poll_count, YudiGmuResult *r)
{
    (void)d; (void)ops; (void)want; (void)ev; (void)poll_count;
    if (r) memset(r, 0, sizeof(*r));
    return YUDI_GMU_IO;
}
uint32_t yudi_gmu_release_evidence_check(const YudiGmuReleaseExpected *want,
                                         const YudiGmuReleaseEvidence *ev,
                                         YudiGmuStatus *out_status)
{
    (void)want; (void)ev;
    if (out_status) *out_status = YUDI_GMU_PREREQUISITE;
    return YUDI_GMU_BLOCK_TRANSPORT;
}
EOF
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
  "$OUT/yudi_gmu31_board_archive_prod_host.o" "$OUT/weak-probe-support.c" \
  "$HERE/yudi_gmu31_gate.c" "$HERE/yudi_gmu31_xnu.c" \
  "$HERE/yudi_gmu_evidence_source.c" "$HERE/yudi_gmu_log31.c" \
  "$HERE/yudi_icc_release_source.c" "$HERE/yudi_icc_lease.c" \
  "$HERE/yudi_hfi_contract.c" "$HERE/yudi_gmu31_hfi_prep.c" \
  "$HERE/yudi_gmu_platform.c" "$HERE/yudi_hfi.c" \
  -I "$HERE" -I "$ROOT/scripts" \
  -o "$OUT/weak-probe-present"
"$OUT/weak-probe-present"
echo "weak-resolution gate: PASS (absent NULL, present strong fail-closed)"

ARM64_STATUS="NOT_RUN (disabled)"
if [ "${YUDI_ARCHIVE_ARM64:-1}" = 1 ]; then
  CROSS_CC_CMD=${CROSS_CC:-$CC_CMD}
  read -r -a CROSS_ARR <<< "$CROSS_CC_CMD"
  if [ -z "${CROSS_TARGET:-}" ]; then
    case "$CROSS_CC_CMD" in
      *zig*|*ziglang*)
        CROSS_TARGET=aarch64-freestanding ;;
      *)
        if [ "$(uname -s)" = "Darwin" ]; then
          CROSS_TARGET=arm64-apple-ios17.0
        else
          CROSS_TARGET=aarch64-linux-gnu
        fi ;;
    esac
  fi
  if ! command -v "${CROSS_ARR[0]}" >/dev/null 2>&1; then
    echo "NOT_RUN: arm64 object check (cross compiler not found: ${CROSS_ARR[0]})" >&2
    exit "$NOT_RUN_EXIT"
  fi
  mkdir -p "$OUT/arm64"
  if ! "${CROSS_ARR[@]}" -target "$CROSS_TARGET" -std=c11 -O2 \
      -Wall -Wextra -Werror -ffreestanding -Wno-incompatible-sysroot \
      -I "$HERE" -I "$ROOT/scripts" \
      -c "$HERE/yudi_gmu31_board_archive.c" \
      -o "$OUT/arm64/yudi_gmu31_board_archive.o"; then
    echo "FAIL: arm64 object compile failed (target=$CROSS_TARGET)" >&2
    exit 1
  fi
  check_object_symbols "$OUT/arm64/yudi_gmu31_board_archive.o"
  if ! "${CROSS_ARR[@]}" -target "$CROSS_TARGET" -std=c11 -O2 \
      -Wall -Wextra -Werror -ffreestanding -Wno-incompatible-sysroot \
      -I "$HERE" -I "$ROOT/scripts" \
      -c "$HERE/yudi_gmu31_platform.c" \
      -o "$OUT/arm64/yudi_gmu31_platform.o"; then
    echo "FAIL: arm64 platform core compile failed (target=$CROSS_TARGET)" >&2
    exit 1
  fi
  api_gate "arm64 platform core export gate" \
    "$OUT/arm64/yudi_gmu31_platform.o|yudi_gmu31_platform_evaluate,yudi_gmu31_platform_error_name,yudi_gmu31_platform_required_ready"
  platform_gate_status=$API_GATE_STATUS
  for src in yudi_gmu31_stage5 yudi_gmu31_ready yudi_gmu31_hfi_prep \
             yudi_gmu31_diag; do
    if ! "${CROSS_ARR[@]}" -target "$CROSS_TARGET" -std=c11 -O2 \
        -Wall -Wextra -Werror -ffreestanding -Wno-incompatible-sysroot \
        -I "$HERE" -I "$ROOT/scripts" \
        -c "$HERE/$src.c" -o "$OUT/arm64/$src.o"; then
      echo "FAIL: arm64 compile failed for $src (target=$CROSS_TARGET)" >&2
      exit 1
    fi
  done
  api_gate "arm64 stage5 core export gate" \
    "$OUT/arm64/yudi_gmu31_stage5.o|yudi_gmu31_stage5_evaluate,yudi_gmu31_stage5_error_name,yudi_gmu31_stage5_required_ready"
  api_gate "arm64 ready registry export gate" \
    "$OUT/arm64/yudi_gmu31_ready.o|yudi_gmu31_ready_report,yudi_gmu31_ready_mask,yudi_gmu31_ready_required,yudi_gmu31_ready_error_name"
  api_gate "arm64 hfi prep export gate" \
    "$OUT/arm64/yudi_gmu31_hfi_prep.o|yudi_gmu31_hfi_prep,yudi_gmu31_hfi_prep_error_name"
  api_gate "arm64 diag export gate" \
    "$OUT/arm64/yudi_gmu31_diag.o|yudi_gmu31_diag_build,yudi_gmu31_diag_format,yudi_gmu31_diag_emit_once"
  API_GATE_STATUS=$platform_gate_status
  if [ "$API_GATE_STATUS" = PASS ]; then
    ARM64_STATUS="PASS ($CROSS_TARGET)"
  else
    ARM64_STATUS="NOT_RUN ($CROSS_TARGET export gate: unsupported object format)"
  fi
fi

if [ "$ASAN_AVAILABLE" -eq 1 ]; then
  echo "PASS: board archive host suite (ASan+UBSan; arm64: $ARM64_STATUS)"
else
  echo "PASS: board archive host suite (UBSan); NOT_RUN: ASan runtime unavailable; arm64: $ARM64_STATUS"
fi
