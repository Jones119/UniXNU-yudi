#!/usr/bin/env python3
"""Build the gated post-CX yudi GPU clock snapshot/minimal-gate archive."""
from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

from yudi_kernel_archive import (ROOT, active_config, archive_object_members,
                                 archive_objects, build_sources, set_linked,
                                 sha256)

OUT = ROOT / 'build/yudi-gpu-clock-probe'
FIRMWARE_OUT = ROOT / 'build/yudi-gpu-firmware'
FLAG = '-Wl,-force_load,{tree}/build/yudi-gpu-clock-probe/libYudiGpuClockProbe.a'
# Unreferenced link-verification objects are dead-stripped unless retained.
# These anchors never call the ICC code and do not install an XNU transport.
ICC_ANCHOR_SYMBOLS = (
    '_yudi_icc_commit_run',
    '_yudi_icc_commit_ddr',
    '_yudi_pl_observe_commit',
    '_yudi_vm_batch',
)
# Stage 9 is offline-only. Its production archive exports exactly these
# contract entry points and nothing else under the stage9 prefixes.
STAGE9_PUBLIC_SYMBOLS = frozenset((
    '_yudi_stage9_gate_init',
    '_yudi_stage9_gate_authorize',
    '_yudi_stage9_gate_domain',
    '_yudi_stage9_gate_armed',
    '_yudi_stage9_gate_revoke',
    '_yudi_iogpu_expected_abi',
    '_yudi_iogpu_provider_abi_check',
    '_yudi_iogpu_user_client_abi_check',
    '_yudi_iogpu_mapping_check',
    '_yudi_iogpu_queue_check',
    '_yudi_iogpu_device_open',
    '_yudi_iogpu_user_client_open',
    '_yudi_iogpu_queue_register',
    '_yudi_iogpu_submit',
    '_yudi_iogpu_submit_complete',
    '_yudi_iogpu_submit_abort',
    '_yudi_iogpu_submit_reset',
    '_yudi_iogpu_user_client_close',
    '_yudi_iogpu_device_close',
    '_yudi_iogpu_device_ready',
    '_yudi_iogpu_submit_state',
    '_yudi_turnip_profile_defaults',
    '_yudi_turnip_version_check',
    '_yudi_turnip_handshake',
    '_yudi_turnip_state',
    '_yudi_gop_mode_check',
    '_yudi_gop_frame_check',
    '_yudi_gop_present_open',
    '_yudi_gop_present_enable',
    '_yudi_gop_present_disable',
    '_yudi_gop_present_submit',
    '_yudi_gop_present_complete',
    '_yudi_gop_present_abort',
    '_yudi_gop_present_close',
    '_yudi_gop_present_ready',
    '_yudi_gop_present_write_count',
))
# The CX read-only snapshot exports exactly these entry points under its
# prefix. The behavioural test proves a zero write count; this set keeps a
# write-shaped helper (or a second entry) from being added silently.
CX_READ_PUBLIC_SYMBOLS = frozenset((
    '_yudi_gmu31_cx_read_wanted',
    '_yudi_gmu31_cx_read_count',
    '_yudi_gmu31_cx_read_offset',
    '_yudi_gmu31_cx_read_name',
    '_yudi_gmu31_cx_read_window_matches_board',
    '_yudi_gmu31_cx_read_once',
    '_yudi_gmu31_cx_read_format',
    '_yudi_gmu31_cx_read_boot',
))
# The CX enable candidate (boot-arg value 2) exports exactly these entry points
# under its own prefix; the read-only set above must not absorb them, so a new
# write-shaped helper cannot enter the archive silently.
CX_ENABLE_PUBLIC_SYMBOLS = frozenset((
    '_yudi_gmu31_cx_enable_mode',
    '_yudi_gmu31_cx_enable_write_value',
    '_yudi_gmu31_cx_enable_once',
    '_yudi_gmu31_cx_enable_format',
    '_yudi_gmu31_cx_enable_boot',
))
# The CLOCK readiness producer is read-only: these eleven exports (ten core
# entries plus the glue entry) are the whole surface, so a write/measure helper
# cannot enter the archive under its prefix.
CLOCK_READY_PUBLIC_SYMBOLS = frozenset((
    '_yudi_gmu31_clock_ready_count',
    '_yudi_gmu31_clock_ready_name',
    '_yudi_gmu31_clock_ready_register',
    '_yudi_gmu31_clock_ready_window_matches_board',
    '_yudi_gmu31_clock_ready_wanted',
    '_yudi_gmu31_clock_ready_probe_once',
    '_yudi_gmu31_clock_ready_probe_once_gcc',
    '_yudi_gmu31_clock_ready_should_report',
    '_yudi_gmu31_clock_ready_format',
    '_yudi_gmu31_clock_ready_format_phase',
    '_yudi_gmu31_clock_ready_boot',
    '_yudi_gmu31_clock_ready_report_result',
))
# The CLOCK read-only observation extension has no report or write entry at
# all: these eight entries (seven core plus the glue) are the whole surface.
CLK_READ_EXT_PUBLIC_SYMBOLS = frozenset((
    '_yudi_gmu31_clk_read_ext_count',
    '_yudi_gmu31_clk_read_ext_name',
    '_yudi_gmu31_clk_read_ext_register',
    '_yudi_gmu31_clk_read_ext_window_matches_board',
    '_yudi_gmu31_clk_read_ext_wanted',
    '_yudi_gmu31_clk_read_ext_probe_once',
    '_yudi_gmu31_clk_read_ext_format',
    '_yudi_gmu31_clk_read_ext_boot',
))
# The stage31 clock write candidate: fourteen core entries plus the one glue
# entry. It owns no other export, so no ready/report/prepare helper can enter the
# archive under this prefix. Its stores go through the caller's write32 callback.
CLOCK_WRITE_PUBLIC_SYMBOLS = frozenset((
    '_yudi_gmu31_clock_write_already_on',
    '_yudi_gmu31_clock_write_branch_name',
    '_yudi_gmu31_clock_write_branch_offset',
    '_yudi_gmu31_clock_write_branch_value',
    '_yudi_gmu31_clock_write_cfg_value',
    '_yudi_gmu31_clock_write_format',
    '_yudi_gmu31_clock_write_gate_name',
    '_yudi_gmu31_clock_write_gcc_branch_value',
    '_yudi_gmu31_clock_write_gcc_matches_board',
    '_yudi_gmu31_clock_write_mode',
    '_yudi_gmu31_clock_write_once',
    '_yudi_gmu31_clock_write_step_name',
    '_yudi_gmu31_clock_write_stop_name',
    '_yudi_gmu31_clock_write_window_matches_board',
    '_yudi_gmu31_clock_write_boot',
))


def find_unixnu() -> Path:
    """Locate the UniXNU checkout in both the device repo and the staged tree."""
    override = os.environ.get('YUDI_UNIXNU')
    if override:
        return Path(override)
    for base in [ROOT, *ROOT.parents]:
        for candidate in (base / 'UniXNU-Yudi' / 'UniXNU', base / 'UniXNU'):
            if (candidate / 'kits/ArmSmmu4K/ArmSmmu4K.h').is_file():
                return candidate
    raise SystemExit('cannot locate a UniXNU checkout with kits/ArmSmmu4K')


