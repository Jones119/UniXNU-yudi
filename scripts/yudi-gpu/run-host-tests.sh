#!/bin/bash
# Reproduce the yudi GMU host checks. Never touches a device or kernel image.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
UNIXNU=${UNIXNU:-$(cd "$ROOT/../UniXNU" && pwd)}
FW=${YUDI_GMU_FW:-$ROOT/.cache/firmware/stock-firmware/vendor/firmware/gmu_gen70000.bin}
OUT=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}
mkdir -p "$OUT"
if [ ! -f "$FW" ]; then
  echo "missing $FW; extract it from the pinned stock vendor.img first" >&2
  exit 2
fi
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" -I "$UNIXNU/kits/AdrenoFirmware" \
  "$HERE/test_yudi_gmu.c" "$HERE/yudi_gmu.c" \
  "$UNIXNU/kits/AdrenoFirmware/AdrenoFirmware.c" \
  -o "$OUT/test-yudi-gmu-san"
"$OUT/test-yudi-gmu-san" "$FW"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" -I "$UNIXNU/kits/AdrenoFirmware" \
  "$HERE/test_yudi_gmu_prepare.c" "$HERE/yudi_gmu.c" \
  "$UNIXNU/kits/AdrenoFirmware/AdrenoFirmware.c" \
  -o "$OUT/test-yudi-gmu-prepare-san"
"$OUT/test-yudi-gmu-prepare-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gpu_profile.c" "$HERE/yudi_gpu_profile.c" \
  -o "$OUT/test-yudi-gpu-profile-san"
"$OUT/test-yudi-gpu-profile-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_cmd_db.c" "$HERE/yudi_cmd_db.c" \
  -o "$OUT/test-yudi-cmd-db-san"
"$OUT/test-yudi-cmd-db-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_cx_power.c" "$HERE/yudi_cx_power.c" \
  -o "$OUT/test-yudi-cx-power-san"
"$OUT/test-yudi-cx-power-san"
YUDI_GPU_BUILD="$OUT" CC=${CC:-clang} \
  bash "$HERE/run-clock-vote-test.sh"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_icc.c" "$HERE/yudi_icc.c" \
  "$HERE/yudi_cmd_db.c" "$HERE/yudi_cx_power.c" \
  -o "$OUT/test-yudi-icc-san"
"$OUT/test-yudi-icc-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_icc_aggregate.c" "$HERE/yudi_icc.c" \
  "$HERE/yudi_cmd_db.c" "$HERE/yudi_cx_power.c" \
  -o "$OUT/test-yudi-icc-aggregate-san"
"$OUT/test-yudi-icc-aggregate-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_rsc_evidence.c" "$HERE/yudi_rsc_evidence.c" \
  -o "$OUT/test-yudi-rsc-evidence-san"
"$OUT/test-yudi-rsc-evidence-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_voter_model.c" "$HERE/yudi_voter_model.c" \
  -o "$OUT/test-yudi-voter-model-san"
"$OUT/test-yudi-voter-model-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_icc_txn.c" "$HERE/yudi_icc_txn.c" \
  -o "$OUT/test-yudi-icc-txn-san"
"$OUT/test-yudi-icc-txn-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_provider_ledger.c" \
  "$HERE/yudi_provider_ledger.c" "$HERE/yudi_voter_model.c" \
  -o "$OUT/test-yudi-provider-ledger-san"
"$OUT/test-yudi-provider-ledger-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_icc_evidence.c" "$HERE/yudi_icc_evidence.c" \
  "$HERE/yudi_session_id.c" \
  "$HERE/yudi_provider_ledger.c" "$HERE/yudi_voter_model.c" \
  -o "$OUT/test-yudi-icc-evidence-san"
"$OUT/test-yudi-icc-evidence-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_icc_lease.c" "$HERE/yudi_icc_lease.c" \
  -o "$OUT/test-yudi-icc-lease-san"
"$OUT/test-yudi-icc-lease-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_icc_runtime.c" "$HERE/yudi_icc_lease.c" \
  -pthread -o "$OUT/test-yudi-icc-runtime-san"
"$OUT/test-yudi-icc-runtime-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$ROOT/scripts" -I "$HERE" \
  "$HERE/test_yudi_rsc_shared.c" "$ROOT/scripts/yudi_rsc_runtime.c" \
  "$HERE/yudi_icc_lease.c" -pthread -o "$OUT/test-yudi-rsc-shared-san"
