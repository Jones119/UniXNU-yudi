#!/bin/bash
# Isolated yudi GMU/HFI host checks (S1 slice). Never touches a device.
#
# Covers CM3 release/FW_INIT/HFI INIT, the HFI queue table + ring + gen7 ACK,
# and the fault-injection matrix (io/timeout/pending ddr_commit and corrupted
# HFI queue state). Deliberately separate from run-host-tests.sh so the
# integration session can wire it into the shared suite.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}/gmu
CC=${CC:-clang}

# Stage31 evidence-source binding and the gmu31 record printer depend only on
# yudi_gmu.h, so they run before the UniXNU checkout/firmware requirement.
mkdir -p "$OUT"
LOCAL_FLAGS=(-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer -I "$HERE")

"$CC" "${LOCAL_FLAGS[@]}" -o "$OUT/test-yudi-gmu-evidence-source" \
  "$HERE/test_yudi_gmu_evidence_source.c" "$HERE/yudi_gmu_evidence_source.c"
"$OUT/test-yudi-gmu-evidence-source"

"$CC" "${LOCAL_FLAGS[@]}" -o "$OUT/test-yudi-gmu-log31" \
  "$HERE/test_yudi_gmu_log31.c" "$HERE/yudi_gmu_log31.c" \
  "$HERE/yudi_gmu_evidence_source.c"
"$OUT/test-yudi-gmu-log31"

"$CC" "${LOCAL_FLAGS[@]}" -o "$OUT/test-yudi-gmu31-xnu" \
  "$HERE/test_yudi_gmu31_xnu.c" "$HERE/yudi_gmu31_xnu.c" \
  "$HERE/yudi_gmu_evidence_source.c" "$HERE/yudi_gmu_log31.c" \
  "$HERE/yudi_gmu_platform.c"
"$OUT/test-yudi-gmu31-xnu"

"$CC" "${LOCAL_FLAGS[@]}" -o "$OUT/test-yudi-hfi-contract" \
  "$HERE/test_yudi_hfi_contract.c" "$HERE/yudi_hfi_contract.c" \
  "$HERE/yudi_hfi.c"
"$OUT/test-yudi-hfi-contract"

"$CC" -std=c11 -O2 -Wall -Wextra -Werror -I "$HERE" \
  -o "$OUT/test-yudi-hfi-contract-o2" \
  "$HERE/test_yudi_hfi_contract.c" "$HERE/yudi_hfi_contract.c" \
  "$HERE/yudi_hfi.c"
"$OUT/test-yudi-hfi-contract-o2"

"$CC" "${LOCAL_FLAGS[@]}" -o "$OUT/test-yudi-hfi" \
  "$HERE/test_yudi_hfi.c" "$HERE/yudi_hfi.c"
"$OUT/test-yudi-hfi"

GATE_FLAGS=(-DYUDI_IRS_TRUSTED_PLATFORM -DYUDI_IRS_HOST_TEST_READINESS
  -I "$HERE" -I "$ROOT/scripts")
"$CC" "${LOCAL_FLAGS[@]}" "${GATE_FLAGS[@]}" \
  -o "$OUT/test-yudi-gmu31-gate" \
  "$HERE/test_yudi_gmu31_gate.c" "$HERE/yudi_gmu31_gate.c" \
  "$HERE/yudi_gmu31_xnu.c" "$HERE/yudi_gmu_evidence_source.c" \
  "$HERE/yudi_gmu_log31.c" "$HERE/yudi_gmu_platform.c"
"$OUT/test-yudi-gmu31-gate"

"$CC" -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer "${GATE_FLAGS[@]}" \
  -o "$OUT/test-yudi-gmu31-gate-o2" \
  "$HERE/test_yudi_gmu31_gate.c" "$HERE/yudi_gmu31_gate.c" \
  "$HERE/yudi_gmu31_xnu.c" "$HERE/yudi_gmu_evidence_source.c" \
  "$HERE/yudi_gmu_log31.c" "$HERE/yudi_gmu_platform.c"
"$OUT/test-yudi-gmu31-gate-o2"

if [ -z "${UNIXNU:-}" ]; then
  for candidate in "$ROOT/../UniXNU" "$ROOT/../../UniXNU"; do
    if [ -d "$candidate/kits/AdrenoFirmware" ]; then UNIXNU=$candidate; break; fi
  done