UNIXNU = find_unixnu()


def build_firmware_object() -> Path:
    """Regenerate and compile the hash-pinned GMU/SQE archive object."""
    manifest = UNIXNU.parent / 'UniXNU-yudi' / 'proprietary-files.txt'
    if not manifest.is_file():
        manifest = ROOT / 'proprietary-files.txt'
    FIRMWARE_OUT.mkdir(parents=True, exist_ok=True)
    result = subprocess.run(
        [sys.executable, str(ROOT / 'scripts/build-yudi-gpu-firmware.py'),
         '--manifest', str(manifest), '--output', str(FIRMWARE_OUT)],
        check=True, capture_output=True, text=True)
    if result.stdout:
        print(result.stdout, end='')
    if result.stderr:
        print(result.stderr, end='', file=sys.stderr)
    assembly = FIRMWARE_OUT / 'yudi-gpu-firmware.S'
    output = OUT / 'yudi-gpu-firmware.o'
    subprocess.run(['xcrun', 'clang', '-target', 'arm64-apple-ios17.0', '-c',
                    str(assembly), '-o', str(output)], check=True)
    return output


def build_zap_firmware_object() -> Path:
    """Emit build-time a730_zap.{mdt,b01} object without committing firmware."""
    fw_dir = UNIXNU.parent / 'UniXNU-yudi' / '.cache/firmware/stock-firmware/vendor/firmware'
    if not fw_dir.is_dir():
        fw_dir = ROOT / '.cache/firmware/stock-firmware/vendor/firmware'
    FIRMWARE_OUT.mkdir(parents=True, exist_ok=True)
    lines = [
        '// Generated at build time by build-yudi-gpu-clock-probe.py. Do not commit.',
        '.section __TEXT,__const',
        '.p2align 4',
    ]
    for filename, sym, size_sym in (
        ('a730_zap.mdt', 'native_adreno_zap_mdt_image', 'native_adreno_zap_mdt_image_size'),
        ('a730_zap.b01', 'native_adreno_zap_b01_image', 'native_adreno_zap_b01_image_size'),
    ):
        path = fw_dir / filename
        data = path.read_bytes() if path.is_file() else b''
        lines.extend([
            '.p2align 3',
            f'.globl _{sym}',
            f'_{sym}:',
        ])
        for off in range(0, len(data), 16):
            chunk = data[off:off + 16]
            lines.append('    .byte ' + ','.join(f'0x{b:02x}' for b in chunk))
        if not data:
            lines.append('    .byte 0x00')
        lines.extend([
            '.p2align 3',
            f'.globl _{size_sym}',
            f'_{size_sym}:',
            f'    .quad {len(data)}',
        ])
    assembly = FIRMWARE_OUT / 'yudi-zap-firmware.S'
    assembly.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    output = OUT / 'yudi-zap-firmware.o'
    subprocess.run(['xcrun', 'clang', '-target', 'arm64-apple-ios17.0', '-c',
                    str(assembly), '-o', str(output)], check=True)
    return output




