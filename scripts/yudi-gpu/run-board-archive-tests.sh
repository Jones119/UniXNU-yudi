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
platform_lines=$("$OUT/test-yudi-gmu31-platform-resolve" | tee \
  "$OUT/gmu31-platform-resolve.log" | grep -c '^PASS:')
if [ "$platform_lines" -lt 26 ]; then
  echo "FAIL: gmu31 platform validation reported $platform_lines PASS lines" >&2
  exit 1
fi
echo "gmu31 platform record validation: PASS ($platform_lines cases)"

"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror "${SAN_FLAGS[@]}" -O2 \
  -I "$HERE" -I "$ROOT/scripts" "${PLATFORM_SOURCES[@]}" \
  -o "$OUT/test-yudi-gmu31-platform-resolve-o2"
"$OUT/test-yudi-gmu31-platform-resolve-o2" > /dev/null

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
check_api_exports() {
  python3 - "$@" <<'PY'
import struct
import sys

failed = False
for spec in sys.argv[1:]:
    path, names = spec.split("|")
    want = set(names.split(","))
    data = open(path, "rb").read()
    if data[:4] != b"\x7fELF" or data[4] != 2:
        print(f"api export gate: {path}: not ELF64", file=sys.stderr)
        sys.exit(1)
    endian = "<" if data[5] == 1 else ">"
    shoff = struct.unpack_from(endian + "Q", data, 40)[0]
    shentsize, shnum = struct.unpack_from(endian + "HH", data, 58)
    secs = [struct.unpack_from(endian + "IIQQQQIIQQ", data,
                               shoff + i * shentsize) for i in range(shnum)]
    defined = []
    leaked = []
    for sh in secs:
        if sh[1] != 2:
            continue
        strtab = secs[sh[6]]
        for j in range(1, sh[5] // sh[9]):
            st = struct.unpack_from(endian + "IBBHQQ", data,
                                    sh[4] + j * sh[9])
            name_off, info, other, shndx = st[0], st[1], st[2], st[3]
            end = data.index(b"\0", strtab[4] + name_off)
            name = data[strtab[4] + name_off:end].decode()
            if not name:
                continue
            if "_test_" in name or name.startswith("test_"):
                leaked.append(name)
            if shndx != 0 and (info >> 4) in (1, 2):
                defined.append((name, info & 0xf, other & 3))
    names_found = {n for n, _, _ in defined}
    spec_failed = False
    if names_found != want:
        print(f"api export gate: {path}: unexpected exports "
              f"{sorted(names_found)} (want {sorted(want)})", file=sys.stderr)
        spec_failed = True
    for name, typ, vis in defined:
        if typ != 2 or vis != 0:
            print(f"api export gate: {path}: bad ABI symbol {name} "
                  f"type={typ} visibility={vis}", file=sys.stderr)
            spec_failed = True
    if leaked:
        print(f"api export gate: {path}: test seam leaked {sorted(set(leaked))}",
              file=sys.stderr)
        spec_failed = True
    if spec_failed:
        failed = True
    else:
        print(f"api export gate: PASS ({path.rsplit('/', 1)[-1]}: "
              f"{sorted(want)})")
sys.exit(1 if failed else 0)
PY
}

"${CC_ARR[@]}" -std=c11 -O2 -Wall -Wextra -Werror \
  -I "$HERE" -I "$ROOT/scripts" \
  -c "$HERE/yudi_gmu31_platform.c" \
  -o "$OUT/yudi_gmu31_platform_prod_host.o"
check_api_exports \
  "$OUT/yudi_gmu31_platform_prod_host.o|yudi_gmu31_platform_evaluate,yudi_gmu31_platform_error_name,yudi_gmu31_platform_required_ready"
if [ -f "$OUT/yudi_gmu31_platform_xnu_stub.o" ]; then
  check_api_exports \
    "$OUT/yudi_gmu31_platform_xnu_stub.o|yudi_gmu31_xnu_platform_backend,yudi_gmu31_xnu_platform_status"
else
  echo "NOT_RUN: XNU platform provider export gate (no stub object)" >&2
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
  "$HERE/yudi_hfi_contract.c" "$HERE/yudi_hfi.c" \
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
  check_api_exports \
    "$OUT/arm64/yudi_gmu31_platform.o|yudi_gmu31_platform_evaluate,yudi_gmu31_platform_error_name,yudi_gmu31_platform_required_ready"
  ARM64_STATUS="PASS ($CROSS_TARGET)"
fi

if [ "$ASAN_AVAILABLE" -eq 1 ]; then
  echo "PASS: board archive host suite (ASan+UBSan; arm64: $ARM64_STATUS)"
else
  echo "PASS: board archive host suite (UBSan); NOT_RUN: ASan runtime unavailable; arm64: $ARM64_STATUS"
fi