fi
: "${UNIXNU:?set UNIXNU to the UniXNU checkout}"

FW=${YUDI_GMU_FW:-}
if [ -z "$FW" ]; then
  for candidate in \
    "$ROOT/.cache/firmware/stock-firmware/vendor/firmware/gmu_gen70000.bin" \
    "$ROOT/../UniXNU-yudi/.cache/firmware/stock-firmware/vendor/firmware/gmu_gen70000.bin" \
    "$ROOT/../../UniXNU-yudi/.cache/firmware/stock-firmware/vendor/firmware/gmu_gen70000.bin"; do
    if [ -f "$candidate" ]; then FW=$candidate; break; fi
  done
fi
if [ -z "$FW" ] || [ ! -f "$FW" ]; then
  echo "missing gmu_gen70000.bin; set YUDI_GMU_FW to the pinned stock firmware" >&2
  exit 2
fi

mkdir -p "$OUT"
HOST_FLAGS=(-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer -I "$HERE" -I "$UNIXNU/kits/AdrenoFirmware")

"$CC" "${HOST_FLAGS[@]}" -o "$OUT/test-yudi-gmu" \
  "$HERE/test_yudi_gmu.c" "$HERE/yudi_gmu.c" \
  "$UNIXNU/kits/AdrenoFirmware/AdrenoFirmware.c"
"$OUT/test-yudi-gmu" "$FW"

"$CC" "${HOST_FLAGS[@]}" -o "$OUT/test-yudi-gmu-prepare" \
  "$HERE/test_yudi_gmu_prepare.c" "$HERE/yudi_gmu.c" \
  "$UNIXNU/kits/AdrenoFirmware/AdrenoFirmware.c"
"$OUT/test-yudi-gmu-prepare"

if [ "${YUDI_GMU_ARM64:-1}" = 1 ]; then
  mkdir -p "$OUT/arm64"
  for src in yudi_gmu yudi_hfi yudi_hfi_contract yudi_gmu_evidence_source \
             yudi_gmu_log31 yudi_gmu31_xnu yudi_gmu31_gate yudi_gmu_platform; do
    xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding \
      -I "$HERE" -I "$ROOT/scripts" -I "$UNIXNU/kits/AdrenoFirmware" \
      -c "$HERE/$src.c" -o "$OUT/arm64/$src.o"
  done
  file "$OUT/arm64/yudi_gmu.o" "$OUT/arm64/yudi_hfi.o" \
    "$OUT/arm64/yudi_hfi_contract.o" \
    "$OUT/arm64/yudi_gmu_evidence_source.o" "$OUT/arm64/yudi_gmu_log31.o" \
    "$OUT/arm64/yudi_gmu31_xnu.o" "$OUT/arm64/yudi_gmu31_gate.o" \
    "$OUT/arm64/yudi_gmu_platform.o"
  # New modules must be freestanding: only project-internal references and
  # stack guards may remain undefined (no libc, no runtime helpers).
  for obj in yudi_hfi_contract yudi_gmu_evidence_source yudi_gmu_log31 \
             yudi_gmu31_xnu yudi_gmu31_gate yudi_gmu_platform; do
    for symbol in $(xcrun llvm-nm -u "$OUT/arm64/$obj.o" | awk '{print $NF}'); do
      case "$symbol" in
        U|___stack_chk_fail|___stack_chk_guard|\
        _yudi_hfi_*|yudi_hfi_*|\
        _yudi_ges_*|yudi_ges_*|\
        _yudi_gmu_log31_emit|yudi_gmu_log31_emit|\
        _yudi_gmu31_*|yudi_gmu31_*|\
        _yudi_irs_*|yudi_irs_*|\
        _yudi_gmu_release_evidence_check|yudi_gmu_release_evidence_check|\
        _yudi_gmu_start_stage31|yudi_gmu_start_stage31) ;;
        *)
          printf 'Unexpected %s undefined symbol: %s\n' "$obj" "$symbol" >&2
          exit 1
          ;;
      esac
    done
  done
fi

echo "PASS: isolated yudi GMU/HFI suite"
