#!/usr/bin/env python3
import json
import re
import subprocess
import sys
import tempfile
import tomllib
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'scripts/YudiGpuClockProbe.cpp'
DISPLAY = ROOT / 'scripts/YudiDisplayProbe.cpp'
BOARD = ROOT / 'board.toml'


def stage_dispatch_branch(source: str, stage: int, entry: int,
                         mapping: int) -> tuple[int, int, int]:
    """Return (if-start, body-start, body-end) for one exact stage branch."""
    match = re.search(rf'if \(stage == {stage}\)', source[entry:mapping])
    if not match:
        raise AssertionError(f'stage {stage} dispatch missing before mapping')
    start = entry + match.start()
    statement = entry + match.end()
    while source[statement].isspace():
        statement += 1
    if source[statement] != '{':
        semicolon = source.index(';', statement, mapping)
        return start, statement, semicolon + 1
    opening = statement
    depth = 0
    for pos in range(opening, mapping):
        if source[pos] == '{':
            depth += 1
        elif source[pos] == '}':
            depth -= 1
            if depth == 0:
                return start, opening + 1, pos
    raise AssertionError(f'stage {stage} branch is not closed before mapping')


def assert_early_stage_returns(source: str, entry: int, mapping: int) -> None:
    for stage in (18, 20, 25, 26, 28, 29, 30, 40):
        start, body_start, body_end = stage_dispatch_branch(
            source, stage, entry, mapping)
        body = source[body_start:body_end]
        if body_end >= len(source) or source[body_end] != '}':
            # Unbraced single-statement if: the statement itself is the return.
            if not re.fullmatch(r'\s*return\s+[^;]+;\s*', body):
                raise AssertionError(f'stage {stage} must directly return')
        else:
            # The final statement must be an unconditional return, not a
            # nested `if (...) return ...` left after the real exit is deleted.
            returns = list(re.finditer(r'\breturn\s+[^;]+;', body))
            if not returns:
                raise AssertionError(f'stage {stage} has no return')
            last_return = returns[-1]
            if body[last_return.end():].strip():
                raise AssertionError(f'stage {stage} return is not final')
            delimiters = [body.rfind(token, 0, last_return.start())
                          for token in (';', '{', '}')]
            statement_prefix = body[max(delimiters) + 1:last_return.start()]
            if re.search(r'\b(if|for|while|switch)\b', statement_prefix):
                raise AssertionError(
                    f'stage {stage} lacks an unconditional final return')
        prefix = source[entry:start]
        if 'cc_io = ops(&cc)' in prefix or 'rsc_io = ops(&rsc)' in prefix:
            raise AssertionError(f'stage {stage} precedes MMIO mapping')
        if 'runCommonCxVote' in prefix:
            raise AssertionError(f'stage {stage} precedes common CX vote')


class ClockSharedVoteContractTests(unittest.TestCase):
    def test_early_exit_stages_precede_mapping_and_common_vote(self):
        text = SOURCE.read_text()
        entry = text.index('extern "C" kern_return_t yudi_gpuclk_probe(void)')
        mapping = text.index('YudiMmio cc_io = ops(&cc)', entry)
        vote = text.index('runCommonCxVote(&rsc_io, &tcs)', entry)
        self.assertLess(mapping, vote)
        assert_early_stage_returns(text, entry, mapping)
        self.assertIn('yudi_clock_stage_classify(stage)', text)
        self.assertIn('stage == 27', text)
        self.assertIn('stage > 30 && stage != 40', text)

    def test_each_early_return_deletion_is_rejected(self):
        text = SOURCE.read_text()
        entry = text.index('extern "C" kern_return_t yudi_gpuclk_probe(void)')
        mapping = text.index('YudiMmio cc_io = ops(&cc)', entry)
        for stage in (18, 20, 25, 26, 28, 29, 30, 40):
            _, body_start, body_end = stage_dispatch_branch(
                text, stage, entry, mapping)
            body = text[body_start:body_end]
            matches = list(re.finditer(r'\breturn\s+[^;]+;', body))
            self.assertTrue(matches, stage)
            # Delete the final return, not a nested defensive guard.
            match = matches[-1]
            mutated = (text[:body_start + match.start()] +
                       text[body_start + match.end():])
            with self.subTest(stage=stage):
                with self.assertRaises(AssertionError):
                    assert_early_stage_returns(mutated, entry, mapping)

    def test_common_vote_is_single_and_lock_off_keeps_legacy_path(self):
        text = SOURCE.read_text()
        self.assertEqual(text.count('runCommonCxVote(&rsc_io, &tcs)'), 1)
        helper = (ROOT / 'scripts/yudi-gpu/yudi_cx_lease.c').read_text()
        self.assertIn('if (!lock_enabled)', helper)
        self.assertIn('yudi_rsc_find_active_tcs(rsc, tcs)', helper)
        self.assertIn('yudi_rsc_send_single', helper)
        self.assertIn('YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX', helper)
        self.assertIn('yudi_rsc_find_active_tcs_filtered', helper)
        self.assertIn('yudi_rsc_runtime_bind', helper)
        self.assertIn('clean ? 1u : 0u', helper)
        self.assertNotIn('yudi_il_evaluate', helper)
        self.assertNotIn('memcpy', helper)

    def test_clock_archive_does_not_repack_cx_or_runtime(self):
        builder = (ROOT / 'scripts/build-yudi-gpu-clock-probe.py').read_text()
        self.assertNotIn('yudi-gpu/yudi_cx_lease.c', builder)
        self.assertNotIn('yudi-gpu/yudi_cx_power.c', builder)
        self.assertIn('_yudi_cx_vote_with_lease', builder)
        self.assertIn('invalid probe nm row', builder)
        self.assertIn('must not repack', builder)
        self.assertNotIn("'yudi-gpu/yudi_icc_lease.c'", builder)
        self.assertNotIn("'scripts/yudi_rsc_runtime.c'", builder)