"$OUT/test-yudi-rsc-shared-san"
"$OUT/test-yudi-rsc-shared-san" failure
"$OUT/test-yudi-rsc-shared-san" init-race
for registration_mode in 0 1 2; do
  "$OUT/test-yudi-rsc-shared-san" registration-race "$registration_mode"
done
# S0 ICC/transport release-source provenance, seal and retained negative
# cases.  Own script so integration cannot silently skip it.
YUDI_GPU_BUILD="$OUT" bash "$HERE/run-icc-release-tests.sh"
# S0 RPMh/RSC host transport contract: fake-backend normal, timeout, partial,
# re-entry, wrong TCS and invalid-argument cases.  Own script so integration
# cannot silently skip it; no real MMIO or device access.
YUDI_GPU_BUILD="$OUT" bash "$HERE/run-rpmh-transport-tests.sh"
# S0 Phase C offline RPMh/ICC adapter: caller-derived TCS/cmd-db/BCM votes,
# backend isolation and retained diagnostics. Own script so integration cannot
# silently skip it; no real MMIO or device access.
YUDI_GPU_BUILD="$OUT" bash "$HERE/run-rpmh-adapter-tests.sh"
# S0 Phase C stage40 read-only census candidate: platform MMIO host contract and
# read-only census core. Own script so integration cannot silently skip it; no
# real MMIO, device access, archive registration or boot-arg.
YUDI_GPU_BUILD="$OUT" CC="${CC:-clang}" bash "$HERE/run-stage40-census-tests.sh"
python3 "$ROOT/scripts/test-yudi-rsc-runtime-build.py"
python3 "$ROOT/scripts/test-yudi-gpu-power-probe.py"
python3 "$ROOT/scripts/test-yudi-gpu-power.py"
# S2 stage31 honest path: no production source may add a test symbol, a
# host-test seam, a ready registry write, a prepared=1 or a boot argument that
# is enabled by default. The mutation suite proves every rule can turn red.
python3 "$HERE/check-stage31-no-forgery.py"
python3 "$HERE/test-stage31-no-forgery.py"
# Stage31 read-only owner observation core: a pure-C classifier over already
# observed read-only facts. Self-contained (no UniXNU checkout, firmware or
# device) and it lints the module for the write-callback freedom it claims.
# It runs its two lints first and then exits 77 (NOT_RUN) when no C compiler is
# present, so 77 is reported here and the remaining gates still run.
YUDI_GPU_BUILD="$OUT" CC="${CC:-clang}" \
  bash "$HERE/run-owner-probe-tests.sh" || {
  rc=$?
  if [ "$rc" -ne 77 ]; then exit "$rc"; fi
  printf 'NOT_RUN: stage31 owner probe C host tests (no C compiler)\n'
}
# Stage31 CLOCK owner readiness producer: read-only six-condition walk over the
# existing GMU window, one owner report only when every condition is proven.
# Self-contained; 77 (NOT_RUN) when no C compiler is present.
YUDI_GPU_BUILD="$OUT" CC="${CC:-clang}" \
  bash "$HERE/run-clock-ready-tests.sh" || {
  rc=$?
  if [ "$rc" -ne 77 ]; then exit "$rc"; fi
  printf 'NOT_RUN: stage31 clock-ready C host tests (no C compiler)\n'
}
# Stage31 CLOCK read-only observation extension: three-sample read-only
# observation of GX GDSCR, CX HW_CTRL and the GCC GPLL0 branch word, behind the
# same inherited cx-read gate, with no report path. Self-contained; 77
# (NOT_RUN) when no C compiler is present.
YUDI_GPU_BUILD="$OUT" CC="${CC:-clang}" \
  bash "$HERE/run-clk-read-ext-tests.sh" || {
  rc=$?
  if [ "$rc" -ne 77 ]; then exit "$rc"; fi
  printf 'NOT_RUN: stage31 clk-read-ext C host tests (no C compiler)\n'
}
# Stage31 clock-tree write candidate (S1-S5 request order, G1-G8 zero-write
# gates, the already-on conjunction, stop-and-never-retry and the UNREAD form)
# behind its own default-off boot argument. Self-contained; 77 (NOT_RUN) when no
# C compiler is present. Host-only: it proves no clock rate and no device state.
YUDI_GPU_BUILD="$OUT" CC="${CC:-clang}" CXX="${CXX:-clang++}" \
  bash "$HERE/run-clock-write-tests.sh" || {
  rc=$?
  if [ "$rc" -ne 77 ]; then exit "$rc"; fi
  printf 'NOT_RUN: stage31 clock-write C host tests (no C compiler)\n'
}
# S0 UniXNU-side ADT whitelist gate: the checked devicetree.py belongs to a
# UniXNU checkout, so 77 (NOT_RUN) is a loud SKIP here, not a pass.  Point
# UNIXNU at a checkout to actually gate the four STRINGS names and the
# AAPL,phandle append/dedupe branch.
python3 "$ROOT/scripts/test-devicetree-adt-strings.py" \
  --devicetree "$UNIXNU/scripts/unixnu/devicetree.py" || {
  rc=$?
  if [ "$rc" -ne 77 ]; then exit "$rc"; fi
  printf 'SKIP: UniXNU ADT whitelist gate (%s is not present)\n' \
    "$UNIXNU/scripts/unixnu/devicetree.py"
}
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer -I "$HERE" \
  "$HERE/test_yudi_session_id.c" "$HERE/yudi_session_id.c" \
  -o "$OUT/test-yudi-session-id-san"