def main() -> int:
    global OUT, FIRMWARE_OUT
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path,
                        default=Path('/home/gaojie/work/out/yudi/ipados-17.7.11-21H461/yudi/tree'))
    parser.add_argument('--out', type=Path, default=OUT,
                        help='archive/object/report directory (default: build/yudi-gpu-clock-probe)')
    parser.add_argument('--firmware-out', type=Path,
                        default=ROOT / 'build/yudi-gpu-firmware',
                        help='firmware assembler/manifest directory')
    parser.add_argument('--enable-link', action='store_true')
    parser.add_argument('--disable-link', action='store_true')
    parser.add_argument('--enable-icc-link-anchors', action='store_true',
                        help='retain unreferenced ICC objects for link verification only')
    parser.add_argument('--disable-icc-link-anchors', action='store_true')
    parser.add_argument('--config', type=Path, default=active_config())
    args = parser.parse_args()
    OUT = args.out
    FIRMWARE_OUT = args.firmware_out
    if args.enable_link and args.disable_link:
        raise SystemExit('--enable-link and --disable-link are exclusive')
    if args.enable_icc_link_anchors and args.disable_icc_link_anchors:
        raise SystemExit('--enable-icc-link-anchors and --disable-icc-link-anchors are exclusive')
    if args.enable_link or args.disable_link:
        print(f'{set_linked(args.config, FLAG, args.enable_link, ".gpu-clock.tmp")}: {args.config}')
        return 0
    if args.enable_icc_link_anchors or args.disable_icc_link_anchors:
        flag = ' '.join(f'-Wl,-u,{symbol}' for symbol in ICC_ANCHOR_SYMBOLS)
        enabled = args.enable_icc_link_anchors
        print(f'{set_linked(args.config, flag, enabled, ".gpu-icc-anchor.tmp")}: {args.config}')
        if enabled:
            print('link-verification anchors only; no runtime ICC transport or probe entry was added')
        return 0

    sources = [ROOT / 'scripts/YudiGpuClockProbe.cpp',
               ROOT / 'scripts/yudi-gpu/yudi_smmu_memory_io.cpp',
               ROOT / 'scripts/yudi-gpu/yudi_icc.c',
               ROOT / 'scripts/yudi-gpu/yudi_session_id.c',
               ROOT / 'scripts/yudi-gpu/yudi_icc_sampler.c',
               ROOT / 'scripts/yudi-gpu/yudi_icc_sampler_xnu.cpp',
               ROOT / 'scripts/yudi-gpu/yudi_icc_census_probe.c',
               ROOT / 'scripts/yudi-gpu/yudi_icc_census_xnu.cpp',
               ROOT / 'scripts/yudi-gpu/yudi_icc_census_jsonl.c',
               ROOT / 'scripts/yudi-gpu/yudi_icc_census_core.c',
               ROOT / 'scripts/yudi-gpu/yudi_rpmh_platform.c',
               ROOT / 'scripts/yudi-gpu/yudi_stage40_platform.c',
               ROOT / 'scripts/yudi-gpu/yudi_stage40_mmio.c',
               ROOT / 'scripts/yudi-gpu/yudi_stage40_board_archive.c',
               ROOT / 'scripts/yudi-gpu/yudi_stage40_census_adapter.c',
               ROOT / 'scripts/yudi-gpu/yudi_stage40_platform_xnu.cpp',
               # Phase B/C host-tested contracts compiled and linked into the
               # archive with production fail-closed defaults; no boot-arg or
               # XNU wiring invokes them yet.
               ROOT / 'scripts/yudi-gpu/yudi_icc_release_source.c',
               ROOT / 'scripts/yudi-gpu/yudi_icc_release_provider.c',
               ROOT / 'scripts/yudi-gpu/yudi_icc_release_xnu.cpp',
               ROOT / 'scripts/yudi-gpu/yudi_icc_cmd_plan.c',
               ROOT / 'scripts/yudi-gpu/yudi_rpmh_xnu.cpp',
               ROOT / 'scripts/yudi-gpu/yudi_gmu_evidence_source.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu_log31.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_xnu.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_gate.c',
               ROOT / 'scripts/yudi-gpu/yudi_hfi_contract.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_platform.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_ready.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_stage5.c',
               # The ADT platform glue emits one diagnostic record per boot and
               # force_load pulls every object in, so its module must be linked
               # here too even though it is not a "contract" symbol.
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_diag.c',
               # Read-only CX snapshot: default-off boot argument, one attempt
               # per boot, no write callback. Its glue is linked here because
               # the archive is force-loaded as a whole.
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_cx_read.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_cx_read_xnu.cpp',
               # CX enable candidate: same boot argument with the value 2, one
               # attempt per boot, one store at GDSCR. Linked here because the
               # archive is force-loaded as a whole.
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_cx_enable.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_cx_enable_xnu.cpp',
               # CLOCK owner readiness producer: read-only, no boot argument,
               # reports 1<<2 only when all six conditions are proven. Linked
               # here because the archive is force-loaded as a whole.
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_clock_ready.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_clock_ready_xnu.cpp',
               # CLOCK read-only observation extension: same inherited boot
               # argument, three-sample observation of GX GDSCR, CX HW_CTRL and
               # the GCC GPLL0 branch word; no write and no report path. Linked
               # here because the archive is force-loaded as a whole.
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_clk_read_ext.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_clk_read_ext_xnu.cpp',
               # Stage31 clock write candidate: S1-S5 request order, G1-G8
               # zero-write gates, own default-off boot argument, one attempt per
               # boot, no ready/prepare effect. Linked here because the archive
               # is force-loaded as a whole.
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_clock_write.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_clock_write_xnu.cpp',
               # Fail-closed single-bit owner readiness producers/reporters for
               # POWER, RPMH, ICC_RELEASE, SMMU and GMU_PREPARE. Each glue is
               # registered in check-stage31-no-forgery.py OWNER_REPORTERS and
               # may report only its own single bit when all facts pass.
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_power_ready.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_power_ready_xnu.cpp',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_rpmh_ready.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_rpmh_ready_xnu.cpp',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_icc_ready.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_icc_ready_xnu.cpp',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_smmu_ready.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_smmu_ready_xnu.cpp',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_prepare_ready.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_prepare_ready_xnu.cpp',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_hfi_prep.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_board_archive.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu31_platform_xnu.cpp',
               ROOT / 'scripts/yudi-gpu/yudi_rpmh_transport.c',
               ROOT / 'scripts/yudi-gpu/yudi_rpmh_adapter.c',
               ROOT / 'scripts/yudi-gpu/yudi_icc_commit.c',
               ROOT / 'scripts/yudi-gpu/yudi_icc_commit_gmu.c',
               ROOT / 'scripts/yudi-gpu/yudi_icc_commit_rpmh.c',
               ROOT / 'scripts/yudi-gpu/yudi_icc_txn.c',
               ROOT / 'scripts/yudi-gpu/yudi_provider_ledger.c',
               ROOT / 'scripts/yudi-gpu/yudi_voter_model.c',
               ROOT / 'scripts/yudi-gpu/yudi_icc_evidence.c',
               ROOT / 'scripts/yudi-gpu/yudi_icc_census.c',
               ROOT / 'scripts/yudi-gpu/yudi_rsc_evidence.c',
               ROOT / 'scripts/yudi-gpu/yudi_cmd_db.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_profile.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_access.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_clock.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_rcg.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_measure.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_hub_ahb.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_hub_audit.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_branch_probe.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_rcg_probe.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_ahb_variant.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu_platform.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu_prereq.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu_audit.c',
               ROOT / 'scripts/yudi-gpu/yudi_hfi.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu_load.c',
               ROOT / 'scripts/yudi-gpu/yudi_gmu_memory.c',
               ROOT / 'scripts/yudi-gpu/yudi_smmu_audit.c',
               ROOT / 'scripts/yudi-gpu/yudi_smmu_context.c',
               # Phase S2 host-tested contracts (memory/CP/ZAP/fence/gx);
               # linked with fail-closed defaults, no XNU wiring yet.
               ROOT / 'scripts/yudi-gpu/yudi_gpu_bo.c',
               ROOT / 'scripts/yudi-gpu/yudi_fence.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_ring.c',
               ROOT / 'scripts/yudi-gpu/yudi_a730_cp.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_adapter.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_bringup.c',
               ROOT / 'scripts/yudi-gpu/yudi_gx.c',
               ROOT / 'scripts/yudi-gpu/yudi_zap.c',
               # Stage 8 offline SMMU/CP/ZAP skeleton: default-off write
               # authorization, no production call site or XNU wiring.
               ROOT / 'scripts/yudi-gpu/yudi_stage8_authority.c',
               ROOT / 'scripts/yudi-gpu/yudi_smmu_streams.c',
               ROOT / 'scripts/yudi-gpu/yudi_cp_microcode.c',
               # Stage 9 offline Metal/presentation contracts: default-off
               # authorization, no production call site, no IOKit/Metal/
               # Vulkan/scanout write path.
               ROOT / 'scripts/yudi-gpu/yudi_stage9_authority.c',
               ROOT / 'scripts/yudi-gpu/yudi_iogpu_abi.c',
               ROOT / 'scripts/yudi-gpu/yudi_turnip_abi.c',
               ROOT / 'scripts/yudi-gpu/yudi_gop_present.c',
               UNIXNU / 'kits/ArmSmmu4K/ArmSmmu4K.c',
               UNIXNU / 'kits/ArmSmmu4K/ArmSmmu4KContext.c',
               UNIXNU / 'kits/ArmSmmu4K/ArmSmmu4KProgram.c',
               UNIXNU / 'kits/ArmSmmu4K/ArmSmmu4KStreams.c',
               UNIXNU / 'kits/ArmSmmu4K/ArmSmmu4KAudit.c',
               UNIXNU / 'kits/AdrenoFirmware/AdrenoFirmware.c',
               ROOT / 'scripts/yudi-gpu/yudi_gpu_a1.c']
    includes = [ROOT / 'scripts', ROOT / 'scripts/yudi-gpu',
                UNIXNU / 'kits/ArmSmmu4K', UNIXNU / 'kits/AdrenoFirmware']
    source_defines = {
        ROOT / 'scripts/yudi-gpu/yudi_icc_release_source.c':
            ['-DYUDI_IRS_TRUSTED_PLATFORM'],
        ROOT / 'scripts/yudi-gpu/yudi_icc_release_xnu.cpp':
            ['-DYUDI_IRS_TRUSTED_PLATFORM'],
    }
    objects = build_sources(args.tree, OUT, sources, includes, source_defines)
    objects.append(build_firmware_object())
    objects.append(build_zap_firmware_object())
    archive = OUT / 'libYudiGpuClockProbe.a'
    archive_objects(archive, objects)
    members = archive_object_members(archive)
    for name in ('yudi_cx_power.o', 'yudi_cx_lease.o',
                 'yudi_icc_lease.o', 'yudi_rsc_runtime.o',
                 'yudi_rsc_runtime_xnu.o', 'test_yudi_rsc_shared.o',
                 'test-yudi-clock-vote.o'):
        if name in members:
            raise SystemExit(f'clock build: archive must not repack {name}')
    # Phase B/C contracts are linked with production fail-closed defaults:
    # require their public production symbols and reject any host test seam.
    archive_nm = subprocess.run(['xcrun', 'llvm-nm', '-A', str(archive)],
                                capture_output=True, text=True)
    if archive_nm.returncode != 0 or not archive_nm.stdout.strip():
        raise SystemExit('clock build: empty/failed archive nm report')
    for forbidden in ('yudi_irs_test_', 'yudi_gmu31_test_',
                      'yudi_gmu31_cx_read_test_', 'yudi_cx_read_test_',
                      'yudi_gmu31_cx_enable_test_', 'yudi_cx_enable_test_',
                      'yudi_rpmh_adapter_test_', 'yudi_iccr_test_',
                      'yudi_gmu31_archive_test_',
                      'yudi_stage40_board_test_'):
        if forbidden in archive_nm.stdout:
            raise SystemExit(
                f'clock build: test seam symbol in production archive: {forbidden}')
    for required in ('_yudi_irs_begin', '_yudi_irs_execute',
                     '_yudi_irs_attach_snapshot_source',
                     '_yudi_icc_release_xnu_provider_attach',
                     '_yudi_icc_release_xnu_next_read_sequence',
                     '_yudi_icc_release_xnu_platform_read',
                     '_yudi_iccp_build_from_model',
                     '_yudi_rpmh_xnu_bind', '_yudi_rpmh_xnu_adapter_ops',
                     '_yudi_rpmh_xnu_platform', '_yudi_rpmh_xnu_execute',
                     '_yudi_iccr_init', '_yudi_iccr_authorize',
                     '_yudi_iccr_transport', '_yudi_iccr_send',
                     '_yudi_iccr_ddr_enabled',
                     '_yudi_irs_owner_epoch_produce',
                     '_yudi_ges_collector_init', '_yudi_gmu31_ticket_prepare',
                     '_yudi_gmu31_start_checked', '_yudi_gmu31_xnu_stage31',
                     '_yudi_gmu31_xnu_stage32',
                     '_yudi_gmu31_xnu_platform_backend',
                     '_yudi_gmu31_xnu_platform_status',
                     '_yudi_gmu31_xnu_platform_stage5_status',
                     '_yudi_gmu31_xnu_platform_diag',
                     '_yudi_gmu31_platform_evaluate',
                     '_yudi_gmu31_platform_error_name',
                     '_yudi_gmu31_stage5_evaluate',
                     '_yudi_gmu31_stage5_error_name',
                     '_yudi_gmu31_stage5_required_ready',
                     '_yudi_gmu31_diag_build',
                     '_yudi_gmu31_diag_format',
                     '_yudi_gmu31_diag_emit_once',
                     '_yudi_gmu31_cx_read_once',
                     '_yudi_gmu31_cx_read_format',
                     '_yudi_gmu31_cx_read_boot',
                     '_yudi_gmu31_cx_enable_once',
                     '_yudi_gmu31_cx_enable_format',
                     '_yudi_gmu31_cx_enable_boot',
                     '_yudi_gmu31_clock_ready_boot',
    '_yudi_gmu31_clock_ready_report_result',
                     '_yudi_gmu31_clk_read_ext_boot',
                     '_yudi_gmu31_clock_write_boot',
                     '_yudi_gmu31_power_ready_eval',
                     '_yudi_gmu31_power_ready_submit',
                     '_yudi_gmu31_rpmh_ready_eval',
                     '_yudi_gmu31_rpmh_ready_submit',
                     '_yudi_gmu31_icc_ready_eval',
                     '_yudi_gmu31_icc_ready_submit',
                     '_yudi_gmu31_smmu_ready_eval',
                     '_yudi_gmu31_smmu_ready_submit',
                     '_yudi_gmu31_prepare_ready_eval',
                     '_yudi_gmu31_prepare_ready_submit',
                     '_yudi_gmu31_ready_report',
                     '_yudi_gmu31_ready_mask',
                     '_yudi_gmu31_ready_required',
                     '_yudi_gmu31_hfi_prep',
                     '_yudi_gmu31_hfi_prep_error_name',
                     '_yudi_hfi_contract_init',
                     '_yudi_rpmh_transport_execute',
                     '_yudi_rpmh_adapter_derive_tcs',
                     '_yudi_gpu_bo_alloc', '_yudi_fence_init',
                     '_yudi_gpu_pm4_type7', '_yudi_a730_cp_init',
                     '_yudi_gpu_adapter_init', '_yudi_gpu_bringup_init',
                     '_yudi_gx_enable', '_yudi_zap_parse_elf',
                     '_yudi_zap_execute', '_yudi_zap_fw_load',
                     '_yudi_stage8_gate_authorize',
                     '_yudi_smmu_domain_init', '_yudi_smmu_stream_plan',
                     '_yudi_cp_microcode_init', '_yudi_cp_fence_confirm',
                     '_yudi_stage9_gate_authorize',
                     '_yudi_iogpu_device_open',
                     '_yudi_turnip_version_check',
                     '_yudi_gop_present_open'):
        if f' {required}' not in archive_nm.stdout:
            raise SystemExit(
                f'clock build: missing production contract symbol: {required}')
    stage9_exported = set(re.findall(
        r'_yudi_(?:stage9|iogpu|turnip|gop)[A-Za-z0-9_]*',
        archive_nm.stdout))
    if stage9_exported != set(STAGE9_PUBLIC_SYMBOLS):
        missing = sorted(set(STAGE9_PUBLIC_SYMBOLS) - stage9_exported)
        unexpected = sorted(stage9_exported - set(STAGE9_PUBLIC_SYMBOLS))
        raise SystemExit(
            'clock build: stage9 export mismatch: missing=%s unexpected=%s'
            % (missing, unexpected))
    cx_read_exported = set(re.findall(
        r'_yudi_gmu31_cx_read[A-Za-z0-9_]*',
        archive_nm.stdout))
    if cx_read_exported != set(CX_READ_PUBLIC_SYMBOLS):
        missing = sorted(set(CX_READ_PUBLIC_SYMBOLS) - cx_read_exported)
        unexpected = sorted(cx_read_exported - set(CX_READ_PUBLIC_SYMBOLS))
        raise SystemExit(
            'clock build: cx-read export mismatch: missing=%s unexpected=%s'
            % (missing, unexpected))
    cx_enable_exported = set(re.findall(
        r'_yudi_gmu31_cx_enable[A-Za-z0-9_]*',
        archive_nm.stdout))
    if cx_enable_exported != set(CX_ENABLE_PUBLIC_SYMBOLS):
        missing = sorted(set(CX_ENABLE_PUBLIC_SYMBOLS) - cx_enable_exported)
        unexpected = sorted(cx_enable_exported - set(CX_ENABLE_PUBLIC_SYMBOLS))
        raise SystemExit(
            'clock build: cx-enable export mismatch: missing=%s unexpected=%s'
            % (missing, unexpected))
    clock_ready_exported = set(re.findall(
        r'_yudi_gmu31_clock_ready[A-Za-z0-9_]*',
        archive_nm.stdout))
    if clock_ready_exported != set(CLOCK_READY_PUBLIC_SYMBOLS):
        missing = sorted(set(CLOCK_READY_PUBLIC_SYMBOLS) -
                         clock_ready_exported)
        unexpected = sorted(clock_ready_exported -
                            set(CLOCK_READY_PUBLIC_SYMBOLS))
        raise SystemExit(
            'clock build: clock-ready export mismatch: missing=%s unexpected=%s'
            % (missing, unexpected))
    clk_read_ext_exported = set(re.findall(
        r'_yudi_gmu31_clk_read_ext[A-Za-z0-9_]*',
        archive_nm.stdout))
    if clk_read_ext_exported != set(CLK_READ_EXT_PUBLIC_SYMBOLS):
        missing = sorted(set(CLK_READ_EXT_PUBLIC_SYMBOLS) -
                         clk_read_ext_exported)
        unexpected = sorted(clk_read_ext_exported -
                            set(CLK_READ_EXT_PUBLIC_SYMBOLS))
        raise SystemExit(
            'clock build: clk-read-ext export mismatch: missing=%s '
            'unexpected=%s' % (missing, unexpected))
    clock_write_exported = set(re.findall(
        r'_yudi_gmu31_clock_write[A-Za-z0-9_]*',
        archive_nm.stdout))
    if clock_write_exported != set(CLOCK_WRITE_PUBLIC_SYMBOLS):
        missing = sorted(set(CLOCK_WRITE_PUBLIC_SYMBOLS) -
                         clock_write_exported)
        unexpected = sorted(clock_write_exported -
                            set(CLOCK_WRITE_PUBLIC_SYMBOLS))
        raise SystemExit(
            'clock build: clock-write export mismatch: missing=%s '
            'unexpected=%s' % (missing, unexpected))
    # The clock entry must call the shared external CX vote helper.  Its full
    # undefined report is checked by the strict archive-wide gate below.
    entry_object = OUT / 'YudiGpuClockProbe.o'
    entry_nm = subprocess.run(['xcrun', 'llvm-nm', '-u', str(entry_object)],
                              capture_output=True, text=True)
    if entry_nm.returncode != 0 or not entry_nm.stdout.strip():
        raise SystemExit('clock build: empty/failed probe entry nm report')
    entry_undefined = set()
    for raw in entry_nm.stdout.splitlines():
        line = raw.strip()
        if not line:
            continue
        fields = line.split()
        if len(fields) == 1:
            symbol = fields[0]
        elif len(fields) == 2 and fields[0] == 'U':
            symbol = fields[1]
        else:
            raise SystemExit(f'clock build: invalid probe nm row {raw!r}')
        if not re.fullmatch(r'[A-Za-z_$][A-Za-z0-9_$.]*', symbol):
            raise SystemExit(f'clock build: invalid probe symbol {raw!r}')
        if any(part in symbol for part in
               ('pthread', 'test_yudi', 'test-iokit', '__wrap_', '__real_',
                'yudi_keyboard_host', 'yudi_power_host')):
            raise SystemExit(f'clock build: host/test symbol in probe: {symbol}')
        entry_undefined.add(symbol)
    if '_yudi_cx_vote_with_lease' not in entry_undefined:
        raise SystemExit('clock build: missing external _yudi_cx_vote_with_lease reference')
    report = {
        'source_sha256': {str(p.relative_to(ROOT)) if p.is_relative_to(ROOT) else str(p): sha256(p)
                          for p in sources},
        'header_sha256': {
            'yudi_cx_power.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_cx_power.h'),
            'yudi_icc.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc.h'),
            'yudi_session_id.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_session_id.h'),
            'yudi_icc_sampler.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_sampler.h'),
            'yudi_icc_sampler_xnu.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_sampler_xnu.h'),
            'yudi_icc_census_probe.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_census_probe.h'),
            'yudi_icc_census_xnu.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_census_xnu.h'),
            'yudi_icc_census_jsonl.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_census_jsonl.h'),
            'yudi_icc_census_core.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_census_core.h'),
            'yudi_rpmh_platform.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_rpmh_platform.h'),
            'yudi_stage40_platform.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_stage40_platform.h'),
            'yudi_stage40_mmio.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_stage40_mmio.h'),
            'yudi_stage40_board_archive.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_stage40_board_archive.h'),
            'yudi_stage40_census_adapter.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_stage40_census_adapter.h'),
            'yudi_icc_release_source.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_release_source.h'),
            'yudi_icc_release_provider.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_release_provider.h'),
            'yudi_icc_cmd_plan.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_cmd_plan.h'),
            'yudi_gmu_evidence_source.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu_evidence_source.h'),
            'yudi_gmu_log31.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu_log31.h'),
            'yudi_gmu31_xnu.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu31_xnu.h'),
            'yudi_gmu31_gate.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu31_gate.h'),
            'yudi_hfi_contract.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_hfi_contract.h'),
            'yudi_gmu31_platform.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu31_platform.h'),
            'yudi_gmu31_ready.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu31_ready.h'),
            'yudi_gmu31_stage5.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu31_stage5.h'),
            'yudi_gmu31_diag.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu31_diag.h'),
            'yudi_gmu31_cx_read.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu31_cx_read.h'),
            'yudi_gmu31_cx_enable.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu31_cx_enable.h'),
            'yudi_gmu31_clock_ready.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu31_clock_ready.h'),
            'yudi_gmu31_clk_read_ext.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu31_clk_read_ext.h'),
            'yudi_gmu31_clock_write.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu31_clock_write.h'),
            'yudi_gmu31_hfi_prep.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu31_hfi_prep.h'),
            'yudi_gmu31_board_archive.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu31_board_archive.h'),
            'yudi_rpmh_transport.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_rpmh_transport.h'),
            'yudi_rpmh_adapter.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_rpmh_adapter.h'),
            'yudi_icc_commit.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_commit.h'),
            'yudi_icc_commit_gmu.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_commit_gmu.h'),
            'yudi_icc_commit_rpmh.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_commit_rpmh.h'),
            'yudi_rpmh_xnu.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_rpmh_xnu.h'),
            'yudi_icc_txn.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_txn.h'),
            'yudi_provider_ledger.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_provider_ledger.h'),
            'yudi_voter_model.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_voter_model.h'),
            'yudi_icc_evidence.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_evidence.h'),
            'yudi_icc_census.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_icc_census.h'),
            'yudi_cmd_db.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_cmd_db.h'),
            'yudi_gpu_profile.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_profile.h'),
            'yudi_gpu_access.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_access.h'),
            'yudi_gpu_clock.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_clock.h'),
            'yudi_gpu_rcg.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_rcg.h'),
            'yudi_gpu_a1.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_a1.h'),
            'yudi_gpu_measure.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_measure.h'),
            'yudi_gpu_hub_ahb.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_hub_ahb.h'),
            'yudi_gpu_hub_audit.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_hub_audit.h'),
            'yudi_gpu_branch_probe.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_branch_probe.h'),
            'yudi_gpu_rcg_probe.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_rcg_probe.h'),
            'yudi_gpu_ahb_variant.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_ahb_variant.h'),
            'yudi_gmu.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu.h'),
            'yudi_gmu_load.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu_load.h'),
            'yudi_gmu_platform.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu_platform.h'),
            'yudi_gmu_prereq.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu_prereq.h'),
            'yudi_gmu_audit.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu_audit.h'),
            'yudi_hfi.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_hfi.h'),
            'yudi_gmu_memory.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gmu_memory.h'),
            'yudi_smmu_audit.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_smmu_audit.h'),
            'yudi_smmu_context.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_smmu_context.h'),
            'yudi_smmu_memory_io.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_smmu_memory_io.h'),
            'yudi_gpu_bo.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_bo.h'),
            'yudi_fence.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_fence.h'),
            'yudi_gpu_ring.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_ring.h'),
            'yudi_a730_cp.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_a730_cp.h'),
            'yudi_gpu_adapter.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_adapter.h'),
            'yudi_gpu_bringup.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gpu_bringup.h'),
            'yudi_gx.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gx.h'),
            'yudi_zap.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_zap.h'),
            'yudi_stage8_authority.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_stage8_authority.h'),
            'yudi_smmu_streams.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_smmu_streams.h'),
            'yudi_cp_microcode.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_cp_microcode.h'),
            'yudi_stage9_authority.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_stage9_authority.h'),
            'yudi_iogpu_abi.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_iogpu_abi.h'),
            'yudi_turnip_abi.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_turnip_abi.h'),
            'yudi_gop_present.h': sha256(ROOT / 'scripts/yudi-gpu/yudi_gop_present.h'),
            'ArmSmmu4K.h': sha256(UNIXNU / 'kits/ArmSmmu4K/ArmSmmu4K.h'),
        },
        'object_sha256': {p.name: sha256(p) for p in objects},
        'archive_sha256': sha256(archive),
        'clock_entry_undefined_symbols': sorted(entry_undefined),
        'cx_vote_external_reference': '_yudi_cx_vote_with_lease',
        'cx_runtime_archive': 'build/yudi-cx-runtime/libYudiCxRuntime.a',
        'firmware_inputs_sha256': sha256(FIRMWARE_OUT / 'firmware-inputs.json'),
        'boot_arg': 'yudi-gpuclk=1..26,28,29,30,40; 27 is offline-only; 30 is apps-only unless yudi-icc-display=1; 40=apps-only read-only yudi-icc-census-v1', 'default_boot_argument': False,
        'stage40_board_boot_arg': 'yudi-stage40-census=1',
        'stage40_board_boot_arg_default': False,
        'stage40_board_candidate': 'S0-core-backed read-only census board registration candidate (host-tested only; real XNU/hardware NOT verified)',
        'stage40_board_mmio_binding_read_only': True,
        'stage40_board_census_executable': False,
        'stage40_board_stage31_stage32_enabled': False,
        'stage5_platform_boot_arg': 'yudi-gmu31-xnu=1',
        'stage5_platform_boot_arg_default': False,
        'stage5_platform_prepared_default': 0,
        'stage5_platform_owner_ready_default': 0,
        'stage5_platform_nodes': ['gpu', 'gpu-rscc', 'gmu', 'gmu-pdc', 'gmu-ao'],
        'stage5_platform_hfi_prep_default': 0,
        'stage5_platform_hardware_verified': False,
        'cx_read': {
            'boot_arg': 'yudi-gmu31-cx-read=1',
            'boot_arg_default': False,
            'module': 'yudi_gmu31_cx_read.c + yudi_gmu31_cx_read_xnu.cpp',
            'window': 'the resolved GMU window from yudi_gmu31_platform_xnu.cpp '
                      '(no board constant, no second tree walk)',
            'entries': ['+0x31318 gmu_rcg_cmd', '+0x3131c gmu_rcg_cfg',
                        '+0x313ec hub_rcg_cmd', '+0x313f0 hub_rcg_cfg',
                        '+0x31010 xo_rcg_cmd', '+0x31014 xo_rcg_cfg',
                        '+0x3111c ahb_cbcr', '+0x31150 memnoc_gfx_cbcr',
                        '+0x31430 hub_ahb_div', '+0x31108 cx_gdscr'],
            'gdscr_offset': 0x31108,
            'gdscr_offset_note': 'the GMU-window offset of GPUCC+0x9108 is '
                                 '+0x31108; window +0x9108 would be 0x03d71108, '
                                 'an address no evidence names',
            'gdscr_power_bit': 31,
            'gdscr_power_bit_assumption': True,
            'read_only': True,
            'write_callbacks': 0,
            'attempts_per_boot': 1,
            'eligibility_effect': 0,
            'platform_prepared_effect': 0,
            'device_verified': False,
        },
        'cx_enable': {
            'boot_arg': 'yudi-gmu31-cx-read=2',
            'boot_arg_default': False,
            'module': 'yudi_gmu31_cx_enable.c + yudi_gmu31_cx_enable_xnu.cpp',
            'window': 'the resolved GMU window from yudi_gmu31_platform_xnu.cpp '
                      '(no board constant, no second tree walk)',
            'gdscr_offset': 0x31108,
            'hw_ctrl_offset': 0x3153c,
            'write_mask': ['bit0 SW_COLLAPSE 1->0', '[15:12] CLK_DIS_WAIT F->8'],
            'clk_dis_wait_value_assumption': True,
            'busy_gate': 'GDSCR bit1 HW_CONTROL set -> busy, zero writes',
            'ack_poll': '0x3153c bit31, <=1000 polls at 1 us (1 us settle first)',
            'timeout_policy': 'poisoned, retained, no rollback write',
            'write_callbacks': 1,
            'attempts_per_boot': 1,
            'post_readback': True,
            'gcc_81004_write': False,
            'eligibility_effect': 0,
            'platform_prepared_effect': 0,
            'device_verified': False,
        },
        'clk_read_ext': {
            'boot_arg': 'yudi-gmu31-cx-read=1|2 (inherited; no new switch)',
            'boot_arg_default': False,
            'module': 'yudi_gmu31_clk_read_ext.c + '
                      'yudi_gmu31_clk_read_ext_xnu.cpp',
            'window': 'the resolved GMU window plus GCC 0x00100000+0x1f4200 '
                      '(both kIOMapReadOnly; no board constant for the GMU '
                      'window)',
            'items': ['+0x03105c gx_gdscr (GPUCC 0x905c)',
                      '+0x03153c cx_hw_ctrl (GPUCC 0x953c)',
                      'gcc+0x062000 gpll0 branch word (0x00162000)'],
            'samples_per_item': 3,
            'reads_per_boot': 9,
            'verdicts': ['stable', 'changing', 'read-failed', 'unread'],
            'report_path': None,
            'write_callbacks': 0,
            'attempts_per_boot': 1,
            'eligibility_effect': 0,
            'platform_prepared_effect': 0,
            'device_verified': False,
        },
        'clock_write': {
            'boot_arg': 'yudi-gmu31-clock-write',
            'boot_arg_shipped_value': 0,
            'boot_arg_arming_value': 1,
            'boot_arg_default': False,
            'module': 'yudi_gmu31_clock_write.c + yudi_gmu31_clock_write_xnu.cpp',
            'window': 'the resolved GMU window plus GCC 0x00100000+0x1f4200 for '
                      'both; reads use kIOMapReadOnly views, stores only the two '
                      'writable views of those windows',
            'order': ['S1 gcc+0x062000 bit16 only (bit15 untouched)',
                      'S2 gmu rcg 0x31318/0x3131c: ROOT_EN -> CFG 0x00100602 -> '
                      'UPDATE',
                      'S3 hub rcg 0x313ec/0x313f0: ROOT_EN -> CFG 0x00100603 -> '
                      'UPDATE',
                      'S4 cbcr 0x3113c -> 0x31144 -> 0x31148 -> 0x3111c',
                      'S5 clear ROOT_EN on both RCGs'],
            'gates': ['G1 parent lock', 'G2 recorded L/ALPHA pair',
                      'G3 FSM vote', 'G4 RCG UPDATE clear',
                      'G5 divider baseline record', 'G6 CX HW_CTRL bit31',
                      'G7 branch CLK_DIS clear', 'G8 baseline sampled'],
            'g2_postdiv_read': False,
            'g5_is_rate_claim': False,
            'already_on': 'GX GDSCR bit31 AND CX HW_CTRL bit31; any bit not on '
                          '(or unreadable) means do not skip',
            'per_boot_attempts': 1,
            'retry_on_failure': False,
            'rollback_on_failure': False,
            'root_en_clear_tail': 'single clear-force write on the same CMD after '
                                  'a ROOT_OFF poll timeout',
            'poll_budget': '500 x 1 us (clk_rcg2 budget)',
            'branch_settle_us': 10,
            'branch_settle_calibrated': False,
            'write_callbacks': 1,
            'ready_mask_effect': 0,
            'prepared_effect': 0,
            'eligibility_effect': 0,
            'device_verified': False,
        },
        'stage40_board_s0_adapter': 'yudi_stage40_census_adapter.c (S0 frozen core linked; read32-only; host-only validated)',
        'phasec_contract_link': {
            'included': ['yudi_icc_release_source', 'yudi_icc_release_provider',
                         'yudi_icc_release_xnu', 'yudi_gmu_evidence_source',
                         'yudi_gmu_log31', 'yudi_gmu31_xnu', 'yudi_gmu31_gate',
                         'yudi_hfi_contract', 'yudi_gmu31_board_archive',
                         'yudi_gmu31_platform_xnu', 'yudi_rpmh_transport',
                         'yudi_rpmh_adapter', 'yudi_gmu31_ready',
                         'yudi_gmu31_stage5', 'yudi_gmu31_hfi_prep'],
            'runtime_transport_installed': False,
            'stage31_xnu_wiring_enabled': False,
            'platform_backend_provider': 'yudi_gmu31_xnu_platform_backend (weak; selects the five unixnu,adt-name nodes, validates the v1 and stage5 records, and keeps platform_prepared 0 until every owner reports ready)',
            'platform_prepared_default': 0,
            'gmu31_platform_record_validator': 'yudi_gmu31_stage5_evaluate + yudi_gmu31_platform_evaluate (one fixed error per missing node/value/prerequisite; no MMIO, no IOKit)',
            'gmu31_stage5_owner_registry': 'yudi_gmu31_ready_report (one bit per owner; 0 in production, so stage5 never reports prepared)',
            'gmu31_hfi_prep_contract': 'yudi_gmu31_hfi_prep (stage32 only; exact firmware name, table IOVA/extent, S2 layout, empty rings; no queue write)',
            'release_source_trusted_platform': True,
            'icc_release_xnu_provider': 'yudi_icc_release_xnu_provider_attach (reads boot UUID, ADT rsc/cmd-db, real cmd-db bytes; commands unconfigured by default)',
            'icc_provider_configured_default': False,
            'icc_cmd_plan_builder': 'yudi_iccp_build_from_model (real voter model -> lease commands; apps voter 0 only)',
            'rpmh_xnu_backend': 'yudi_rpmh_xnu_bind / yudi_rpmh_xnu_adapter_ops (maps real ADT RSC DRV window; no default binding or call site)',
            'rpmh_adapter_platform_backend': 'YUDI_RPMH_BACKEND_PLATFORM requires explicit reg_ops; REAL_MMIO/NONE still blocked',
            'icc_commit_rpmh_backend': 'yudi_iccr_transport/yudi_iccr_send (read-only until explicit YudiIccRpmhAuth; ACK/timeout/partial/duplicate retained+poison; DDR disabled; no call site)',
            'icc_commit_rpmh_authorized_default': False,
            'owner_epoch_producer': 'yudi_irs_owner_epoch_produce',
            's2_contract_objects': ['yudi_gpu_bo', 'yudi_fence',
                                    'yudi_gpu_ring', 'yudi_a730_cp',
                                    'yudi_gpu_adapter', 'yudi_gpu_bringup',
                                    'yudi_gx', 'yudi_zap'],
            'stage8_contract_objects': ['yudi_stage8_authority',
                                        'yudi_smmu_streams',
                                        'yudi_cp_microcode',
                                        'yudi_zap_fw'],
            'stage8_write_authorized_default': False,
            'stage8_write_call_sites': 0,
            'stage8_eligibility': 0,
            'stage9_contract_objects': ['yudi_stage9_authority',
                                        'yudi_iogpu_abi',
                                        'yudi_turnip_abi',
                                        'yudi_gop_present'],
            'stage9_write_authorized_default': False,
            'stage9_write_call_sites': 0,
            'stage9_provider_published': False,
            'stage9_turnip_started': False,
            'stage9_present_enabled': False,
            'stage9_eligibility': 0,
            's2_runtime_installed': False,
            'release_ready_production': 0,
            'stage31_release_eligible': 0,
            'note': 'Host-tested contracts are linked into the archive with production fail-closed defaults; the GMU31 XNU provider resolves the ADT GMU/GPU windows, interrupt and firmware name and validates them, but no prerequisite owner reports ready yet, so platform_prepared stays 0 and the ICC release provider still requires an explicitly configured command plan before install_plan succeeds.'
        },

        'scope': 'stage24 is an independent read-only PDC/RSC/main-GMU-AO audit after CX power and the existing read-only clock screen: 33 fixed entries cover PDC enable/start, RSC config/hidden-TCS/ucode words/TCS status and RSCC request/ack controls; no stage21-23 context, firmware, SMMU, HFI backing or prepare operation runs. Stock releases CM3 before loading PDC/RSC, so observed signatures are not prerequisites for CM3 release and never set ready_for_cm3 or ready_for_hfi. AOP and ICC are not accessed. stage1 GPUCC read; stage2 AHB/SMMU bit0 gates with rollback; stage3 read-only GCC/GPLL0, GPU branches and GPUCC PLL0/1/0x9534 plus hub/reset controls; stage4 bounded A1 GCC div request + GMU/HUB RCG + AHB with prerequisite gate and rollback; stage5 one AHB RMW and 0/1/10/50/100/500/1000us samples with adjacent CBCR snapshots and no retry/disable; stage6 CX CLK_DIS_WAIT=8 before enable, readback gate before the same AHB trace, collapse then original wait-field restore; stage7 non-AHB CX/HUB/GCC prerequisite screen then five read-only GMU/GBIF registers in two 4KiB pages; stage8 same prerequisite screen then seven read-only GBIF HALT/ACK samples at 0/10/100us/1/10/50/100ms from one GPU page, no GMU mapping and no write; stage9 same prerequisite screen then the fixed 27-entry GPUCC/GCC route table read-only, no GPU/GMU mapping and no write; stage10 measurement v1 was run on hardware and exposed a missing parent GCC debug CBCR plus a CLK_OFF-aware restore bug; stage11 uses measurement v2: eight fixed GPUCC sources through the GCC counter, GPUCC+GCC debug mux/postdiv (vendor val-1 encoding), both debug CBCRs and XO/4 enabled, count read after CNT_EN clears, rate x4 for both postdivs, 0/0 reported as no_edges rather than clock_off, and restore/check limited to CBCR_ENA because bit31 is live CLK_OFF; stage12 programs only the gpu_cc_hub_clk_src 150 MHz row (0x93ec/0x93f0, raw 3 = /4, source 6, HW_CLK_CTRL) with bounded ROOT_OFF/UPDATE polls, measures the ahb tap before and after to see whether it leaves the parked 19.2 MHz CXO rate, then requests gpu_cc_ahb_clk bit0 0x911c with five readbacks at 0/1/10/50/100 us and restores cfg/cmd/branch bit0 (0x9430 is read-only and reported only); stage14 reruns the stage12 HUB/AHB sequence with an observer that reads the same 28-entry audit immediately after the five bit0 readbacks and before any restore, so the refusal-point GDSCR/HW_CTRL/CBCR state is captured; stage13 is a read-only audit of the vendor reset/BCR addresses (XO 0x9000, GX 0x9058, CX 0x9104, GFX3D_AON 0x9198, GMU 0x9314, FAST_HUB 0x93e4, FF 0x9470), every CX/hub CBCR, CX GDSCR/HW_CTRL, the hub/XO RCGs with both dividers, HLOS1 vote and the GCC GPLL0 vote/branches, read through separate read-only GPUCC and GCC mappings with no write of any kind; stage12 writes touch only those debug/measurement/branch registers and restore all saved values; stage15 is the branch write probe: gpu_cc_freq_measure_clk 0x9008 (plain clk_branch2 + BRANCH_HALT, XO domain, currently off) is the writability/CLK_OFF control, and only when its bit0 holds are gpu_cc_memnoc_gfx 0x9150 and gpu_cc_ahb_clk 0x911c written with five readbacks at 0/1/10/50/100 us and an exact baseline restore; a channel whose baseline has CLK_DIS bit22 is never written and no write value can set it; stage16 programs the GMU RCG 200 MHz row (0x9318/0x931c, pre_div raw 2, source 6, HW_CLK_CTRL) and the XO-only row (0x9010/0x9014, raw 1, source 0), verifies them with the cx_gmu/cxo taps, then chases the 0x911c refusal with repeated 32-bit writes of bit0 (the 8/16-bit variants were removed in stage16d after session B19D3C1E proved the 8-bit write hard-resets the SoC), each restored exactly and with CLK_DIS never set; stage16c keeps that register sequence unchanged but adds a per-step observer that logs and force-flushes through weak yudi_log_flush_wait after enter, baseline, every RCG/root/cfg/program/measure group and before/after the 32-bit AHB write group, so a reset is localized to the last durable step; stage16e fixes the RCG tap sources to use the yudi_gpu_measure kSources indices (cxo 7, cx_gmu 4, gx_gmu 12) instead of hardware selector values, which previously returned INVALID for cxo/cx_gmu and measured the wrong gx_gmu source; stage17 is a read-only GMU/HFI preflight: it maps the GMU 0x3d68000+0x37000 and GPU 0x3d00000+0x40000 windows read-only, reads a fixed 26-entry audit (CM3_SYSRESET/BOOT_CONFIG/FW_INIT/CM3_CFG, HFI status/tables/init, cache/bus/AHB-fence, GBIF HALT/ACK, GPUCC clocks), and builds/validates the 840-byte HFI table plus three queue addresses locally with no GPU writes and no firmware load; stage18 is an offline memory/SMMU dry-run that runs before any RSC vote or CX enable: it parses the embedded hash-pinned GMU firmware, reserves the four SMMU-backed firmware blocks plus the two persistent NONCACHED blocks, the HFI table/queues and the 16 KiB GMU log, assigns synthetic physical pages (0x80000000 backing, 0x90000000 table pool), and builds the native-4K stage-1 tables with ArmSmmu4KBuild; it performs no MMIO at all and does not read SMMU ID registers, choose a context bank/ASID or attach streams; HFI command IDs and payload sizes are recorded in yudi_hfi; ICC/BW votes, PDC/RSC ucode and AOP ACD remain device-gated and out of this stage; stage19 first requests the already validated shared HLOS1 SMMU clock, then maps 0x03da0000+0x40000 read-only and audits ID0/1/2, global fault policy, every implemented SMR/S2CR and every CB (CBAR/CBA2R/SCTLR/TCR/TCR2/TTBR/MAIR/FSR/FAR) without writing SMMU registers, clearing faults, programming a context or attaching a route; its purpose is to choose a genuinely owned bank/ASID/slot before stage20/21; stage20 runs before CX and without any SMMU MMIO, allocates one real physically contiguous 384KiB cacheable buffer (32 table pages + 64 backing pages) below ID2.OAS=36, builds the same 8-block/59-leaf plan with real PA values and walks every descriptor through ArmSmmu4KAuditTables, then releases the buffer because no context is installed; stage21/22 install the reviewed GMU context and retain resources; stage23 reuses one stage22 load, initializes the planned HFI table/queues and zeroes the GMU log in CPU backing, publishes those exact ranges, then performs the stock gen7 non-BCL register sequence: FAL/FALNEXT, independent cx_misc TCM retention, FW_INIT clear, boot config, QTBL_ADDR/INFO, AHB fence, CM3_CFG, whole-word GBIF_HALT clear, retained GENERAL_9, encoded chipid GENERAL_10, log GENERAL_8 and SYS_BUS/ICACHE/DCACHE disable, each with a 32-bit readback. The probe write gate rejects CM3_SYSRESET and HFI_CTRL_INIT; CM3 remains in reset and no IRQ/HFI command/ICC vote/PDC-RSC ucode/AOP/GX/PAS/ZAP operation is issued. ICC/DDR bandwidth remains unproven, and register readback does not prove SMMU walks, coherence, DMA, log validity or CM3 execution; all resources and CX are retained. All other stages use CX vote/enable/collapse and no GPUCC PLL/BCR/GX writes except stage7/8 reads',
        'runtime_qualified': False,
        'icc_link_verification': {
            'included': ['yudi_icc_commit', 'yudi_icc_commit_gmu',
                          'yudi_icc_commit_rpmh', 'yudi_icc_txn',
                          'yudi_provider_ledger', 'yudi_voter_model', 'yudi_icc_evidence',
                          'yudi_icc_census', 'yudi_icc_census_probe'],
            'retention_anchor_symbols': list(ICC_ANCHOR_SYMBOLS),
            'anchors_enabled_by': '--enable-icc-link-anchors',
            'runtime_transport_installed': False,
            'note': 'Objects are compiled into the archive; -u anchors are only for explicit link verification and do not call or initialize ICC commit.'
        },
    }
    (OUT / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'PASS: {archive} arm64, yudi-gpuclk=1..26,28,29,30,40; stage29 is read-only all-apps aux + full configured DRV2 snapshot; stage30 is read-only session-bound ICC sampling (apps-only; yudi-icc-display=1 includes display); stage40 is apps-only read-only yudi-icc-census-v1; no RPMh write/echo or CM3 release')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
