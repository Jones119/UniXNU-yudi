#!/bin/bash
# Phase C stage40 read-only census candidate: platform MMIO contract and
# read-only census core host verification. Never touches a device, real MMIO,
# RPMh write path, CM3, HFI, DDR, SMMU, boot-args, archive registration or logs.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT_BASE=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}
case "$OUT_BASE" in
  /*) ;;
  *) OUT_BASE="$ROOT/$OUT_BASE" ;;
esac
OUT="$OUT_BASE/stage40-census"
mkdir -p "$OUT"
cd "$HERE"

CC=${CC:-clang}
read -r -a CC_CMD <<<"$CC"

# Sanitizer capability probes. Record ASan as NOT_RUN when the compiler cannot
# link/enforce it; never claim ASan evidence it did not produce.
SAN_FLAGS=()
ASAN_PROBE="$OUT/asan-probe.c"
UBSAN_PROBE="$OUT/ubsan-probe.c"
cat > "$ASAN_PROBE" <<'EOF'
#include <stdlib.h>
int main(void) { char *p = (char *)malloc(4); p[5] = 1; free(p); return 0; }
EOF
cat > "$UBSAN_PROBE" <<'EOF'
#include <stdio.h>
int main(void) { int x = 2147483647; x += 1; printf("%d\n", x); return 0; }
EOF
if "${CC_CMD[@]}" -fsanitize=address -fno-sanitize-recover=all \
    "$ASAN_PROBE" -o "$OUT/asan-probe" >/dev/null 2>&1; then
  if "$OUT/asan-probe" >/dev/null 2>&1; then
    echo "ASan self-check: FAIL (heap overflow was not reported)" >&2
    exit 1
  fi
  echo "ASan self-check: PASS"
  if "${CC_CMD[@]}" -fsanitize=undefined -fno-sanitize-recover=all \
      "$UBSAN_PROBE" -o "$OUT/ubsan-probe" >/dev/null 2>&1 &&
      ! ( UBSAN_OPTIONS=halt_on_error=1 "$OUT/ubsan-probe" >/dev/null 2>&1 ) 2>/dev/null; then
    echo "UBSan self-check: PASS"
    SAN_FLAGS=(-fsanitize=address,undefined -fno-sanitize-recover=all
               -fno-omit-frame-pointer)
  else
    echo "UBSan self-check: FAIL" >&2
    exit 1
  fi
else
  echo "ASan self-check: NOT_RUN (cannot link -fsanitize=address)"
  if "${CC_CMD[@]}" -fsanitize=undefined -fno-sanitize-recover=all \
      "$UBSAN_PROBE" -o "$OUT/ubsan-probe" >/dev/null 2>&1 &&
      ! ( UBSAN_OPTIONS=halt_on_error=1 "$OUT/ubsan-probe" >/dev/null 2>&1 ) 2>/dev/null; then
    echo "UBSan self-check: PASS (ASan NOT_RUN; UBSan used as alternative)"
    SAN_FLAGS=(-fsanitize=undefined -fno-sanitize-recover=all
               -fno-omit-frame-pointer)
  else
    echo "UBSan self-check: NOT_RUN (cannot link/report -fsanitize=undefined)"
    echo "Alternative evidence: -O0/-O2 wall/error builds and contracted tests"
  fi
fi
rm -f "$ASAN_PROBE" "$UBSAN_PROBE" "$OUT/asan-probe" "$OUT/ubsan-probe"

run_case() {
  local name=$1
  shift
  local san_bin="$OUT/$name-san"
  local o2_bin="$OUT/$name-o2"
  "${CC_CMD[@]}" -std=c11 -Wall -Wextra -Werror -UNDEBUG "${SAN_FLAGS[@]}" \
    -I "$HERE" -I "$ROOT/scripts" "$@" -o "$san_bin"
  "$san_bin"
  "${CC_CMD[@]}" -std=c11 -O2 -Wall -Wextra -Werror -UNDEBUG \
    -I "$HERE" -I "$ROOT/scripts" "$@" -o "$o2_bin"
  "$o2_bin"
}

run_case test-rpmh-platform \
  test_yudi_rpmh_platform.c yudi_rpmh_platform.c yudi_cmd_db.c

run_case test-icc-census-core \
  test_yudi_icc_census_core.c yudi_icc_census_core.c yudi_rpmh_platform.c \
  yudi_icc_census.c yudi_icc.c yudi_icc_sampler.c yudi_cmd_db.c \
  yudi_cx_power.c

# Production safety boundary evidence: release_ready() stays 0, stage31 calls
# stay 0, and the three eligibility flags stay 0. These existing probes are
# rebuilt without any host-test macros.
"${CC_CMD[@]}" -std=c11 -O2 -Wall -Wextra -Werror -UNDEBUG \
  -DYUDI_IRS_TRUSTED_PLATFORM -I "$HERE" -I "$ROOT/scripts" \
  test_yudi_phasec_production.c yudi_icc_release_source.c yudi_icc_lease.c \
  yudi_gmu31_gate.c yudi_gmu31_xnu.c yudi_gmu_evidence_source.c \
  yudi_gmu_log31.c yudi_rpmh_adapter.c yudi_rpmh_transport.c yudi_cmd_db.c \
  -o "$OUT/test-phasec-production-safety"
"$OUT/test-phasec-production-safety"
"${CC_CMD[@]}" -std=c11 -O2 -Wall -Wextra -Werror -UNDEBUG \
  -I "$HERE" -I "$ROOT/scripts" \
  test_yudi_icc_lease.c yudi_icc_lease.c -o "$OUT/test-icc-lease-safety"
"$OUT/test-icc-lease-safety"
echo "safety boundary: release_ready=0, stage31_calls=0, eligibilities=0"

# Production source gate: no hardcoded diting/yudi physical addresses, no
# mapping call, no write invocation, no CM3/HFI/DDR/SMMU/GPU-start path.
python3 - "$HERE" <<'PYGATE'
import pathlib
import re
import sys

here = pathlib.Path(sys.argv[1])
files = [
    here / "yudi_rpmh_platform.h", here / "yudi_rpmh_platform.c",
    here / "yudi_icc_census_core.h", here / "yudi_icc_census_core.c",
]
forbidden = [
    r"0x17a[0-9a-f]*", r"0xaf2[0-9a-f]*", r"0x8086[0-9a-f]*",
    r"ioremap", r"IOMemoryMap", r"kIOMap",
    r"CM3_SYSRESET", r"HFI_CTRL_INIT",
    r"yudi_gmu", r"yudi_hfi", r"yudi_icc_send_batch", r"yudi_icc_commit_run",
    r"send_batch", r"commit_run", r"write_reg",
    r"->write32", r"\.write32\s*\(",
]
forbidden_upper = [r"\bCM3\b", r"\bHFI\b", r"\bSMMU\b", r"\bDDR\b"]
for path in files:
    text = path.read_text(encoding="utf-8")
    stripped = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    stripped = re.sub(r"//[^\n]*", "", stripped)
    for pattern in forbidden:
        match = re.search(pattern, stripped, flags=re.I)
        if match:
            print(f"production source gate: FAIL {path.name}: {match.group(0)}",
                  file=sys.stderr)
            raise SystemExit(1)
    for pattern in forbidden_upper:
        match = re.search(pattern, stripped)
        if match:
            print(f"production source gate: FAIL {path.name}: {match.group(0)}",
                  file=sys.stderr)
            raise SystemExit(1)
print("production source gate: PASS (no hardcoded address/mapping/write path)")
PYGATE

# arm64 freestanding object compile and symbol-string gate.
ARCH="$OUT/arm64"
mkdir -p "$ARCH"
TARGET_OK=
if [[ "$CC" == *zig* || "$CC" == *ziglang* ]]; then
  candidates=(aarch64-freestanding)
else
  candidates=(arm64-apple-ios17.0 aarch64-ios.17.0 aarch64-linux-gnu)
fi
for candidate in "${candidates[@]}" "${CROSS_TARGET:-}"; do
  [ -n "$candidate" ] || continue
  if "${CC_CMD[@]}" -target "$candidate" -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding -I "$HERE" -I "$ROOT/scripts" \
      -c yudi_rpmh_platform.c -o "$ARCH/yudi_rpmh_platform.o" \
      >/dev/null 2>&1; then
    TARGET_OK=$candidate
    break
  fi
done
if [ -n "$TARGET_OK" ]; then
  "${CC_CMD[@]}" -target "$TARGET_OK" -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding -I "$HERE" -I "$ROOT/scripts" \
    -c yudi_icc_census_core.c -o "$ARCH/yudi_icc_census_core.o"
  python3 - "$ARCH/yudi_rpmh_platform.o" "$ARCH/yudi_icc_census_core.o" <<'PYOBJ'
import pathlib
import struct
import sys

forbidden = [
    b"yudi_gmu31_xnu_stage31", b"yudi_gmu31_xnu_stage32",
    b"yudi_gmu31_archive", b"yudi_gmu_", b"yudi_hfi_",
    b"CM3_SYSRESET", b"HFI_CTRL_INIT", b"yudi_icc_send_batch",
    b"yudi_icc_commit_run", b"yudi_icc_census_test_",
    b"yudi_rpmh_adapter_test_", b"yudi_irs_test_",
]
for name in sys.argv[1:]:
    path = pathlib.Path(name)
    data = path.read_bytes()
    if data[:4] == b"\x7fELF" and len(data) >= 20:
        machine = struct.unpack_from("<H", data, 18)[0]
        if machine != 0xB7:
            raise SystemExit(f"arm64 gate: FAIL {name}: ELF machine {machine:#x}")
    elif data[:4] in (b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe") and len(data) >= 8:
        cputype = struct.unpack_from("<I", data, 4)[0]
        if cputype != 0x0100000C:
            raise SystemExit(f"arm64 gate: FAIL {name}: Mach-O cputype {cputype:#x}")
    else:
        raise SystemExit(f"arm64 gate: FAIL {name}: unknown object format")
    for token in forbidden:
        if token in data:
            raise SystemExit(f"arm64 gate: FAIL {name}: forbidden token {token!r}")
print("arm64 object/symbol gate: PASS (%s)" % sys.argv[1:])
PYOBJ
  echo "arm64 object/symbol check: PASS (target $TARGET_OK)"
else
  echo "NOT_RUN: arm64 object compile (no usable arm64 target for CC='$CC')"
  exit 77
fi

if [ "${YUDI_STAGE40_SKIP_MUTATIONS:-0}" != 1 ]; then
  CC="$CC" python3 "$HERE/mutate-yudi-icc-census-core.py"
fi

echo "stage40 census candidate host tests: PASS"