"$OUT/test-yudi-session-id-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" -I "$UNIXNU/kits/AdrenoFirmware" \
  "$HERE/test_yudi_icc_commit.c" "$HERE/yudi_icc_commit.c" \
  "$HERE/yudi_icc_commit_gmu.c" \
  "$HERE/yudi_icc_txn.c" "$HERE/yudi_provider_ledger.c" \
  "$HERE/yudi_voter_model.c" "$HERE/yudi_gmu.c" \
  "$UNIXNU/kits/AdrenoFirmware/AdrenoFirmware.c" \
  -o "$OUT/test-yudi-icc-commit-san"
"$OUT/test-yudi-icc-commit-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer -I "$HERE" -I "$UNIXNU/kits/AdrenoFirmware" \
  "$HERE/test_yudi_icc_commit_fault.c" \
  "$HERE/yudi_icc_commit_gmu.c" \
  "$HERE/yudi_icc_txn.c" "$HERE/yudi_provider_ledger.c" \
  "$HERE/yudi_voter_model.c" "$HERE/yudi_gmu.c" \
  "$UNIXNU/kits/AdrenoFirmware/AdrenoFirmware.c" \
  -o "$OUT/test-yudi-icc-commit-fault-san"
"$OUT/test-yudi-icc-commit-fault-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer -I "$HERE" \
  "$HERE/test_yudi_icc_census.c" "$HERE/yudi_icc_census.c" \
  -o "$OUT/test-yudi-icc-census-san"
"$OUT/test-yudi-icc-census-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer -I "$HERE" \
  "$HERE/test_yudi_icc_census_probe.c" "$HERE/yudi_icc_census_probe.c" \
  "$HERE/yudi_icc_sampler.c" "$HERE/yudi_icc.c" "$HERE/yudi_cmd_db.c" \
  "$HERE/yudi_cx_power.c" \
  -o "$OUT/test-yudi-icc-census-probe-san"
"$OUT/test-yudi-icc-census-probe-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer -I "$HERE" \
  "$HERE/test_yudi_icc_sampler.c" "$HERE/yudi_icc_sampler.c" \
  "$HERE/yudi_icc.c" "$HERE/yudi_cmd_db.c" "$HERE/yudi_cx_power.c" \
  -o "$OUT/test-yudi-icc-sampler-san"
"$OUT/test-yudi-icc-sampler-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gpu_access.c" "$HERE/yudi_gpu_access.c" \
  "$HERE/yudi_gpu_profile.c" \
  -o "$OUT/test-yudi-gpu-access-san"
"$OUT/test-yudi-gpu-access-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gpu_clock.c" "$HERE/yudi_gpu_clock.c" \
  -o "$OUT/test-yudi-gpu-clock-san"
"$OUT/test-yudi-gpu-clock-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gpu_rcg.c" "$HERE/yudi_gpu_rcg.c" \
  -o "$OUT/test-yudi-gpu-rcg-san"
  "$OUT/test-yudi-gpu-rcg-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gpu_a1.c" "$HERE/yudi_gpu_a1.c" \
  "$HERE/yudi_gpu_rcg.c" \
  -o "$OUT/test-yudi-gpu-a1-san"
"$OUT/test-yudi-gpu-a1-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gx.c" "$HERE/yudi_gx.c" \
  -o "$OUT/test-yudi-gx-san"
"$OUT/test-yudi-gx-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_hfi.c" "$HERE/yudi_hfi.c" \
  -o "$OUT/test-yudi-hfi-san"
