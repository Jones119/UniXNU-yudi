#!/usr/bin/env bash
# S3 Metal/IOGPU host test runner. Runs only in this worktree; no device,
# fastboot, adb, kernel build, IOGPU instance or Metal runtime is touched.
set -euo pipefail

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
UNIXNU=${UNIXNU:-"$ROOT/../../UniXNU"}
UNIXNU=$(CDPATH= cd -- "$UNIXNU" && pwd)
B=${YUDI_GPU_BUILD:-"$ROOT/build/yudi-gpu-host"}
METAL_BUILD="$B/adreno-metal"
COMPONENT="$ROOT/components/AdrenoMetal"
REPORT="$ROOT/metal/reports/run-results.txt"
CC=${CC:-clang}
CXX=${CXX:-clang++}

mkdir -p "$METAL_BUILD" "$(dirname "$REPORT")"
exec > >(tee "$REPORT") 2>&1

echo "== S3 Metal/IOGPU host tests =="
echo "worktree: $ROOT"
echo "UniXNU:   $UNIXNU"
echo "build:    $METAL_BUILD"
echo "date:     $(date -Is)"
echo

echo "-- 1. static ABI contract --"
UNIXNU="$UNIXNU" python3 "$ROOT/metal/tests/check_abi_contract.py"
echo

echo "-- 2. chip profile + frontend fake transport --"
$CC -std=c11 -O2 -Wall -Wextra -Werror -c "$UNIXNU/kits/AdrenoPM4/AdrenoPM4.c" -o "$METAL_BUILD/AdrenoPM4.o"
$CXX -std=c++17 -O2 -Wall -Wextra -Werror \
    -I "$COMPONENT" -I "$COMPONENT/tests/shim" -I "$UNIXNU/drivers/Adreno740" -I "$UNIXNU/kits/AdrenoPM4" \
    "$COMPONENT/tests/test_chip_profile.cpp" -o "$METAL_BUILD/test-chip-profile"
$CXX -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I "$COMPONENT/tests/shim" -I "$UNIXNU/drivers/Adreno740" -I "$UNIXNU/kits/AdrenoPM4" \
    "$COMPONENT/tests/fake_transport_test.cpp" "$UNIXNU/drivers/Adreno740/NativeAdrenoClient.cpp" \
    "$METAL_BUILD/AdrenoPM4.o" -o "$METAL_BUILD/test-fake-transport"
"$METAL_BUILD/test-chip-profile"
"$METAL_BUILD/test-fake-transport"
echo

echo "-- 3. arm64 Mach-O compile of the new profile header --"
cat > "$METAL_BUILD/chip_profile_arm64_probe.cpp" <<'EOF'
#include "NativeAdrenoChipProfile.h"
extern "C" unsigned yudi_chip_profile_probe(void) {
    return native_adreno::kYudiA730v3.chip_id ^ native_adreno::kYudi21H461Abi.provider_instance_bytes;
}
EOF
$CXX -std=c++17 -target arm64-apple-ios17.0 -ffreestanding -Wall -Wextra -Werror \
    -I "$COMPONENT" -c "$METAL_BUILD/chip_profile_arm64_probe.cpp" -o "$METAL_BUILD/chip-profile-arm64.o"
file "$METAL_BUILD/chip-profile-arm64.o"
if command -v llvm-nm >/dev/null 2>&1; then llvm-nm "$METAL_BUILD/chip-profile-arm64.o" | grep -E 'kYudi|_yudi_chip_profile_probe' || true; fi
echo

echo "PASS run-metal-tests: all host checks passed; no GPU, kernel or Metal executed"