class ClockProbeTests(unittest.TestCase):
    def test_only_verified_offsets_and_no_direct_clock_write(self):
        text = SOURCE.read_text()
        expected = {
            'cx_gmu': 0x913c, 'cxo': 0x9144, 'hub_cx': 0x9148,
            'hub_aon': 0x93e8, 'ahb': 0x911c, 'memnoc_gfx': 0x9150,
            'smmu_hlos1': 0x7000, 'gx_gmu': 0x90bc,
            'gmu_rcg_cmd': 0x9318, 'gmu_rcg_cfg': 0x931c,
            'hub_rcg_cmd': 0x93ec, 'hub_rcg_cfg': 0x93f0,
            'hub_cx_div': 0x942c, 'xo_rcg_cmd': 0x9010, 'xo_rcg_cfg': 0x9014,
        }
        clock_table = text[text.index('static const Register kClocks[]'):text.index('};', text.index('static const Register kClocks[]'))]
        actual = {name: int(off, 16) for name, off in
                  re.findall(r'\{"([^"]+)",\s*(0x[0-9a-f]+)\}', clock_table)}
        self.assertEqual(actual, expected)
        # All clock writes live in the separately host-tested gate module.
        self.assertNotIn('cc.write(', text)
        self.assertNotIn('rsc.write(', text)
        self.assertNotIn('words[r.offset', text)
        self.assertNotIn('r.offset] =', text)
        self.assertIn('(stage > 30 && stage != 40) || stage == 27', text)
        for forbidden in ('0x9104', '0x9314', '0x9058', '0x9288', '0x929c',
                          '0x03da0000', 'gen7_gmu_load_fw', 'clk_set_rate'):
            self.assertNotIn(forbidden, text)

    def test_stage2_gates_only_ahb_and_smmu_and_still_collapses(self):
        text = SOURCE.read_text()
        self.assertIn('stage == 2', text)
        self.assertIn('yudi_gpu_ahb_enable(&cc_io)', text)
        self.assertIn('yudi_gpu_smmu_hlos1_enable(&cc_io)', text)
        gate = text.index('if (stage == 2)')
        collapse = text.index('yudi_cx_gdsc_collapse(&cc_io, original)', gate)
        self.assertLess(gate, collapse)
        # A gate failure must not bypass CX collapse and leave the domain on.
        self.assertNotIn('if (rc) goto out;', text[gate:collapse])
        gate_module = (ROOT / 'scripts/yudi-gpu/yudi_gpu_clock.c').read_text()
        gate_functions = gate_module[gate_module.index('int yudi_gpu_ahb_enable'):]
        self.assertEqual(re.findall(r'wr\(gpucc, (YUDI_GPU_\w+_OFFSET)', gate_functions),
                         ['YUDI_GPU_AHB_CLK_OFFSET',
                          'YUDI_GPU_AHB_CLK_OFFSET',
                          'YUDI_GPU_SMMU_HLOS1_CLK_OFFSET',
                          'YUDI_GPU_SMMU_HLOS1_CLK_OFFSET',
                          'YUDI_GPU_SMMU_HLOS1_CLK_OFFSET'])
        self.assertNotIn('ahb_disable(&cc_io)', text)
        self.assertNotIn('smmu_hlos1_disable(&cc_io)', text)
        self.assertIn('gate ahb retained', text)
        self.assertIn('gate smmu_hlos1 retained', text)
        self.assertNotIn('0x90bc', gate_module)
        self.assertNotIn('0x9318', gate_module)
        # Positive enable results mean "request changed", not probe failure.
        self.assertIn('if (ahb_state < 0) gate_rc = ahb_state;', text)
        self.assertIn('if (!gate_rc && smmu_state < 0) gate_rc = smmu_state;', text)

    def test_stage3_is_read_only_parent_and_gcc_snapshot(self):
        text = SOURCE.read_text()
        self.assertIn('stage == 3', text)
        self.assertIn('kGccBase = 0x00100000', text)
        self.assertIn('kGccSize = 0x1f4200', text)
        self.assertIn('gcc.mapWindow(kGccBase, kGccSize, true)', text)
        gcc_table_start = text.index('static const Register kGcc[]')
        gcc_table = text[gcc_table_start:text.index('};', gcc_table_start)]
        gcc_regs = {name: int(off, 16) for name, off in
                    re.findall(r'\{"([^"]+)",\s*(0x[0-9a-f]+)\}', gcc_table)}
        self.assertEqual(gcc_regs, {
            'gpll0_mode': 0x0, 'gpll0_opmode': 0x4, 'gpll0_l_val': 0x10,
            'gpll0_alpha': 0x14, 'gpll0_user_ctl': 0x18,
            'gpll0_user_ctl_u': 0x1c, 'gpll0_config_ctl': 0x20,
            'gpll0_vote': 0x62018, 'gpu_gpll0_branches': 0x62000,
            'gpu_cfg_ahb': 0x81004,
            'ddrss_gpu_axi': 0x81154, 'gpu_memnoc_gfx': 0x81010,
            'gpu_snoc_dvm': 0x81018,
        })
        stage3 = text.index('if (stage == 3)')
        collapse = text.index('yudi_cx_gdsc_collapse(&cc_io, original)', stage3)
        self.assertLess(stage3, collapse)
        self.assertNotIn('if (rc) goto out;', text[stage3:collapse])
        # The stage3 read-only GCC mapping is never passed to the MMIO write
        # helper; stage4's separate writable mapping starts after this block.
        stage5 = text.index('if (stage == 5)', stage3)
        self.assertNotIn('ops(&gcc)', text[stage3:stage5])
        self.assertNotIn('writeMmio', text[stage3:stage5])

        pll_table_start = text.index('static const Register kGpuPll[]')
        pll_table = text[pll_table_start:text.index('};', pll_table_start)]
        pll_regs = {name: int(off, 16) for name, off in
                    re.findall(r'\{"([^"]+)",\s*(0x[0-9a-f]+)\}', pll_table)}
        self.assertEqual(pll_regs, {
            'pll_mode': 0x00, 'pll_opmode': 0x04, 'pll_state': 0x08,
            'pll_status': 0x0c, 'pll_l_val': 0x10, 'pll_alpha': 0x14,
            'pll_user_ctl': 0x18, 'pll_user_ctl_u': 0x1c,
            'pll_config_ctl': 0x20, 'pll_config_ctl_u': 0x24,
            'pll_config_ctl_u1': 0x28, 'pll_test_ctl': 0x2c,
            'pll_test_ctl_u': 0x30, 'pll_test_ctl_u1': 0x34,
            'pll_test_ctl_u2': 0x38,
        })
        self.assertIn('const uint32_t pll_bases[] = {0x0000u, 0x1000u}', text)
        self.assertIn('cc.read(0x9534)', text)
        self.assertLessEqual(max(pll_regs.values()), 0x38)

    def test_stage3_records_fast_hub_reset_and_adjacent_ahb_controls(self):
        text = SOURCE.read_text()
        self.assertIn('static const Register kHubAudit[]', text)
        table_start = text.index('static const Register kHubAudit[]')
        table = text[table_start:text.index('};', table_start)]
        actual = {name: int(off, 16) for name, off in
                  re.findall(r'\{"([^"]+)",\s*(0x[0-9a-f]+)\}', table)}
        self.assertEqual(actual, {
            'fast_hub_bcr': 0x93e4,
            'crc_ahb': 0x9120,
            'cx_apb': 0x912c,
        })
        stage3 = text.index('if (stage == 3)')
        stage4 = text.index('if (stage == 4)', stage3)
        self.assertIn('for (const Register &r : kHubAudit)', text[stage3:stage4])
        self.assertIn('cc.read(r.offset)', text[stage3:stage4])
        self.assertNotIn('cc.write(', text[stage3:stage4])

    def test_stage4_a1_is_separate_and_bounded(self):
        text = SOURCE.read_text()
        stage4 = text.index('if (stage == 4)')
        collapse = text.index('yudi_cx_gdsc_collapse(&cc_io, original)', stage4)
        body = text[stage4:collapse]
        self.assertIn('gcc.mapWindow(kGccBase, kGccSize, false)', body)
        self.assertIn('yudi_gpu_a1_run(&cc_io, &gcc_io, observeA1, &observer', body)
        self.assertIn('a1 obs phase=', text)
        self.assertIn('a1 obs phase=', text[:stage4])
        self.assertIn('a1 pre gcc62000', body)
        self.assertIn('a1 post gcc62000', body)
        self.assertNotIn('0x9534', body)
        self.assertNotIn('0x905c', body)
        self.assertNotIn('0x1f800', body)
        self.assertIn('if (stage == 4 && a1.keep_cx)', text)
        self.assertIn('keeping CX uncollapsed', text)

    def test_stage5_ahb_trace_is_single_write_with_bounded_samples(self):
        text = SOURCE.read_text()
        stage5 = text.index('if (stage == 5)')
        stage4 = text.index('if (stage == 4) {', stage5)
        body = text[stage5:stage4]
        self.assertIn('yudi_gpu_ahb_trace(&cc_io, &trace)', body)
        self.assertIn('YudiAhbTrace trace = {};', text)
        self.assertIn('ahb trace rc=%d created=%u', text)
        self.assertNotIn('yudi_gpu_a1_run', body)
        self.assertNotIn('yudi_gpu_smmu_hlos1_enable', body)
        self.assertNotIn('0x9108', body)
        self.assertNotIn('0x9318', body)
        self.assertNotIn('0x9534', body)
        self.assertNotIn('ahb_disable', body)

    def test_stage6_wait8_is_scoped_before_ahb_and_restored_at_collapse(self):
        text = SOURCE.read_text()
        first6 = text.index('if (stage == 6) {')
        enable = text.index('rc = yudi_cx_gdsc_enable', first6)
        pre_enable = text[first6:enable]
        self.assertIn('yudi_cx_gdsc_set_clk_dis_wait(&cc_io, 8, &wait_state)', pre_enable)
        self.assertIn('if (rc) goto out;', text[enable:text.index('for (const Register &r : kClocks)', enable)])

        stage6 = text.index('if (stage == 6) {', enable)
        stage4 = text.index('if (stage == 4) {', stage6)
        body = text[stage6:stage4]
        self.assertIn('yudi_cx_gdsc_clk_dis_wait(&cc_io, &wait_now)', body)
        self.assertIn('wait_rc < 0 || wait_now != 8', body)
        self.assertIn('ahb trace skipped; CLK_DIS_WAIT not readback=8', body)
        self.assertIn('yudi_gpu_ahb_trace(&cc_io, &trace)', body)
        self.assertLess(first6, text.index('yudi_gpu_ahb_trace(&cc_io, &trace)', stage6))
        self.assertIn('wait before ahb', body)
        self.assertIn('wait restore', text)
        self.assertIn('out:\n    if (wait_state.armed)', text)
        self.assertIn('yudi_cx_gdsc_restore_clk_dis_wait(&cc_io, &wait_state)', text)
        self.assertNotIn('yudi_gpu_a1_run', body)
        self.assertNotIn('yudi_gpu_smmu_hlos1_enable', body)
        self.assertNotIn('0x9534', body)
        self.assertNotIn('0x9318', body)
        self.assertNotIn('0x93e4', body)
        self.assertNotIn('RETAIN_FF_ENABLE', body)
        # Only the independently tested CX helper may write GDSCR.
        self.assertNotIn('cc.write(', body)

    def test_stage7_is_two_page_read_only_gmu_gbif_snapshot(self):
        text = SOURCE.read_text()
        stage7 = text.index('if (stage == 7) {')
        next4 = text.index('if (stage == 4) {', stage7)
        body = text[stage7:next4]
        self.assertIn('YudiGpuAccessRead access = {};', text)
        self.assertIn('yudi_gpu_access_read(i, &gpu_view, &gmu_view,\n                                                       &access)', body)
        self.assertIn('access prerequisites blocked', body)
        self.assertNotIn('ops(&gcc)', body.replace('YudiMmio gcc_io = ops(&gcc);', ''))
        self.assertIn('access read begin[%u]', text)
        self.assertIn('access read rc=%d', text)
        self.assertIn('gmu cm3_sysreset=', text)
        self.assertIn('gmu fw_init_result=', text)
        self.assertIn('gmu hfi_ctrl_status=', text)
        self.assertIn('gpu gbif_halt=', text)
        self.assertIn('gpu gbif_halt_ack=', text)
        self.assertNotIn('yudi_gpu_ahb_trace', body)
        self.assertNotIn('yudi_gpu_a1_run', body)
        self.assertNotIn('0x911c', body)
        self.assertNotIn('yudi_gpu_access_clear_gbif', text)
        self.assertNotIn('load_fw', body)
        # The helper owns the fixed read list and word translation.
        module = (ROOT / 'scripts/yudi-gpu/yudi_gpu_access.c').read_text()
        self.assertIn('YUDI_GPU_ACCESS_READ_COUNT', module)
        for offset in ('0x913cu', '0x9144u', '0x9148u', '0x93e8u',
                       '0x81154u', '0x81010u', '0x81018u'):
            self.assertIn(offset, module)
        reads = module[module.index('} kReads[YUDI_GPU_ACCESS_READ_COUNT] = {'):
                       module.index('int yudi_gpu_access_read')]
        self.assertNotIn('0x911c', reads)
        self.assertNotIn('->write', module)

    def test_stage8_is_read_only_gbif_time_series_without_gmu(self):
        text = SOURCE.read_text()
        stage8 = text.index('if (stage == 8) {')
        next4 = text.index('if (stage == 4) {', stage8)
        body = text[stage8:next4]
        self.assertIn('YudiGbifTrace gbif = {};', text)
        self.assertIn('yudi_gpu_gbif_trace(&gpu_view, &gbif)', body)
        self.assertIn('gbif sample[%u] nominal_us=%u halt=%08x ack=%08x', text)
        self.assertIn('access prerequisites rc=%d missing=%08x', body)
        self.assertIn('kGpuPageBase', body)
        self.assertNotIn('kGmuPageBase', body)
        self.assertNotIn('gmu_view', body)
        self.assertNotIn('writeMmio', body)
        self.assertNotIn('->write', body)
        self.assertNotIn('yudi_gpu_a1_run', body)
        self.assertNotIn('yudi_gpu_ahb_trace', body)
        self.assertNotIn('0x00016', body)  # RBBM_GBIF_HALT must not be touched.
        self.assertNotIn('0x1f800', body)  # CM3_SYSRESET.
        self.assertNotIn('clear_gbif', text)
        module = (ROOT / 'scripts/yudi-gpu/yudi_gpu_access.c').read_text()
        trace = module[module.index('int yudi_gpu_gbif_trace'):
                       module.index('int yudi_gpu_access_page_offset')]
        self.assertNotIn('->write', trace)
        self.assertIn('0, 10, 100, 1000, 10000, 50000, 100000', trace)
        self.assertIn('10, 90, 900, 9000, 40000, 50000', trace)

    def test_stage9_is_read_only_gpucc_gcc_route_table(self):
        text = SOURCE.read_text()
        stage9 = text.index('if (stage == 9) {')
        stage10 = text.index('if (stage == 10 || stage == 11) {', stage9)
        collapse = text.index('yudi_cx_gdsc_collapse(&cc_io, original)', stage10)
        body = text[stage9:stage10]
        self.assertIn('gcc.mapWindow(kGccBase, kGccSize, true)', body)
        self.assertIn('yudi_gpu_access_prerequisites(&cc_io, &gcc_io', body)
        self.assertIn('yudi_gpu_route_read_count()', body)
        self.assertIn('yudi_gpu_route_read(i, &cc_io, &gcc_io', body)
        self.assertIn('route prerequisites blocked', body)
        self.assertNotIn('kGpuPageBase', body)
        self.assertNotIn('kGmuPageBase', body)
        self.assertNotIn('ops(&gcc)', body)
        self.assertNotIn('writeMmio', body)
        self.assertNotIn('cc.write(', body)
        self.assertNotIn('0x1f800', body)
        self.assertNotIn('yudi_gpu_access_read', body)
        self.assertNotIn('yudi_gpu_ahb_trace', body)
        self.assertNotIn('yudi_gpu_a1_run', body)

        module = (ROOT / 'scripts/yudi-gpu/yudi_gpu_access.c').read_text()
        start = module.index('} kRoutes[] = {')
        route = module[start:module.index('unsigned yudi_gpu_route_read_count', start)]
        self.assertEqual(len(re.findall(r'\{YUDI_GPU_ROUTE_\w+, "[a-z0-9_]+", 0x[0-9a-f]+u\}', route)), 27)
        for offset in ('0x9564u', '0x953cu', '0x7200cu', '0x7203cu',
                       '0x62018u', '0x81018u'):
            self.assertIn(offset, route)
        self.assertNotIn('->write', route)

    def test_stage10_measures_fixed_sources_and_restores(self):
        text = SOURCE.read_text()
        stage10 = text.index('if (stage == 10 || stage == 11) {')
        collapse = text.index('yudi_cx_gdsc_collapse(&cc_io, original)', stage10)
        body = text[stage10:collapse]
        self.assertIn('gcc.mapWindow(kGccBase, kGccSize, false)', body)
        self.assertIn('yudi_gpu_measure_run(&cc_io, &gcc_io, source', body)
        self.assertIn('measure control cxo=', body)
        self.assertIn('no_edges=%d', body)
        self.assertIn('gcc_postdiv=%08x gcc_cbcr=%08x', body)
        self.assertIn('7u,  /* cxo */', body)
        self.assertIn('22u  /* measure_only_gx_gfx3d */', body)
        self.assertIn('measurement restore failed; keeping CX', text)
        for forbidden in ('0x9058', '0x9534', '0x1f800', 'yudi_gx_enable',
                          'load_fw', '0x9104'):
            self.assertNotIn(forbidden, body)

        module = (ROOT / 'scripts/yudi-gpu/yudi_gpu_measure.c').read_text()
        self.assertIn('YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX,', module)
        self.assertIn('YUDI_GPU_MEASURE_GCC_MEASURE_CTL,', module)
        # v2: the parent GCC debug mux must be configured and enabled too.
        self.assertIn('YUDI_GPU_MEASURE_GCC_POSTDIV', module)
        self.assertIn('YUDI_GPU_MEASURE_GCC_DEBUG_CBCR', module)
        self.assertIn('(YUDI_GPU_MEASURE_POSTDIV_VALUE - 1u)', module)
        self.assertIn('out->rate_hz *= 4ull', module)
        self.assertIn('out->no_edges = 1', module)
        self.assertIn('cbcr_writable_state', module)
        for forbidden in ('0x9058', '0x9534', '0x1f800', '0x9504'):
            self.assertNotIn(forbidden, module)

    def test_stage12_programs_hub_rcg_and_restores(self):
        text = SOURCE.read_text()
        stage12 = text.index('if (stage == 12) {')
        collapse = text.index('yudi_cx_gdsc_collapse(&cc_io, original)', stage12)
        body = text[stage12:collapse]
        self.assertIn('yudi_gpu_hub_ahb_run(', body)
        self.assertIn('measureAhbTap', body)
        self.assertIn('rcg root_rc=', body)
        self.assertIn('ahb ours=', body)
        self.assertIn('hubahb restore cmd=', body)
        self.assertIn('hub/ahb restoration failed; keeping CX', text)
        # Stage 12 must not reach PLL/BCR/GDSC/GX or GPU/GMU windows.
        for forbidden in ('0x9058', '0x9534', '0x1f800', '0x9104', '0x9504',
                          'yudi_gx_enable', 'load_fw', 'mapWindow(kGpuPageBase'):
            self.assertNotIn(forbidden, body)

        module = (ROOT / 'scripts/yudi-gpu/yudi_gpu_hub_ahb.c').read_text()
        self.assertIn('YUDI_HUB_AHB_GPUCC_CMD', module)
        self.assertIn('YUDI_HUB_AHB_RCG_SRC_GPLL0_DIV', module)
        self.assertIn('YUDI_HUB_AHB_RCG_PRE_DIV_150M', module)
        self.assertIn('YUDI_HUB_AHB_RCG_CFG_HW_CLK_CTRL', module)
        self.assertIn('YUDI_HUB_AHB_GPUCC_BRANCH', module)
        for forbidden in ('0x9058', '0x9534', '0x1f800', '0x9504', '0x9104'):
            self.assertNotIn(forbidden, module)
        # The read-only divider must never be written.
        self.assertNotIn('wr(io, YUDI_HUB_AHB_GPUCC_DIV', module)
        self.assertNotIn('write(io->ctx, YUDI_HUB_AHB_GPUCC_DIV', module)
        header = (ROOT / 'scripts/yudi-gpu/yudi_gpu_hub_ahb.h').read_text()
        self.assertIn('#define YUDI_HUB_AHB_RCG_PRE_DIV_150M 3u', header)
        self.assertIn('#define YUDI_HUB_AHB_SAMPLE_COUNT 5u', header)

    def test_stage13_is_read_only_hub_audit(self):
        text = SOURCE.read_text()
        stage13 = text.index('if (stage == 13) {')
        collapse = text.index('yudi_cx_gdsc_collapse(&cc_io, original)', stage13)
        body = text[stage13:collapse]
        self.assertIn('mapWindow(kGpuCcBase, kGpuCcSize, true)', body)
        self.assertIn('mapWindow(kGccBase, kGccSize, true)', body)
        self.assertIn('yudi_gpu_hub_audit_read(', body)
        self.assertIn('hubaudit[%u] %s window=%u offset=%05x', body)
        for forbidden in ('0x9058', '0x9534', '0x1f800', '0x9104', '0x9504',
                          'yudi_gx_enable', 'load_fw', 'yudi_rsc_send',
                          'mapWindow(kGpuPageBase'):
            self.assertNotIn(forbidden, body)
        # No write callback may be used in the audit block.
        self.assertNotIn('.write(', body)
        self.assertNotIn('update_bits', body)

        module = (ROOT / 'scripts/yudi-gpu/yudi_gpu_hub_audit.c').read_text()
        self.assertIn('0x93e4u', module)  # FAST_HUB BCR
        self.assertIn('0x9104u', module)  # CX BCR
        self.assertIn('0x9430u', module)  # hub AHB divider
        self.assertIn('0x62018u', module)  # GCC GPLL0 vote
        self.assertNotIn('->write', module)
        self.assertNotIn('write(', module)
        header = (ROOT / 'scripts/yudi-gpu/yudi_gpu_hub_audit.h').read_text()
        self.assertIn('YUDI_HUB_AUDIT_GCC', header)

    def test_stage14_audits_at_refusal_point(self):
        text = SOURCE.read_text()
        stage14 = text.index('if (stage == 14) {')
        collapse = text.index('yudi_cx_gdsc_collapse(&cc_io, original)', stage14)
        body = text[stage14:collapse]
        self.assertIn('yudi_gpu_hub_ahb_run_observed(', body)
        self.assertIn('observeHubAudit', body)
        self.assertIn('mapWindow(kGpuCcBase, kGpuCcSize, true)', body)
        self.assertIn('mapWindow(kGccBase, kGccSize, true)', body)
        self.assertIn('hubahb14 rc=', body)
        for forbidden in ('0x9058', '0x9534', '0x1f800', '0x9104', '0x9504',
                          'yudi_gx_enable', 'load_fw', 'mapWindow(kGpuPageBase'):
            self.assertNotIn(forbidden, body)

        observer = text[text.index('void observeHubAudit'):text.index('} // namespace')]
        self.assertIn('yudi_gpu_hub_audit_read(', observer)
        self.assertIn('hubaudit14[%u]', observer)
        self.assertNotIn('.write(', observer)
        self.assertNotIn('update_bits', observer)

    def test_stage15_branch_probe_uses_control_and_restores(self):
        text = SOURCE.read_text()
        stage15 = text.index('if (stage == 15) {')
        collapse = text.index('yudi_cx_gdsc_collapse(&cc_io, original)', stage15)
        body = text[stage15:collapse]
        self.assertIn('yudi_gpu_branch_probe_run(&cc_io, &probe)', body)
        self.assertIn('branchprobe15 rc=', body)
        self.assertIn('control=%d', body)
        self.assertIn('clk_off=%d/%d', body)
        self.assertIn('branch probe restore failed; keeping CX', text)
        for forbidden in ('0x9058', '0x9534', '0x1f800', '0x9104', '0x9504',
                          'yudi_gx_enable', 'load_fw', 'mapWindow(kGpuPageBase',
                          'yudi_rsc_send'):
            self.assertNotIn(forbidden, body)

        module = (ROOT / 'scripts/yudi-gpu/yudi_gpu_branch_probe.c').read_text()
        header = (ROOT / 'scripts/yudi-gpu/yudi_gpu_branch_probe.h').read_text()
        for offset in ('0x9008u', '0x9150u', '0x911cu', '0x90bcu'):
            self.assertIn(offset, header)
        self.assertIn('#define YUDI_BRANCH_PROBE_CLK_DIS (1u << 22)', header)
        self.assertIn('#define YUDI_BRANCH_PROBE_CLK_OFF (1u << 31)', header)
        self.assertIn('#define YUDI_BRANCH_PROBE_SAMPLE_COUNT 5u', header)
        # The control must gate the two hardware-managed branches.
        self.assertIn('out->aborted = 1;', module)
        self.assertLess(
            module.index('YUDI_BRANCH_PROBE_FREQ_MEASURE, &out->freq'),
            module.index('YUDI_BRANCH_PROBE_MEMNOC_GFX, &out->memnoc'))
        # Never write GX, never set CLK_DIS, always restore the baseline word.
        self.assertNotIn('wr(io, YUDI_BRANCH_PROBE_GX_GMU', module)
        self.assertIn('c->raw | YUDI_BRANCH_PROBE_ENABLE', module)
        self.assertIn('wr(io, off, c->raw);', module)
        for forbidden in ('0x9058', '0x9534', '0x1f800', '0x9504', '0x9104'):
            self.assertNotIn(forbidden, module)

    def test_stage16_programs_gmu_xo_rows_and_probes_ahb_width(self):
        text = SOURCE.read_text()
        stage16 = text.index('if (stage == 16) {')
        collapse = text.index('yudi_cx_gdsc_collapse(&cc_io, original)', stage16)
        body = text[stage16:collapse]
        self.assertIn('yudi_gpu_rcg_probe_run_observed(', body)
        self.assertIn('yudi_gpu_ahb_variant_run_observed(', body)
        self.assertIn('rcgprobe16c rc=', body)
        self.assertIn('ahbvariant16c rc=', body)
        self.assertIn('rcg probe restore failed; keeping CX', text)
        self.assertIn('ahb variant restore failed; keeping CX', text)
        for forbidden in ('0x9058', '0x9534', '0x1f800', '0x9104', '0x9504',
                          'yudi_gx_enable', 'load_fw', 'mapWindow(kGpuPageBase',
                          'yudi_rsc_send'):
            self.assertNotIn(forbidden, body)

        rcg = (ROOT / 'scripts/yudi-gpu/yudi_gpu_rcg_probe.c').read_text()
        rcg_h = (ROOT / 'scripts/yudi-gpu/yudi_gpu_rcg_probe.h').read_text()
        self.assertIn('#define YUDI_RCG_PROBE_GMU_PRE_DIV 2u', rcg_h)
        self.assertIn('#define YUDI_RCG_PROBE_GMU_SRC 6u', rcg_h)
        self.assertIn('#define YUDI_RCG_PROBE_XO_PRE_DIV 1u', rcg_h)
        self.assertIn('0x9318u', rcg_h)
        self.assertIn('0x9010u', rcg_h)
        self.assertIn('YUDI_RCG_PROBE_CFG_HW_CLK_CTRL', rcg)
        for forbidden in ('0x9058', '0x9534', '0x1f800', '0x9504', '0x9104'):
            self.assertNotIn(forbidden, rcg)

        ahb = (ROOT / 'scripts/yudi-gpu/yudi_gpu_ahb_variant.c').read_text()
        ahb_h = (ROOT / 'scripts/yudi-gpu/yudi_gpu_ahb_variant.h').read_text()
        self.assertIn('#define YUDI_AHB_VARIANT_REG 0x911cu', ahb_h)
        self.assertIn('YUDI_AHB_VARIANT_CLK_DIS', ahb_h)
        self.assertNotIn('write8', ahb)
        self.assertNotIn('write16', ahb)
        self.assertNotIn('write8', ahb_h)
        self.assertNotIn('write16', ahb_h)
        self.assertIn('YUDI_AHB_VARIANT_SAMPLE_COUNT', ahb)
        self.assertIn('out->raw | YUDI_AHB_VARIANT_ENABLE', ahb)
        self.assertIn('restore_raw(gpucc, out->raw)', ahb)

    def test_stage16c_flushes_every_probe_step(self):
        text = SOURCE.read_text()
        self.assertIn(
            'extern "C" void yudi_log_flush_wait(const char *reason)', text)
        self.assertIn('__attribute__((weak_import));', text)
        stage16 = text.index('if (stage == 16) {')
        collapse = text.index('yudi_cx_gdsc_collapse(&cc_io, original)', stage16)
        body = text[stage16:collapse]
        self.assertIn('observeRcgStep', body)
        self.assertIn('observeAhbStep', body)
        observer = text[text.index('void observeRcgStep'):
                        text.index('} // namespace')]
        self.assertIn('flushStep(name)', observer)
        flush = text[text.index('void flushStep'):
                     text.index('void observeRcgStep')]
        self.assertIn('if (yudi_log_flush_wait)', flush)
        self.assertIn('yudi_log_flush_wait(name)', flush)
        for reason in ('rcg16c-enter', 'rcg16c-baseline', 'rcg16c-gmu-root',
                       'rcg16c-gmu-cfg', 'rcg16c-gmu-programmed',
                       'rcg16c-gmu-measured', 'rcg16c-xo-root',
                       'rcg16c-xo-cfg', 'rcg16c-xo-programmed',
                       'rcg16c-xo-measured', 'rcg16c-before-restore',
                       'rcg16c-restored', 'ahb16c-enter', 'ahb16c-baseline',
                       'ahb16c-repeat-before', 'ahb16c-repeat-after',
                       'ahb16c-restored'):
            self.assertIn(reason, text)
        for removed in ('ahb16c-byte-before', 'ahb16c-byte-after',
                        'ahb16c-half-before', 'ahb16c-half-after'):
            self.assertNotIn(removed, text)

        rcg_h = (ROOT / 'scripts/yudi-gpu/yudi_gpu_rcg_probe.h').read_text()
        ahb_h = (ROOT / 'scripts/yudi-gpu/yudi_gpu_ahb_variant.h').read_text()
        self.assertIn('YudiRcgProbeObserver', rcg_h)
        self.assertIn('YUDI_RCG_PROBE_STEP_RESTORED', rcg_h)
        self.assertIn('yudi_gpu_rcg_probe_run_observed(', rcg_h)
        self.assertIn('YudiAhbVariantObserver', ahb_h)
        self.assertIn('YUDI_AHB_VARIANT_STEP_RESTORED', ahb_h)
        self.assertIn('yudi_gpu_ahb_variant_run_observed(', ahb_h)
        rcg = (ROOT / 'scripts/yudi-gpu/yudi_gpu_rcg_probe.c').read_text()
        ahb = (ROOT / 'scripts/yudi-gpu/yudi_gpu_ahb_variant.c').read_text()
        self.assertIn('notify_step(&notify, YUDI_RCG_PROBE_STEP_BASELINE)', rcg)
        self.assertIn('notify_step(&notify, YUDI_RCG_PROBE_STEP_RESTORED)', rcg)
        self.assertIn('notify_step(&notify, YUDI_AHB_VARIANT_STEP_REPEAT_BEFORE)',
                      ahb)
        self.assertIn('notify_step(&notify, YUDI_AHB_VARIANT_STEP_REPEAT_AFTER)',
                      ahb)

    def test_stage16d_removes_narrow_ahb_writes(self):
        ahb = (ROOT / 'scripts/yudi-gpu/yudi_gpu_ahb_variant.c').read_text()
        ahb_h = (ROOT / 'scripts/yudi-gpu/yudi_gpu_ahb_variant.h').read_text()
        text = SOURCE.read_text()
        for needle in ('write8', 'write16', 'byte_attempted', 'half_attempted',
                       'YUDI_AHB_VARIANT_STEP_BYTE',
                       'YUDI_AHB_VARIANT_STEP_HALF', 'ahb16c-byte-',
                       'ahb16c-half-'):
            self.assertNotIn(needle, ahb)
        for needle in ('write8', 'write16', 'YudiAhbVariantMmio'):
            self.assertNotIn(needle, ahb_h)
        for needle in ('writeMmio8', 'writeMmio16', 'variantOps', 'write8(',
                       'write16('):
            self.assertNotIn(needle, text)
        self.assertIn('32-bit write', ahb)
        self.assertIn('hard-resets the SoC', ahb)

    def test_stage16_tap_sources_match_measure_table(self):
        rcg_h = (ROOT / 'scripts/yudi-gpu/yudi_gpu_rcg_probe.h').read_text()
        measure = (ROOT / 'scripts/yudi-gpu/yudi_gpu_measure.c').read_text()
        start = measure.index('static const MeasureSource kSources[] = {')
        table = measure[start:measure.index('};', start)]
        entries = re.findall(r'\{"([^"]+)",\s*(0x[0-9a-f]+)u\}', table)
        self.assertEqual(len(entries), 23)
        indices = {name: index for index, (name, _) in enumerate(entries)}
        selectors = dict(entries)
        for const, name in (('YUDI_RCG_PROBE_SRC_CXO', 'cxo'),
                            ('YUDI_RCG_PROBE_SRC_CX_GMU', 'cx_gmu'),
                            ('YUDI_RCG_PROBE_SRC_GX_GMU', 'gx_gmu')):
            self.assertIn(f'#define {const} {indices[name]}u', rcg_h)
        self.assertEqual(selectors['cxo'], '0x1f')
        self.assertEqual(selectors['cx_gmu'], '0x1e')
        self.assertEqual(selectors['gx_gmu'], '0x12')

    def test_stage17_is_read_only_gmu_hfi_preflight(self):
        text = SOURCE.read_text()
        stage17 = text.index('if (stage == 17) {')
        collapse = text.index('yudi_cx_gdsc_collapse(&cc_io, original)', stage17)
        body = text[stage17:collapse]
        self.assertIn('mapWindow(kGmuWindowBase, kGmuWindowSize, true)', body)
        self.assertIn('mapWindow(kGpuWindowBase, kGpuWindowSize, true)', body)
        self.assertIn('yudi_gmu_audit_read(', body)
        self.assertIn('yudi_hfi_table_init(', body)
        self.assertIn('yudi_hfi_table_validate(', body)
        self.assertIn('yudi_gmu_platform_hfi_iova(', body)
        self.assertIn('yudi_gmu_platform_route(', body)
        for forbidden in ('load_fw', 'yudi_gx_enable', 'yudi_rsc_send',
                          '0x9058', '0x9534', '0x9104', '0x1f800',
                          'native_adreno_firmware_image'):
            self.assertNotIn(forbidden, body)
        self.assertNotIn('.write(', body)
        self.assertNotIn('writeMmio', body)

        audit = (ROOT / 'scripts/yudi-gpu/yudi_gmu_audit.c').read_text()
        self.assertIn('YUDI_GMU_CM3_SYSRESET', audit)
        self.assertIn('gbif_halt', audit)
        self.assertNotIn('->write', audit)
        platform = (ROOT / 'scripts/yudi-gpu/yudi_gmu_platform.c').read_text()
        platform_h = (ROOT / 'scripts/yudi-gpu/yudi_gmu_platform.h').read_text()
        self.assertIn('YUDI_GMU_PLATFORM_GMU_BIAS', platform_h)
        self.assertIn('0x68000u', platform_h)
        self.assertIn('#define YUDI_GMU_PLATFORM_SMMU_MASK 0x400u', platform_h)

    def test_stage18_is_offline_memory_smmu_dry_run(self):
        text = SOURCE.read_text()
        stage18 = text.index('if (stage == 18)')
        hardware = text.index('Mapping cc, rsc;')
        self.assertLess(stage18, hardware)
        body = text[stage18:hardware]
        self.assertIn('runStage18DryRun()', body)
        self.assertIn('KERN_FAILURE', text[text.index('kern_return_t runStage18DryRun'):
                                           text.index('} // namespace')])
        self.assertIn('yudi_gmu_memory_plan(', text)
        self.assertIn('native_adreno_firmware_image', text)
        self.assertIn('native_adreno_firmware_image_size', text)
        self.assertIn('YudiGmuMemoryPlan plan;', text)
        self.assertIn('kDryRunTablePhysical = 0x90000000ull', text)
        self.assertIn('kDryRunBackingBase = 0x80000000u', text)
        self.assertIn('synthetic', text)
        dryrun = text[text.index('kern_return_t runStage18DryRun'):
                     text.index('} // namespace')]
        for forbidden in ('mapWindow(', 'ops(', '.write(', 'writeMmio',
                          'yudi_rsc_send', 'yudi_cx_gdsc', 'yudi_gpu_ahb',
                          'yudi_hfi_table_init', '0x03da0000', '0x1f800',
                          'load_fw', 'yudi_gx_enable'):
            self.assertNotIn(forbidden, dryrun)
        self.assertNotIn('0x03da0000', text)

    def test_stage19_is_read_only_smmu_ownership_audit(self):
        text = SOURCE.read_text()
        stage19 = text.index('if (stage == 19) {')
        collapse = text.index('yudi_cx_gdsc_collapse(&cc_io, original)', stage19)
        body = text[stage19:collapse]
        self.assertIn('runStage19SmmuAudit(&cc_io)', body)
        runner = text[text.index('kern_return_t runStage19SmmuAudit'):
                      text.index('kern_return_t runStage18DryRun')]
        self.assertIn('yudi_gpu_smmu_hlos1_enable(cc_io)', runner)
        self.assertIn('mapWindow(YUDI_SMMU_BASE, YUDI_SMMU_WINDOW_BYTES, true)',
                      runner)
        self.assertIn('yudi_smmu_audit_run(', runner)
        self.assertIn('io.read32 = readSmmuAudit', runner)
        self.assertNotIn('io.write', runner)
        self.assertNotIn('writeMmio', runner)
        self.assertNotIn('ArmSmmu4KProgram', runner)
        self.assertNotIn('AttachStreams', runner)
        self.assertNotIn('yudi_gmu_', runner)
        self.assertNotIn('load_firmware', runner)
        self.assertNotIn('yudi_hfi_', runner)

        module = (ROOT / 'scripts/yudi-gpu/yudi_smmu_audit.c').read_text()
        header = (ROOT / 'scripts/yudi-gpu/yudi_smmu_audit.h').read_text()
        self.assertNotIn('write32', module)
        self.assertNotIn('->write', module)
        self.assertIn('YUDI_SMMU_GR0_SMR(n)', header)
        self.assertIn('YUDI_SMMU_GR0_S2CR(n)', header)
        self.assertIn('gr1 + YUDI_SMMU_GR1_CBAR(bank)', module)
        self.assertIn('g->numpage = 1u << (((id1 >> 28) & 7u) + 1u)', module)
        self.assertIn('g->cb_base = (uint64_t)g->numpage << g->page_shift',
                      module)
        self.assertIn('YUDI_SMMU_CB_FAR_HI', header)
        self.assertIn('target_overlaps', module)

    def test_stage20_real_page_declared_audit_without_smmu_mmio(self):
        text = SOURCE.read_text()
        start = text.index('kern_return_t runStage20MemoryAudit')
        end = text.index('int readSmmuKit32')
        body = text[start:end]
        self.assertIn('yudi_smmu_memory_io_allocate(&memory, 36)', body)
        self.assertIn('yudi_gmu_memory_plan(', body)
        self.assertIn('yudi_gmu_memory_audit_declared(', body)
        self.assertIn('yudi_smmu_memory_read_descriptor', body)
        self.assertIn('yudi_smmu_memory_io_release(&memory)', body)
        for forbidden in ('mapWindow', 'read32', 'write32', 'ArmSmmu4KProgram',
                          'AttachStreams', 'yudi_gmu_start', 'yudi_gmu_prepare',
                          'yudi_hfi_', '0x03da0000'):
            self.assertNotIn(forbidden, body)
        io = (ROOT / 'scripts/yudi-gpu/yudi_smmu_memory_io.cpp').read_text()
        self.assertIn('kIOMemoryPhysicallyContiguous', io)
        self.assertIn('getPhysicalSegment', io)
        self.assertIn('kIOMemoryMapperNone', io)
        self.assertNotIn('ArmSmmu4KProgram', io)
        header = (ROOT / 'scripts/yudi-gpu/yudi_gmu_memory.h').read_text()
        self.assertIn('uint64_t physical', header)
        self.assertIn('YudiGmuMemoryAuditPlan', header)

    def test_stage21_is_one_shot_sid5_context_without_cm3_or_teardown(self):
        text = SOURCE.read_text()
        start = text.index('kern_return_t runStage21Context')
        end = text.index('kern_return_t runStage22FirmwareLoad', start)
        body = text[start:end]
        self.assertIn('yudi_smmu_context_gmu_quiescent(', body)
        self.assertIn('YUDI_GMU_CM3_SYSRESET', body)
        self.assertIn('YUDI_GMU_CM3_FW_INIT_RESULT', body)
        self.assertIn('YUDI_GMU_HFI_CTRL_STATUS', body)
        self.assertIn('yudi_smmu_audit_run(', body)
        self.assertIn('yudi_smmu_context_select(', body)
        self.assertIn('yudi_smmu_context_review_asid(', body)
        self.assertIn('yudi_smmu_memory_publish_tables(', body)
        self.assertIn('yudi_smmu_context_start(', body)
        self.assertIn('YUDI_SMMU_GMU_BANK', body)
        self.assertIn('YUDI_SMMU_GMU_ASID', body)
        self.assertIn('result.retain_resources', body)
        self.assertIn('memory.descriptor = nullptr', body)
        self.assertIn('smmu21_keep_cx', text)
        keep = text[text.index('if (smmu21_keep_cx)'):
                    text.index('} else if (stage == 4', text.index('if (smmu21_keep_cx)'))]
        self.assertIn('keeping CX ', keep)
        self.assertIn('uncollapsed', keep)
        for forbidden in ('yudi_gmu_start', 'yudi_gmu_prepare', 'load_firmware',
                          'yudi_hfi_', 'yudi_gx_enable', 'CM3_SYSRESET, 0',
                          'writeMmio8', 'writeMmio16'):
            self.assertNotIn(forbidden, body)

        module = (ROOT / 'scripts/yudi-gpu/yudi_smmu_context.c').read_text()
        header = (ROOT / 'scripts/yudi-gpu/yudi_smmu_context.h').read_text()
        self.assertIn('#define YUDI_SMMU_GMU_ACTLR 0x32bu', header)
        self.assertIn('#define YUDI_SMMU_GMU_BANK 2u', header)
        self.assertIn('YUDI_SMMU_CONTEXT_ACTLR_DELAY_US 100u', header)
        profile = json.loads((ROOT / 'scripts/data/yudi-gpu-hardware-profile.json').read_text())
        self.assertEqual(profile['smmu']['actlr'][2], 0x32b)
        self.assertEqual(profile['smmu']['actlr'][2], 811)
        self.assertIn('actlr_before', module)
        self.assertIn('actlr_after', module)
        self.assertIn('actlr_delayed', module)
        self.assertLess(module.index('YUDI_SMMU_CB_ACTLR, YUDI_SMMU_GMU_ACTLR'),
                        module.index('sync_asid(io, cb, asid'))
        self.assertLess(module.index('sync_asid(io, cb, asid'),
                        module.index('cb + YUDI_SMMU_CB_SCTLR, image.sctlr'))
        self.assertIn('ArmSmmu4KAttachStreams(', module)
        self.assertIn('out->retain_resources = 1', module)
        self.assertIn('out->keep_cx = 1', module)
        self.assertIn('yudi_smmu_context_review_asid(&out->fresh, asid)', module)

        memory_io = (ROOT / 'scripts/yudi-gpu/yudi_smmu_memory_io.cpp').read_text()
        publish = memory_io[memory_io.index('int yudi_smmu_memory_publish_range'):
                            memory_io.index('int yudi_smmu_memory_publish_tables')]
        self.assertIn('dc cvac', publish)
        self.assertIn('dsb sy', publish)

    def test_stage22_loads_only_after_attach_and_never_releases_cm3(self):
        text = SOURCE.read_text()
        start = text.index('kern_return_t runStage22FirmwareLoad')
        end = text.index('struct Stage23Mmio', start)
        body = text[start:end]
        self.assertIn('runStage21Context(', body)
        self.assertIn('yudi_gmu_load_firmware(', body)
        self.assertIn('yudi_gmu_load_prealloc', body)
        self.assertIn('yudi_gmu_load_block', body)
        self.assertIn('yudi_smmu_memory_publish_backing(', body)
        memory_io = (ROOT / 'scripts/yudi-gpu/yudi_smmu_memory_io.cpp').read_text()
        self.assertIn('int yudi_smmu_memory_publish_backing', memory_io)
        self.assertIn('int yudi_smmu_memory_publish_range', memory_io)
        self.assertIn('session.ready', body)
        self.assertIn('*keep_cx = true', body)
        self.assertNotIn('yudi_smmu_memory_io_release', body)
        stage21 = text[text.index('kern_return_t runStage21Context'):start]
        self.assertIn('session->ready = true', stage21)
        self.assertIn('if (result.retain_resources && !(session && session->ready))', stage21)
        self.assertIn('memory.descriptor = nullptr', stage21)
        self.assertIn('smmu22_keep_cx', text)
        for forbidden in ('yudi_gmu_start', 'status = yudi_gmu_prepare(',
                          'yudi_gmu_start_hfi', 'yudi_hfi_', 'yudi_gx_',
                          'CM3_SYSRESET, 0', 'HFI_CTRL_INIT, 1',
                          'GBIF_HALT', 'writeMmio8', 'writeMmio16'):
            self.assertNotIn(forbidden, body)

        module = (ROOT / 'scripts/yudi-gpu/yudi_gmu_load.c').read_text()
        header = (ROOT / 'scripts/yudi-gpu/yudi_gmu_load.h').read_text()
        self.assertIn('#define YUDI_GMU_LOAD_ITCM_START 0x1b400u', header)
        self.assertIn('#define YUDI_GMU_LOAD_DTCM_START 0x1c400u', header)
        self.assertIn('#define YUDI_GMU_LOAD_GMU_DWORD_BIAS 0x1a000u', header)
        self.assertIn('yudi_gmu_load_tcm_offset', header)
        self.assertIn('yudi_gmu_load_tcm_offset(reg, &offset)', text)
        self.assertIn('kGmuWindowBase, kGmuWindowSize, false', body)
        self.assertNotIn('YUDI_GMU_LOAD_AO_BASE', header)
        self.assertNotIn('YUDI_GMU_LOAD_AO_BASE', body)
        self.assertNotIn('YUDI_GMU_LOAD_TCM_UNRESOLVED', module)
        self.assertIn('YUDI_GMU_REGION_ITCM', module)
        self.assertIn('YUDI_GMU_REGION_DTCM', module)
        self.assertIn('io->read32', module)
        self.assertIn('unsigned verify_tcm;', header)
        self.assertNotIn('CM3_SYSRESET', module)
        self.assertNotIn('HFI_CTRL', module)

    def test_stage23_prepare_only_has_hfi_backing_and_cm3_write_gate(self):
        text = SOURCE.read_text()
        start = text.index('kern_return_t runStage23Prepare')
        end = text.index('kern_return_t runStage19SmmuAudit', start)
        body = text[start:end]
        self.assertIn('runStage22FirmwareLoad(cc_io, keep_cx, &session, &device)', body)
        self.assertIn('yudi_gmu_load_prepare_hfi_log(&load)', body)
        self.assertIn('kCxMiscBase, kCxMiscSize, false', body)
        self.assertIn('constexpr uint64_t kCxMiscBase = 0x03d9e000;', text)
        self.assertIn('constexpr uint64_t kCxMiscSize = 0x1000;', text)
        self.assertNotIn('constexpr uint64_t kCxMiscBase = 0x03d50000;', text)
        self.assertIn('yudi_gmu_prepare(device, &ops, &config, &result)', body)
        self.assertIn('config.chipid = 0x07030002u', body)
        self.assertIn('icc=unproven', body)
        self.assertIn('gcc.read(0x81010)', body)
        self.assertIn('gcc.read(0x81018)', body)
        self.assertNotIn('gcc.read(0x81014)', body)
        self.assertIn('cm3_reset == 1', body)
        self.assertIn('hfi_init == 0', body)
        for reg in ('YUDI_GMU_GENERAL_8', 'YUDI_GMU_GENERAL_9',
                    'YUDI_GMU_GENERAL_10'):
            self.assertIn(f'readPrepare23(&prepare_io, YUDI_GMU_WINDOW_GMU,\n                  {reg}, &general', body)
        self.assertNotIn('gmu.read(0x15730)', body)
        self.assertIn('*keep_cx = true', body)
        self.assertNotIn('yudi_gmu_start(', body)
        self.assertNotIn('yudi_gmu_start_hfi(', body)
        self.assertNotIn('yudi_gmu_hfi_init(', body)
        self.assertNotIn('yudi_smmu_memory_io_release', body)

        gate = (ROOT / 'scripts/yudi-gpu/yudi_gmu_platform.c').read_text()
        gate = gate[gate.index('yudi_gmu_platform_prepare_write_allowed'):
                    gate.index('yudi_gmu_platform_classify')]
        self.assertIn('YUDI_GMU_CM3_SYSRESET', gate)
        self.assertIn('YUDI_GMU_HFI_CTRL_INIT', gate)
        self.assertIn('return reg != YUDI_GMU_CM3_SYSRESET', gate)
        gmu_header = (ROOT / 'scripts/yudi-gpu/yudi_gmu.h').read_text()
        for reg, address in (('GENERAL_8', '0x1f9cd'),
                             ('GENERAL_9', '0x1f9ce'),
                             ('GENERAL_10', '0x1f9cf')):
            self.assertIn(f'YUDI_GMU_{reg} = {address}', gmu_header)
        self.assertNotIn('YUDI_GMU_GENERAL_8 = 0x1f5cd', gmu_header)
        self.assertNotIn('YUDI_GMU_GENERAL_9 = 0x1f5ce', gmu_header)
        self.assertNotIn('YUDI_GMU_GENERAL_10 = 0x1f5cf', gmu_header)
        general10_byte = (0x1f9cf - 0x1a000) * 4
        self.assertEqual(general10_byte, 0x1673c)
        self.assertNotEqual(general10_byte, 0x1573c)
        prepare = (ROOT / 'scripts/yudi-gpu/yudi_gmu.c').read_text()
        prepare = prepare[prepare.index('YudiGmuStatus yudi_gmu_prepare('):
                          prepare.index('YudiGmuStatus yudi_gmu_start(', prepare.index('YudiGmuStatus yudi_gmu_prepare('))]
        self.assertIn('YUDI_GMU_CM3_SYSRESET, &cm3_reset', prepare)
        self.assertIn('YUDI_GMU_GENERAL_9, &log_wptr_retention', prepare)
        self.assertIn('YUDI_GMU_WINDOW_CX_MISC, YUDI_GPU_CX_MISC_TCM_RET_CNTL, 1', prepare)
        self.assertIn('YUDI_GMU_WINDOW_GPU, YUDI_GPU_GBIF_HALT, 0', prepare)
        self.assertNotIn('YUDI_GMU_WINDOW_GMU, YUDI_GMU_CM3_SYSRESET, 0}', prepare)
        self.assertNotIn('YUDI_GMU_WINDOW_GMU, YUDI_GMU_HFI_CTRL_INIT, 1}', prepare)
        self.assertNotIn('yudi_gmu_irq', body)
        self.assertNotIn('icc_set_bw', body)

        loader = (ROOT / 'scripts/yudi-gpu/yudi_gmu_load.c').read_text()
        hfi = loader[loader.index('int yudi_gmu_load_prepare_hfi_log'):
                     loader.index('int yudi_gmu_load_prealloc')]
        self.assertIn('yudi_hfi_table_init', hfi)
        self.assertIn('YUDI_HFI_TABLE_BYTES', hfi)
        self.assertIn('YUDI_GMU_MEMORY_LOG_BYTES', hfi)
        self.assertIn('io->clean(io->clean_cookie, hfi_cpu, hfi_bytes)', hfi)
        self.assertIn('io->clean(io->clean_cookie, log_cpu, log_bytes)', hfi)

    def test_stage24_prereq_audit_is_read_only_and_separate_from_bringup(self):
        text = SOURCE.read_text()
        start = text.index('kern_return_t runStage24PrereqAudit')
        end = text.index('kern_return_t runStage19SmmuAudit', start)
        body = text[start:end]
        module = (ROOT / 'scripts/yudi-gpu/yudi_gmu_prereq.c').read_text()
        self.assertIn('return 0x0b290000ull;', module)
        self.assertIn('return 0x03d50000ull;', module)
        self.assertIn('return 0x03d68000ull;', module)
        self.assertIn('return 0x37000u;', module)
        self.assertIn('yudi_gmu_prereq_window_base(YUDI_GMU_PREREQ_WINDOW_PDC)', body)
        self.assertIn('yudi_gmu_prereq_window_base(YUDI_GMU_PREREQ_WINDOW_RSCC)', body)
        self.assertIn('yudi_gmu_prereq_window_base(YUDI_GMU_PREREQ_WINDOW_GMU_AO)', body)
        self.assertNotIn('yudi_gpu_ahb_enable(', body)
        self.assertIn('yudi_gpu_access_prerequisites(', body)
        self.assertIn('yudi_gmu_prereq_run(&io, &result)', body)
        self.assertIn('pdc_stock_match=%u', body)
        self.assertIn('rsc_config_match=%u', body)
        self.assertIn('rsc_ucode_match=%u', body)
        self.assertIn('ready_for_cm3=0 ready_for_hfi=0', body)
        for forbidden in ('->write', '.write(', 'write32',
                          'yudi_gmu_prepare(', 'yudi_gmu_start',
                          'runStage22FirmwareLoad', 'runStage21Context',
                          'icc_set_bw', 'mbox_send', 'qmp', 'ucode_write'):
            self.assertNotIn(forbidden, body)
        dispatch = text[text.index('if (stage == 24)'):text.index('if (stage == 17)', text.index('if (stage == 24)'))]
        self.assertIn('runStage24PrereqAudit', dispatch)
        self.assertNotIn('runStage23Prepare', dispatch)

        self.assertNotIn('write', module)
        self.assertNotIn('CM3_SYSRESET', module)
        self.assertNotIn('HFI_CTRL_INIT', module)
        for word in ('0xeaaae5a0', '0xe1a1ebab', '0xa2e0a581',
                     '0xecac82e2', '0x0020edad'):
            self.assertIn(word, module)

    def test_stage25_icc_provider_bcm_and_rsc_audit_is_read_only(self):
        text = SOURCE.read_text()
        start = text.index('kern_return_t runStage25IccAudit')
        end = text.index('kern_return_t runStage19SmmuAudit', start)
        body = text[start:end]
        module = (ROOT / 'scripts/yudi-gpu/yudi_icc.c').read_text()
        header = (ROOT / 'scripts/yudi-gpu/yudi_icc.h').read_text()
        self.assertIn('YUDI_ICC_GEM_NOC_BASE = 0x19100000', header)
        self.assertIn('YUDI_ICC_DEFAULT_IB_KBPS = 781250u', header)
        self.assertNotIn('yudi_icc_bind_cmd_db(&path, &db)', body)
        self.assertIn('yudi_icc_calculate_contributions(&path)', body)
        self.assertIn('yudi_icc_bind_one(&path, &db, i, &bind_results[i])', body)
        self.assertIn('lookup_rc=%d bind_rc=%d', body)
        self.assertIn('name_raw=', body)
        self.assertIn('unit/width/vcd/contributions/data unavailable', body)
        self.assertIn('yudi_icc_read_tcs_snapshot(&rsc_io, tcs, &s)', body)
        self.assertIn('0x20008, 0x60008', body)
        self.assertIn('aggregate_unknown=1 absolute_commit_allowed=0 rpmh_writes=0', body)
        self.assertNotIn('mc_map', body)
        self.assertNotIn('YUDI_ICC_MC_VIRT_BASE', header)
        for forbidden in ('yudi_icc_send_batch', 'ops->ddr_commit',
                          'yudi_gmu_start(', '->write',
                          'writeMmio', 'yudi_rsc_send_single', 'yudi_cx_',
                          'yudi_gmu_start', 'start_hfi', 'CM3_SYSRESET',
                          'HFI_CTRL_INIT', 'mbox_send'):
            self.assertNotIn(forbidden, body)
        self.assertIn('MASTER_GFX3D(21)', header)
        self.assertIn('SLAVE_EBI1(512)', header)
        self.assertIn('0x50004, 565, 4, 16', module)
        self.assertIn('0x50000, 512, 4, 4', module)
        self.assertIn('0x50058, 512, 4, 4, 8', module)
        self.assertIn('YUDI_ICC_POLL_COUNT = 100000', header)
        self.assertIn('YUDI_ICC_POLL_US = 100', header)
        self.assertIn('return -5;', module)

        dispatch = text[text.index('if (stage == 25)'):text.index('if (stage == 18)', text.index('if (stage == 25)'))]
        self.assertIn('return runStage25IccAudit();', dispatch)
        self.assertNotIn('yudi_rsc_find_active_tcs', dispatch)

    def test_stage26_is_read_only_full_tcs_history_without_echo(self):
        text = SOURCE.read_text()
        start = text.index('kern_return_t runStage26RscHistoryAudit')
        end = text.index('kern_return_t runStage19SmmuAudit', start)
        body = text[start:end]
        self.assertIn('yudi_icc_rsc_config_parse(cells, 10, 2, hw_config', body)
        self.assertIn('yudi_icc_read_tcs_snapshot_n(&io, tcs, &s)', body)
        self.assertIn('cfg_rc ? 0 : cfg.total_tcs', body)
        self.assertIn('++tcs_read;', body)
        self.assertIn('cfg_rc ? "skipped" : (failures ? "partial" : "done")', body)
        self.assertIn('scan=%s tcs_read=%u', body)
        self.assertIn('echo_eligible=0 rpmh_writes=0', body)
        for forbidden in ('yudi_icc_send_batch', 'yudi_rsc_send_single',
                          'writeMmio', '->write', 'yudi_gmu_start',
                          'ddr_commit(', 'CM3_SYSRESET', 'HFI_CTRL_INIT'):
            self.assertNotIn(forbidden, body)
        dispatch = text[text.index('if (stage == 26)'):text.index('if (stage == 25)', text.index('if (stage == 26)'))]
        self.assertIn('return runStage26RscHistoryAudit();', dispatch)

    def test_stage28_is_read_only_aux_and_active_tcs_series(self):
        text = SOURCE.read_text()
        start = text.index('kern_return_t runStage28AuxAndTcsSeries')
        end = text.index('kern_return_t runStage26RscHistoryAudit', start)
        body = text[start:end]
        expected = ['CE0', 'MM0', 'MM1', 'QUP0', 'QUP1', 'QUP2',
                    'SH1', 'SN0', 'SN1', 'SN2']
        self.assertEqual(re.findall(r'"([A-Z0-9]+)"', body[body.index('kAuxNames'):
                                                           body.index('};', body.index('kAuxNames'))]),
                         expected)
        self.assertIn('yudi_cmd_db_lookup(&db, kAuxNames[i], &entry)', body)
        self.assertIn('yudi_icc_bcm_aux_decode(entry.aux, entry.aux_bytes, &aux)', body)
        self.assertIn('yudi_icc_read_tcs_snapshot_n(&io, tcs, &current)', body)
        self.assertIn('yudi_icc_tcs_cmd_equal(&previous[tcs], &current, slot)', body)
        self.assertIn('control_changes', body)
        self.assertIn('rsc28 tcs-state sample=%u tcs=%u', body)
        self.assertIn('++sample_read_failures;', body)
        self.assertIn('read_failures=%u cumulative_read_failures=%u', body)
        self.assertIn('sample_read_failures, read_failures', body)
        self.assertIn('for (unsigned sample = 0; sample < 12; ++sample)', body)
        self.assertIn('IOSleep(100)', body)
        self.assertIn('sample=%u tcs=%u slot=%u', body)
        self.assertIn('scan=done samples=12 tcs=3', body)
        self.assertIn('echo_eligible=0 rpmh_writes=0', body)
        self.assertNotIn('io.write =', body)
        for forbidden in ('yudi_icc_send_batch', 'yudi_rsc_send_single',
                          'writeMmio', '->write', 'IRQ_CLEAR',
                          'rsc_io.write', 'yudi_rsc_write',
                          'yudi_gmu_start', 'CM3_SYSRESET', 'HFI_CTRL_INIT'):
            self.assertNotIn(forbidden, body)
        dispatch = text[text.index('if (stage == 28)'):
                        text.index('if (stage == 26)', text.index('if (stage == 28)'))]
        self.assertIn('return runStage28AuxAndTcsSeries();', dispatch)
        self.assertIn('if (stage == 29)', text)
        self.assertIn('stage > 30', text)

    def test_stage29_reads_all_apps_aux_and_full_drv2_without_writes(self):
        text = SOURCE.read_text()
        start = text.index('kern_return_t runStage29FullIccEvidence')
        end = text.index('kern_return_t runStage26RscHistoryAudit', start)
        body = text[start:end]
        expected = ['ACV', 'CE0', 'CN0', 'CO0', 'MC0', 'MM0', 'MM1',
                    'QUP0', 'QUP1', 'QUP2', 'SH0', 'SH1', 'SN0', 'SN1',
                    'SN2', 'SN3', 'SN4', 'SN7']
        self.assertEqual(re.findall(r'"([A-Z0-9]+)"',
                                     body[body.index('kAuxNames'):
                                          body.index('};', body.index('kAuxNames'))]),
                         expected)
        self.assertIn('yudi_icc_rsc_config_parse(cells, 10, 2, hw_config, &cfg)', body)
        self.assertIn('limit = cfg_rc ? 0 : cfg.total_tcs', body)
        self.assertIn('tcs < limit && tcs < 16', body)
        self.assertIn('read_sequence', body)
        self.assertIn('ownership=unknown', body)
        self.assertIn('client_requests=not_available_in_xnu_provider_model', body)
        for forbidden in ('writeMmio', '->write', 'IRQ_CLEAR',
                          'yudi_rsc_send', 'yudi_icc_send_batch',
                          'CM3_SYSRESET', 'HFI_CTRL_INIT'):
            self.assertNotIn(forbidden, body)
        self.assertIn('if (stage == 29)\n        return runStage29FullIccEvidence();', text)
        self.assertIn('stage > 30', text)

    def test_stage30_is_readonly_session_sampler(self):
        text = SOURCE.read_text()
        adapter = (ROOT / 'scripts/yudi-gpu/yudi_icc_sampler_xnu.cpp').read_text()
        self.assertIn('bootsessionuuid_string', adapter)
        self.assertIn('yudi_session_id_parse', adapter)
        self.assertIn('kIOMapReadOnly', adapter)
        self.assertIn('mach_absolute_time', adapter)
        self.assertIn('absolutetime_to_nanoseconds', adapter)
        self.assertIn('yudi_icc_sampler_round', adapter)
        self.assertIn('"kind":"run"', adapter)
        self.assertIn('"kind":"summary"', adapter)
        self.assertIn('"commit_eligible":0', adapter)
        self.assertIn('"send_allowed":0', adapter)
        self.assertNotIn('->write', adapter)
        self.assertNotIn('writeMmio', adapter)
        self.assertNotIn('yudi_icc_send_batch', adapter)
        self.assertNotIn('yudi_rsc_send', adapter)
        self.assertNotIn('IRQ_CLEAR', adapter)
        self.assertNotIn('yudi_pl_', adapter)
        self.assertNotIn('yudi_provider_ledger', adapter)
        self.assertIn('if (stage == 30)', text)
        self.assertIn('const int sample_rc = yudi_icc_sampling_run(include_display);', text)
        self.assertIn('return sample_rc == 0 ? KERN_SUCCESS : KERN_FAILURE;', text)
        self.assertLess(text.index('if (stage == 30)'),
                        text.index('if (stage == 29)'))

    def test_stage40_is_independent_apps_census_without_writes(self):
        text = SOURCE.read_text()
        adapter = (ROOT / 'scripts/yudi-gpu/yudi_icc_census_xnu.cpp').read_text()
        core = (ROOT / 'scripts/yudi-gpu/yudi_icc_census_probe.c').read_text()
        self.assertIn('if (stage == 40)', text)
        self.assertIn('yudi_icc_census_run()', text)
        self.assertLess(text.index('if (stage == 40)'),
                        text.index('if (stage == 29)'))
        self.assertIn('YUDI_ICC_CENSUS_DOMAIN', adapter)
        self.assertIn('kIOMapReadOnly', adapter)
        self.assertNotIn('yudi_icc_sampling_run', adapter)
        self.assertNotIn('0xaf20000', adapter)
        for forbidden in ('send_batch', 'yudi_icc_commit_run', 'CM3_SYSRESET',
                          'HFI_CTRL_INIT', 'IRQ_CLEAR', 'YUDI_RSC_IRQ_CLEAR',
                          '->write', '.write_reg ='):
            self.assertNotIn(forbidden, core)
        self.assertNotIn('write_reg', (ROOT / 'scripts/yudi-gpu/yudi_icc_census_probe.h').read_text())

    def test_builder_and_host_tests_include_gate_module(self):
        builder = (ROOT / 'scripts/build-yudi-gpu-clock-probe.py').read_text()
        host = (ROOT / 'scripts/yudi-gpu/run-host-tests.sh').read_text()
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_gpu_clock.c'", builder)
        self.assertIn("'boot_arg': 'yudi-gpuclk=1..26,28,29,30,40; 27 is offline-only; 30 is apps-only unless yudi-icc-display=1; 40=apps-only read-only yudi-icc-census-v1'", builder)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_gmu_prereq.c'", builder)
        self.assertIn('test_yudi_gmu_prereq.c', host)
        self.assertIn('arm64/yudi_gmu_prereq.o', host)
        self.assertIn('test_yudi_icc.c', host)
        self.assertIn('arm64/yudi_icc.o', host)
        self.assertIn('test_yudi_voter_model.c', host)
        self.assertIn('yudi_voter_model.c', host)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_icc.c'", builder)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_gmu_load.c'", builder)
        self.assertIn('test_yudi_gmu_load.c', host)
        self.assertIn('arm64/yudi_gmu_load.o', host)
        self.assertIn('stage8 same prerequisite', builder)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_gmu_memory.c'", builder)
        self.assertIn("UNIXNU / 'kits/ArmSmmu4K/ArmSmmu4K.c'", builder)
        self.assertIn("UNIXNU / 'kits/AdrenoFirmware/AdrenoFirmware.c'", builder)
        self.assertIn('build_firmware_object()', builder)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_gpu_access.c'", builder)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_gpu_a1.c'", builder)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_gpu_rcg.c'", builder)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_gpu_measure.c'", builder)
        self.assertIn('test_yudi_gpu_clock.c', host)
        self.assertIn('yudi_gpu_clock.c', host)
        self.assertIn('arm64/yudi_gpu_clock.o', host)
        self.assertIn('test_yudi_gpu_a1.c', host)
        self.assertIn('arm64/yudi_gpu_a1.o', host)
        self.assertIn('test_yudi_gx.c', host)
        self.assertIn('yudi_gx.c', host)
        self.assertIn('arm64/yudi_gx.o', host)
        self.assertIn('test_yudi_hfi.c', host)
        self.assertIn('yudi_hfi.c', host)
        self.assertIn('arm64/yudi_hfi.o', host)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_gpu_branch_probe.c'", builder)
        self.assertIn('test_yudi_gpu_branch_probe.c', host)
        self.assertIn('arm64/yudi_gpu_branch_probe.o', host)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_gpu_rcg_probe.c'", builder)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_gpu_ahb_variant.c'", builder)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_gmu_platform.c'", builder)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_gmu_audit.c'", builder)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_hfi.c'", builder)
        self.assertIn('test_yudi_gpu_rcg_probe.c', host)
        self.assertIn('test_yudi_gpu_ahb_variant.c', host)
        self.assertIn('test_yudi_gmu_platform.c', host)
        self.assertIn('yudi_gmu_platform.c', host)
        self.assertIn('yudi_gmu_audit.c', host)
        self.assertIn('arm64/yudi_gpu_rcg_probe.o', host)
        self.assertIn('arm64/yudi_gpu_ahb_variant.o', host)
        self.assertIn('arm64/yudi_gmu_platform.o', host)
        self.assertIn('arm64/yudi_gmu_audit.o', host)
        self.assertIn('test_yudi_gmu_memory.c', host)
        self.assertIn('yudi_gmu_memory.c', host)
        self.assertIn('arm64/yudi_gmu_memory.o', host)
        self.assertIn('ArmSmmu4K.c', host)
        self.assertIn('arm64/ArmSmmu4K.o', host)
        self.assertIn('test_yudi_smmu_audit.c', host)
        self.assertIn('yudi_smmu_audit.c', host)
        self.assertIn('arm64/yudi_smmu_audit.o', host)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_smmu_audit.c'", builder)
        self.assertIn("ROOT / 'scripts/yudi-gpu/yudi_smmu_context.c'", builder)
        self.assertIn("UNIXNU / 'kits/ArmSmmu4K/ArmSmmu4KStreams.c'", builder)
        self.assertIn('test_yudi_smmu_context.c', host)
        self.assertIn('yudi_smmu_context.c', host)
        self.assertIn('arm64/yudi_smmu_context.o', host)
        self.assertIn('arm64/ArmSmmu4KStreams.o', host)
        for name in ('yudi_icc_commit.c', 'yudi_icc_commit_gmu.c', 'yudi_icc_txn.c',
                     'yudi_provider_ledger.c', 'yudi_voter_model.c',
                     'yudi_icc_evidence.c'):
            self.assertIn(f"ROOT / 'scripts/yudi-gpu/{name}'", builder)
        self.assertNotIn("ROOT / 'scripts/yudi-gpu/yudi_session_id.c'",
                          builder[builder.index('yudi_icc_commit.c'):])

    def test_icc_link_anchor_toggle_is_exact_and_restorable(self):
        builder = ROOT / 'scripts/build-yudi-gpu-clock-probe.py'
        original = ('CONFIG_XNU_EXTRA_LD_ARCHIVES="-Wl,-force_load,{tree}/build/'
                    'libExisting.a"\n')
        with tempfile.TemporaryDirectory() as temporary:
            config = Path(temporary) / '.config'
            config.write_text(original)
            common = [sys.executable, str(builder), '--config', str(config)]
            enabled = subprocess.run(common + ['--enable-icc-link-anchors'],
                                     capture_output=True, text=True)
            self.assertEqual(enabled.returncode, 0, enabled.stderr)
            enabled_text = config.read_text()
            self.assertIn('-Wl,-u,_yudi_icc_commit_run', enabled_text)
            self.assertIn('-Wl,-u,_yudi_icc_commit_ddr', enabled_text)
            self.assertIn('-Wl,-u,_yudi_pl_observe_commit', enabled_text)
            self.assertIn('-Wl,-u,_yudi_vm_batch', enabled_text)
            self.assertIn('no runtime ICC transport', enabled.stdout)
            disabled = subprocess.run(common + ['--disable-icc-link-anchors'],
                                       capture_output=True, text=True)
            self.assertEqual(disabled.returncode, 0, disabled.stderr)
            self.assertEqual(config.read_text(), original)
            repeated = subprocess.run(common + ['--disable-icc-link-anchors'],
                                      capture_output=True, text=True)
            self.assertEqual(repeated.returncode, 0, repeated.stderr)
            self.assertEqual(config.read_text(), original)
            exclusive = subprocess.run(common + ['--enable-icc-link-anchors',
                                                 '--disable-icc-link-anchors'],
                                       capture_output=True, text=True)
            self.assertNotEqual(exclusive.returncode, 0)
            self.assertEqual(config.read_text(), original)

    def test_default_off_and_weak_hook(self):
        board = tomllib.loads(BOARD.read_text())
        self.assertIn('build-yudi-gpu-clock-probe.py', board['kernel']['archives'])
        self.assertNotIn('yudi-gpuclk=', ' '.join(board['payload']['kernel_args']))
        text = DISPLAY.read_text()
        self.assertIn('__attribute__((weak)) kern_return_t yudi_gpuclk_probe(void)', text)
        start = text.index('static void yudiGpuClockStart(void)')
        body = text[start:text.index('\n}', start)]
        self.assertIn('bootArgUnsigned("yudi-gpuclk"', body)
        self.assertIn('kernel_thread_start(yudi_gpu_clock_thread', body)


if __name__ == '__main__':
    unittest.main(verbosity=2)