"$OUT/test-yudi-hfi-san"
# S1 GMU/HFI slice: CM3 release gating, ddr_commit result paths, HFI queue
# table/ring corruption and gen7 ACK. Kept in its own script but always run
# from the shared suite so integration cannot silently skip it.
UNIXNU="$UNIXNU" YUDI_GMU_FW="$FW" YUDI_GPU_BUILD="$OUT" \
  bash "$HERE/run-gmu-tests.sh"
# S2 exec slice: BO lease, fence timeline, ring submission and A730 CP
# diff/policy.  Own script, always run here so integration cannot skip it.
YUDI_GPU_BUILD="$OUT" bash "$HERE/run-exec-tests.sh"
# Stage 8 SMMU/CP/ZAP offline contracts: multi-stream SMMU plan/domain/fault,
# ZAP firmware load/verify/release, CP microcode/SQE/real fence and the
# default-off write authorization gate.  Own script, always run here; it exits
# 77 (NOT_RUN) after its Python checks when no C compiler is present.
YUDI_GPU_BUILD="$OUT" bash "$HERE/run-stage8-tests.sh" || {
  rc=$?
  if [ "$rc" -ne 77 ]; then exit "$rc"; fi
  printf 'NOT_RUN: stage8 C host tests (no C compiler)\n'
}
# Stage 8 mutations: every guard above must be reachable by at least one
# negative test.  The script reports 1 on any survivor or unapplied edit and
# 77 when no compiler is available, so this stays NOT_RUN instead of red.
CC="${CC:-}" python3 "$HERE/mutate-yudi-stage8-contract.py" || {
  rc=$?
  if [ "$rc" -ne 77 ]; then exit "$rc"; fi
  printf 'NOT_RUN: stage8 mutations (no C compiler)\n'
}
# Stage 9 Metal/presentation offline contracts: authorization gate, IOGPU
# provider/user-client/queue/submission lifecycle, Turnip profile/handshake and
# the GPU -> GOP handoff/flip contract. Own script, always run here; it exits
# 77 (NOT_RUN) after its Python checks when no C compiler is present.
YUDI_GPU_BUILD="$OUT" bash "$HERE/run-stage9-tests.sh" || {
  rc=$?
  if [ "$rc" -ne 77 ]; then exit "$rc"; fi
  printf 'NOT_RUN: stage9 C host tests (no C compiler)\n'
}
# Stage 9 mutations: every guard above must be reachable by a negative test.
CC="${CC:-}" python3 "$HERE/mutate-yudi-stage9-contract.py" || {
  rc=$?
  if [ "$rc" -ne 77 ]; then exit "$rc"; fi
  printf 'NOT_RUN: stage9 mutations (no C compiler)\n'
}
# Stage 10 offline wrap-up: RPMh/ICC/authority/SMMU/CP/ZAP/stage9/HFI fault
# matrices under a probed sanitizer, bounded deterministic repetition and the
# mutation proof. Own script; 77 means no compiler and is reported, never a
# silent pass. A missing evidence anchor is record drift and leaves that script
# as a real failure (rc=1), so it is never relabelled as "no C compiler" here.
# It does not promote any status, eligibility or boot argument.
YUDI_GPU_BUILD="$OUT" CC="${CC:-clang}" \
  bash "$HERE/run-stage10-offline.sh" || {
  rc=$?
  if [ "$rc" -ne 77 ]; then exit "$rc"; fi
  printf 'NOT_RUN: stage10 offline matrices (no C compiler)\n'
}
# S3 Metal/IOGPU: the suite needs the nested components/AdrenoMetal checkout,
# which is a separate repository and not present in every worktree.  Skip it
# loudly instead of failing the whole suite; the ABI reports are still checked
# by the S3 owner in a tree where the component exists.
if [ -d "$ROOT/components/AdrenoMetal" ]; then
  YUDI_GPU_BUILD="$OUT" bash "$ROOT/run-metal-tests.sh"
else
  printf 'SKIP: S3 Metal/IOGPU suite (components/AdrenoMetal is not checked out)\n'
fi
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gpu_measure.c" "$HERE/yudi_gpu_measure.c" \
  -o "$OUT/test-yudi-gpu-measure-san"
"$OUT/test-yudi-gpu-measure-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gpu_hub_ahb.c" "$HERE/yudi_gpu_hub_ahb.c" \
  -o "$OUT/test-yudi-gpu-hub-ahb-san"
"$OUT/test-yudi-gpu-hub-ahb-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gpu_hub_audit.c" "$HERE/yudi_gpu_hub_audit.c" \
  -o "$OUT/test-yudi-gpu-hub-audit-san"
"$OUT/test-yudi-gpu-hub-audit-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gpu_branch_probe.c" \
  "$HERE/yudi_gpu_branch_probe.c" \
  -o "$OUT/test-yudi-gpu-branch-probe-san"
"$OUT/test-yudi-gpu-branch-probe-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gpu_rcg_probe.c" "$HERE/yudi_gpu_rcg_probe.c" \
  -o "$OUT/test-yudi-gpu-rcg-probe-san"
"$OUT/test-yudi-gpu-rcg-probe-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gpu_ahb_variant.c" \
  "$HERE/yudi_gpu_ahb_variant.c" \
  -o "$OUT/test-yudi-gpu-ahb-variant-san"
"$OUT/test-yudi-gpu-ahb-variant-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gmu_platform.c" \
  "$HERE/yudi_gmu_platform.c" "$HERE/yudi_gmu_audit.c" \
  -o "$OUT/test-yudi-gmu-platform-san"
"$OUT/test-yudi-gmu-platform-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_gmu_prereq.c" "$HERE/yudi_gmu_prereq.c" \
  -o "$OUT/test-yudi-gmu-prereq-san"
"$OUT/test-yudi-gmu-prereq-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" -I "$UNIXNU/kits/ArmSmmu4K" -I "$UNIXNU/kits/AdrenoFirmware" \
  "$HERE/test_yudi_gmu_memory.c" "$HERE/yudi_gmu_memory.c" \
  "$HERE/yudi_gmu_platform.c" "$UNIXNU/kits/ArmSmmu4K/ArmSmmu4K.c" \
  "$UNIXNU/kits/ArmSmmu4K/ArmSmmu4KContext.c" \
  "$UNIXNU/kits/ArmSmmu4K/ArmSmmu4KProgram.c" \
  "$UNIXNU/kits/ArmSmmu4K/ArmSmmu4KAudit.c" \
  "$UNIXNU/kits/AdrenoFirmware/AdrenoFirmware.c" \
  -o "$OUT/test-yudi-gmu-memory-san"
"$OUT/test-yudi-gmu-memory-san" "$FW"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" -I "$UNIXNU/kits/AdrenoFirmware" -I "$UNIXNU/kits/ArmSmmu4K" \
  "$HERE/test_yudi_gmu_load.c" "$HERE/yudi_gmu_load.c" "$HERE/yudi_gmu.c" \
  "$HERE/yudi_gmu_memory.c" "$HERE/yudi_gmu_platform.c" "$HERE/yudi_hfi.c" \
  "$UNIXNU/kits/AdrenoFirmware/AdrenoFirmware.c" \
  "$UNIXNU/kits/ArmSmmu4K/ArmSmmu4K.c" \
  "$UNIXNU/kits/ArmSmmu4K/ArmSmmu4KContext.c" \
  "$UNIXNU/kits/ArmSmmu4K/ArmSmmu4KProgram.c" \
  "$UNIXNU/kits/ArmSmmu4K/ArmSmmu4KAudit.c" \
  -o "$OUT/test-yudi-gmu-load-san"
"$OUT/test-yudi-gmu-load-san" "$FW"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" "$HERE/test_yudi_smmu_audit.c" "$HERE/yudi_smmu_audit.c" \
  -o "$OUT/test-yudi-smmu-audit-san"
"$OUT/test-yudi-smmu-audit-san"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$HERE" -I "$UNIXNU/kits/ArmSmmu4K" \
  "$HERE/test_yudi_smmu_context.c" "$HERE/yudi_smmu_context.c" \
  "$HERE/yudi_smmu_audit.c" "$UNIXNU/kits/ArmSmmu4K/ArmSmmu4K.c" \
  "$UNIXNU/kits/ArmSmmu4K/ArmSmmu4KContext.c" \
  "$UNIXNU/kits/ArmSmmu4K/ArmSmmu4KProgram.c" \
  "$UNIXNU/kits/ArmSmmu4K/ArmSmmu4KStreams.c" \
  -o "$OUT/test-yudi-smmu-context-san"
"$OUT/test-yudi-smmu-context-san"
if [ "${YUDI_GPU_CROSS_COMPILE:-1}" = 1 ]; then
  mkdir -p "$OUT/arm64"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" -I "$UNIXNU/kits/AdrenoFirmware" \
    -c "$HERE/yudi_gmu.c" -o "$OUT/arm64/yudi_gmu.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gpu_profile.c" -o "$OUT/arm64/yudi_gpu_profile.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_cmd_db.c" -o "$OUT/arm64/yudi_cmd_db.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$ROOT/scripts" -I "$HERE" \
    -c "$HERE/yudi_cx_power.c" -o "$OUT/arm64/yudi_cx_power.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$ROOT/scripts" -I "$HERE" \
    -c "$HERE/yudi_cx_lease.c" -o "$OUT/arm64/yudi_cx_lease.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_icc.c" -o "$OUT/arm64/yudi_icc.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_session_id.c" -o "$OUT/arm64/yudi_session_id.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_icc_sampler.c" -o "$OUT/arm64/yudi_icc_sampler.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_rsc_evidence.c" -o "$OUT/arm64/yudi_rsc_evidence.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_voter_model.c" -o "$OUT/arm64/yudi_voter_model.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_icc_txn.c" -o "$OUT/arm64/yudi_icc_txn.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_provider_ledger.c" -o "$OUT/arm64/yudi_provider_ledger.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_icc_evidence.c" -o "$OUT/arm64/yudi_icc_evidence.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_icc_lease.c" -o "$OUT/arm64/yudi_icc_lease.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$ROOT/scripts" -I "$HERE" \
    -c "$ROOT/scripts/yudi_rsc_runtime.c" -o "$OUT/arm64/yudi_rsc_runtime.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_icc_census_probe.c" -o "$OUT/arm64/yudi_icc_census_probe.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_icc_census.c" -o "$OUT/arm64/yudi_icc_census.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_icc_commit.c" -o "$OUT/arm64/yudi_icc_commit.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" -I "$UNIXNU/kits/AdrenoFirmware" \
    -c "$HERE/yudi_icc_commit_gmu.c" -o "$OUT/arm64/yudi_icc_commit_gmu.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gpu_access.c" -o "$OUT/arm64/yudi_gpu_access.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gpu_clock.c" -o "$OUT/arm64/yudi_gpu_clock.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gpu_rcg.c" -o "$OUT/arm64/yudi_gpu_rcg.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gpu_a1.c" -o "$OUT/arm64/yudi_gpu_a1.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gx.c" -o "$OUT/arm64/yudi_gx.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_hfi.c" -o "$OUT/arm64/yudi_hfi.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gpu_measure.c" -o "$OUT/arm64/yudi_gpu_measure.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gpu_hub_ahb.c" -o "$OUT/arm64/yudi_gpu_hub_ahb.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gpu_hub_audit.c" -o "$OUT/arm64/yudi_gpu_hub_audit.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gpu_branch_probe.c" \
    -o "$OUT/arm64/yudi_gpu_branch_probe.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gpu_rcg_probe.c" -o "$OUT/arm64/yudi_gpu_rcg_probe.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gpu_ahb_variant.c" -o "$OUT/arm64/yudi_gpu_ahb_variant.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gmu_platform.c" -o "$OUT/arm64/yudi_gmu_platform.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gmu_prereq.c" -o "$OUT/arm64/yudi_gmu_prereq.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_gmu_audit.c" -o "$OUT/arm64/yudi_gmu_audit.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" -I "$UNIXNU/kits/ArmSmmu4K" -I "$UNIXNU/kits/AdrenoFirmware" \
    -c "$HERE/yudi_gmu_memory.c" -o "$OUT/arm64/yudi_gmu_memory.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" -I "$UNIXNU/kits/AdrenoFirmware" -I "$UNIXNU/kits/ArmSmmu4K" \
    -c "$HERE/yudi_gmu_load.c" -o "$OUT/arm64/yudi_gmu_load.o"
  # test_yudi_gmu_prepare.c is a hosted ASan/UBSan test with stdio and main();
  # it is not a kernel object and must not be cross-compiled freestanding.
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" -I "$UNIXNU/kits/ArmSmmu4K" \
    -c "$UNIXNU/kits/ArmSmmu4K/ArmSmmu4K.c" -o "$OUT/arm64/ArmSmmu4K.o"
  for src in ArmSmmu4KContext ArmSmmu4KProgram ArmSmmu4KAudit; do
    xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding \
      -I "$HERE" -I "$UNIXNU/kits/ArmSmmu4K" \
      -c "$UNIXNU/kits/ArmSmmu4K/$src.c" -o "$OUT/arm64/$src.o"
  done
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" \
    -c "$HERE/yudi_smmu_audit.c" -o "$OUT/arm64/yudi_smmu_audit.o"
  xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
    -Wno-incompatible-sysroot -ffreestanding \
    -I "$HERE" -I "$UNIXNU/kits/ArmSmmu4K" \
    -c "$HERE/yudi_smmu_context.c" -o "$OUT/arm64/yudi_smmu_context.o"
  for src in ArmSmmu4KStreams; do
    xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra -Werror \
      -Wno-incompatible-sysroot -ffreestanding \
      -I "$HERE" -I "$UNIXNU/kits/ArmSmmu4K" \
      -c "$UNIXNU/kits/ArmSmmu4K/$src.c" -o "$OUT/arm64/$src.o"
  done
  for src in yudi_gpu_bo yudi_fence yudi_gpu_ring yudi_a730_cp; do
    xcrun clang -target arm64-apple-ios17.0 -std=c11 -O2 -Wall -Wextra \
      -Werror -Wno-incompatible-sysroot -ffreestanding \
      -I "$HERE" -c "$HERE/$src.c" -o "$OUT/arm64/$src.o"
  done
  file "$OUT/arm64/yudi_gmu.o" "$OUT/arm64/yudi_gpu_profile.o" "$OUT/arm64/yudi_cmd_db.o" "$OUT/arm64/yudi_cx_power.o" "$OUT/arm64/yudi_gpu_access.o" "$OUT/arm64/yudi_gpu_clock.o" "$OUT/arm64/yudi_gpu_rcg.o" "$OUT/arm64/yudi_gpu_a1.o" "$OUT/arm64/yudi_gx.o" "$OUT/arm64/yudi_hfi.o" "$OUT/arm64/yudi_icc_txn.o" "$OUT/arm64/yudi_gpu_measure.o" "$OUT/arm64/yudi_gpu_hub_ahb.o" "$OUT/arm64/yudi_gpu_hub_audit.o" "$OUT/arm64/yudi_gpu_branch_probe.o" "$OUT/arm64/yudi_gpu_rcg_probe.o" "$OUT/arm64/yudi_gpu_ahb_variant.o" "$OUT/arm64/yudi_gmu_platform.o" "$OUT/arm64/yudi_gmu_prereq.o" "$OUT/arm64/yudi_gmu_audit.o" "$OUT/arm64/yudi_gmu_memory.o" "$OUT/arm64/yudi_gmu_load.o" "$OUT/arm64/ArmSmmu4K.o" "$OUT/arm64/ArmSmmu4KContext.o" "$OUT/arm64/ArmSmmu4KProgram.o" "$OUT/arm64/ArmSmmu4KAudit.o" "$OUT/arm64/ArmSmmu4KStreams.o" "$OUT/arm64/yudi_smmu_audit.o" "$OUT/arm64/yudi_smmu_context.o"
  file "$OUT/arm64/yudi_provider_ledger.o" "$OUT/arm64/yudi_voter_model.o" "$OUT/arm64/yudi_icc_evidence.o" "$OUT/arm64/yudi_icc_lease.o" "$OUT/arm64/yudi_rsc_runtime.o" "$OUT/arm64/yudi_session_id.o" "$OUT/arm64/yudi_icc_sampler.o" "$OUT/arm64/yudi_icc_census.o" "$OUT/arm64/yudi_icc_census_probe.o" "$OUT/arm64/yudi_icc_commit.o" "$OUT/arm64/yudi_icc_commit_gmu.o"
  file "$OUT/arm64/yudi_gpu_bo.o" "$OUT/arm64/yudi_fence.o" "$OUT/arm64/yudi_gpu_ring.o" "$OUT/arm64/yudi_a730_cp.o"
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_session_id.o"); do
    case "$symbol" in
      U) ;;
      *) printf 'Unexpected session id undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_icc_sampler.o"); do
    case "$symbol" in
      U|_yudi_icc_rsc_config_parse|_yudi_icc_rsc_reg_offset|___stack_chk_fail|___stack_chk_guard) ;;
      *) printf 'Unexpected ICC sampler undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_provider_ledger.o"); do
    case "$symbol" in
      U|_yudi_vm_*) ;;
      *) printf 'Unexpected provider ledger undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_icc_evidence.o"); do
    case "$symbol" in
      U|_yudi_pl_*|_yudi_session_id_parse|___stack_chk_fail|___stack_chk_guard) ;;
      *) printf 'Unexpected ICC evidence undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_icc_lease.o"); do
    case "$symbol" in
      U|___stack_chk_fail|___stack_chk_guard) ;;
      *) printf 'Unexpected ICC lease undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_rsc_runtime.o"); do
    case "$symbol" in
      U|_yudi_il_runtime_acquire|_yudi_il_runtime_bind_tcs|_yudi_il_runtime_init|_yudi_il_runtime_release|_yudi_il_runtime_tcs_available|_yudi_rsc_platform_lock_alloc|___stack_chk_fail|___stack_chk_guard) ;;
      *) printf 'Unexpected RSC runtime undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_cx_power.o"); do
    case "$symbol" in
      U|___stack_chk_fail|___stack_chk_guard) ;;
      *) printf 'Unexpected CX power undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_cx_lease.o"); do
    case "$symbol" in
      U|_yudi_rsc_runtime_initialize|_yudi_rsc_runtime_register_writer|_yudi_rsc_runtime_acquire|_yudi_rsc_runtime_bind|_yudi_rsc_runtime_release|_yudi_rsc_runtime_abandon_after_release_failure|_yudi_rsc_runtime_tcs_available|_yudi_il_parse_session|_bootsessionuuid_string|_yudi_rsc_find_active_tcs|_yudi_rsc_find_active_tcs_filtered|_yudi_rsc_send_single|___stack_chk_fail|___stack_chk_guard) ;;
      *) printf 'Unexpected CX lease undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_icc_census.o"); do
    case "$symbol" in
      U) ;;
      *) printf 'Unexpected ICC census undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_icc_census_probe.o"); do
    case "$symbol" in
      U|_yudi_icc_sampler_voter_config|_yudi_icc_rsc_config_parse) ;;
      *) printf 'Unexpected ICC census probe undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_icc_commit.o"); do
    case "$symbol" in
      U|_yudi_pl_*|_yudi_vm_*|_yudi_icc_txn_*|___stack_chk_fail|___stack_chk_guard) ;;
      *) printf 'Unexpected ICC commit undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_icc_commit_gmu.o"); do
    case "$symbol" in
      U|_yudi_icc_commit_run|___stack_chk_fail|___stack_chk_guard) ;;
      *) printf 'Unexpected ICC GMU binding undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_gmu.o"); do
    case "$symbol" in
      U|_AdrenoFirmwarePlanGmu|___stack_chk_fail|___stack_chk_guard) ;;
      *) printf 'Unexpected GMU undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_hfi.o"); do
    case "$symbol" in
      U) ;;
      *) printf 'Unexpected HFI undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_gpu_bo.o"); do
    case "$symbol" in
      U) ;;
      *) printf 'Unexpected BO undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_fence.o"); do
    case "$symbol" in
      U|_yudi_gpu_bo_cache_sync|_yudi_gpu_bo_range_valid) ;;
      *) printf 'Unexpected fence undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_gpu_ring.o"); do
    case "$symbol" in
      U|_yudi_gpu_bo_cache_sync|___stack_chk_fail|___stack_chk_guard) ;;
      *) printf 'Unexpected ring undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
  for symbol in $(xcrun llvm-nm -u "$OUT/arm64/yudi_a730_cp.o"); do
    case "$symbol" in
      U|_yudi_gpu_pm4_type7|_yudi_gpu_ring_submit_words|_yudi_gpu_ring_submit_words_unfenced|___stack_chk_fail|___stack_chk_guard) ;;
      *) printf 'Unexpected A730 CP undefined symbol: %s\n' "$symbol" >&2; exit 1 ;;
    esac
  done
fi
python3 "$ROOT/scripts/test-yudi-gpu-clock.py"
python3 "$ROOT/scripts/test-analyze-yudi-rsc-history.py"
python3 "$ROOT/scripts/test-yudi-gpu-icc-topology.py"
python3 "$ROOT/scripts/test-yudi-vm-diff.py"
python3 "$ROOT/scripts/test-yudi-icc-client-audit.py"
python3 "$ROOT/scripts/test-yudi-icc-sampler-log.py"
python3 "$ROOT/scripts/test-yudi-icc-census-log.py"
python3 "$ROOT/scripts/test-yudi-icc-census-decode.py"
python3 "$ROOT/scripts/test-yudi-icc-writer-trace.py"
python3 "$ROOT/scripts/test-yudi-icc-writer-fusion.py"
python3 "$ROOT/scripts/test-yudi-icc-census-e2e.py"
