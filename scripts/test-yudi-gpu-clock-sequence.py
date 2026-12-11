#!/usr/bin/env python3
"""Offline checks for the yudi GMU/GPUCC/GCC/GX clock-reset matrix.

These tests never map MMIO, build a kernel image or access a device. They pin
facts from the fixed yudi source and extracted runtime FDT so a later candidate
cannot silently substitute A740 values or confuse request/actual rates.
"""
from __future__ import annotations

import importlib.util
import json
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MATRIX = ROOT / 'scripts/data/yudi-gpu-clock-reset-matrix.json'
CHECKER = ROOT / 'scripts/check-yudi-gpu-clock-sequence.py'
PROFILE = ROOT / 'scripts/data/yudi-gpu-hardware-profile.json'
SPEC = importlib.util.spec_from_file_location('yudi_clock_checker', CHECKER)
checker = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(checker)


class ClockSequenceTests(unittest.TestCase):
    def setUp(self):
        self.assertTrue(CHECKER.is_file(), 'offline sequence checker missing')
        self.assertTrue(MATRIX.is_file(), 'clock/reset matrix missing')
        self.data = json.loads(MATRIX.read_text())

    def test_gmu_clock_ids_match_stock_fdt_and_bindings(self):
        clocks = self.data['gmu_bulk_clocks']
        self.assertEqual({name: item['controller'] for name, item in clocks.items()}, {
            'gmu_clk': 'gpucc', 'cxo_clk': 'gpucc', 'axi_clk': 'gcc',
            'memnoc_clk': 'gcc', 'ahb_clk': 'gpucc', 'hub_clk': 'gpucc',
            'apb_pclk': 'aoss_qmp',
        })
        self.assertEqual({name: item['id'] for name, item in clocks.items()}, {
            'gmu_clk': 4, 'cxo_clk': 7, 'axi_clk': 25, 'memnoc_clk': 45,
            'ahb_clk': 0, 'hub_clk': 22, 'apb_pclk': None,
        })
        expected_offsets = {
            'gmu_clk': (0x9318, 0x913c), 'cxo_clk': (0x9010, 0x9144),
            'ahb_clk': (None, 0x911c), 'hub_clk': (0x93ec, 0x9148),
        }
        for name, (rcg, branch) in expected_offsets.items():
            self.assertEqual(clocks[name]['rcg_offset'], rcg, name)
            self.assertEqual(clocks[name]['branch_offset'], branch, name)
            self.assertNotIn('offset', clocks[name],
                             f'{name}: ambiguous generic offset must not remain')
        self.assertEqual(clocks['axi_clk']['branch'], 'gcc_ddrss_gpu_axi_clk')
        self.assertEqual(clocks['memnoc_clk']['branch'], 'gcc_gpu_memnoc_gfx_clk')
        self.assertEqual(clocks['apb_pclk']['fdt_cell_count'], 1)
        self.assertFalse(clocks['apb_pclk']['enabled_when_qdss_stm_disabled'])

    def test_gpucc_offsets_and_actual_rate_encoding(self):
        gmu = self.data['gpucc_rcg']['gmu']
        hub = self.data['gpucc_rcg']['hub']
        self.assertEqual((gmu['cmd'], gmu['cfg'], gmu['mnd_width']),
                         (0x9318, 0x931c, 0))
        self.assertEqual((hub['cmd'], hub['cfg'], hub['mnd_width']),
                         (0x93ec, 0x93f0, 0))
        self.assertEqual(gmu['default_first_rate_hz'], 200_000_000)
        self.assertEqual(hub['requested_rate_hz'], 150_000_000)
        self.assertEqual(hub['selected_rate_hz'], 150_000_000)
        self.assertIsNone(hub.get('a740_200mhz_claim'))
        for rcg, pre_div in ((gmu, 2), (hub, 3)):
            row = next(row for row in rcg['freq_table']
                       if row['freq_hz'] == rcg['selected_rate_hz'])
            self.assertEqual(row['src'], 'P_GPLL0_OUT_MAIN_DIV')
            self.assertEqual(row['pre_div_raw'], pre_div)
            self.assertEqual(row['src_sel'], 6)
            self.assertEqual(row['cfg_value'],
                             (pre_div << 0) | (6 << 8) | (1 << 20))
        self.assertEqual(self.data['gpucc_rcg']['hub_cx_div']['offset'], 0x942c)
        self.assertEqual(self.data['gpucc_rcg']['hub_ahb_div']['offset'], 0x9430)
        self.assertEqual(self.data['gpucc_rcg']['hub_cx_int_branch'], 0x9148)
        self.assertEqual(self.data['gpucc_rcg']['hub_aon_branch'], 0x93e8)

    def test_gcc_offsets_and_halt_types_are_exact(self):
        gcc = self.data['gcc_branches']
        self.assertEqual(gcc['gcc_ddrss_gpu_axi'], {
            'offset': 0x81154, 'mask': 1, 'halt_check': 'BRANCH_HALT_SKIP',
        })
        self.assertEqual(gcc['gcc_gpu_memnoc_gfx'], {
            'offset': 0x81010, 'mask': 1, 'halt_check': 'BRANCH_HALT_VOTED',
        })
        self.assertEqual(gcc['gcc_gpu_snoc_dvm_gfx'], {
            'offset': 0x81018, 'mask': 1, 'halt_check': 'BRANCH_HALT_DELAY',
        })
        self.assertEqual(gcc['gcc_gpu_cfg_ahb']['offset'], 0x81004)
        self.assertNotEqual(gcc['gcc_gpu_cfg_ahb']['offset'],
                            self.data['gmu_bulk_clocks']['ahb_clk']['branch_offset'])

    def test_gpll0_parent_chain_and_safe_cxo_rules(self):
        parent = self.data['gpll0_parent']
        self.assertEqual(parent['pll_offset'], 0x0)
        self.assertEqual(parent['l_val_offset'], 0x10)
        self.assertEqual(parent['alpha_offset'], 0x14)
        self.assertEqual(parent['postdiv_shift'], 10)
        self.assertEqual(parent['postdiv_table'], [{'raw': 1, 'div': 2}])
        self.assertEqual(parent['gpu_main_branch'], {'offset': 0x62000, 'bit': 15})
        self.assertEqual(parent['gpu_div_branch'], {'offset': 0x62000, 'bit': 16})
        self.assertIsNone(parent['measured_rate_hz'])
        self.assertFalse(parent['xnu_may_program_pll'])
        self.assertIn('no set_rate', parent['fixed_ops'])
        self.assertEqual(parent['opmode_offset'], 0x4)
        self.assertEqual(parent['enable_vote']['reg'], 0x62018)
        self.assertEqual(parent['enable_vote']['bit'], 0)
        self.assertEqual(parent['fsm_vote_run']['user_ctl_bit'], 25)
        self.assertEqual(parent['lock_bit'], 31)
        self.assertIn('OPMODE bit0 RUN', parent['pll_enabled_check'])
        self.assertIn('BRANCH_HALT_DELAY', parent['branch_semantics'])
        self.assertEqual(
            parent['parent_selection']['gpu_cc_parent_map_1']['div'],
            {'src_sel': 6, 'fw_name': 'gpll0_out_main_div'})
        self.assertEqual(parent['rcg_math']['gmu'],
                         {'pre_div_raw': 2, 'divisor': 1.5,
                          'target_hz': 200_000_000})
        self.assertEqual(parent['rcg_math']['hub'],
                         {'pre_div_raw': 3, 'divisor': 2.0,
                          'target_hz': 150_000_000})
        self.assertEqual(parent['expected_600m_chain']['out_even_hz'], 300_000_000)
        self.assertEqual(parent['expected_600m_chain']['gmu_hz'], 200_000_000)
        self.assertEqual(parent['expected_600m_chain']['hub_hz'], 150_000_000)
        self.assertTrue(parent['expected_600m_chain']['not_measured'])
        self.assertEqual(parent['root_en_poll']['polls'], 500)
        self.assertTrue(any('bit16' in item for item in parent['a1_gate']))
        self.assertTrue(any('bit25' in item for item in parent['a1_gate']))
        self.assertTrue(any('parent_rate_not_nominal' in item
                            for item in parent['a1_gate']))
        safe = self.data['rcg_safe_config']
        self.assertTrue(safe['gmu_hub_xo_enable_safe_config'])
        self.assertEqual(safe['cxo_cfg'], {
            'src_sel': 0, 'pre_div_raw': 1, 'hw_clk_ctrl': 1,
            'cfg_field': 0x00100001, 'not_cfg_field': 0x00100101,
        })
        self.assertEqual(safe['gmu_cfg_field'], 0x00100602)
        self.assertEqual(safe['hub_cfg_field'], 0x00100603)
        self.assertEqual(safe['bulk_order']['fdt_clock_names'], [
            'gmu_clk', 'cxo_clk', 'axi_clk', 'memnoc_clk',
            'ahb_clk', 'hub_clk', 'apb_pclk',
        ])
        self.assertIsNone(safe['bulk_order']['apb_pclk_when_qdss_stm_disabled'])
        self.assertIn('set_rate(gmu200)', safe['gmu_enable_sequence'])
        self.assertIn('set_rate caches', safe['unprepared_behavior'])
        self.assertNotIn('HUB lowest 150', safe['hub_disable_warning'])
        for path in ('drivers/clk/qcom/clk-rcg2.c', 'drivers/clk/clk-bulk.c',
                     'drivers/clk/qcom/clk-alpha-pll.c'):
            self.assertIn(path, self.data['source_sha256'])

    def test_c_function_extraction_does_not_use_unrelated_loop(self):
        source = '''
int clk_bulk_enable(int num_clks, const struct clk_bulk_data *clks)
{
    return 0;
}
void unrelated(void)
{
    for (i = 0; i < num_clks; i++)
        clk_enable(clks[i].clk);
}
'''
        body = checker.c_function_body(source, 'clk_bulk_enable')
        self.assertIn('return 0;', body)
        self.assertNotIn('for (i = 0; i < num_clks; i++)', body)
        self.assertNotIn('unrelated', body)
        with self.assertRaises(ValueError):
            checker.c_function_body(source, 'missing_function')

    def test_gx_sequence_has_exact_reset_domain_and_parent(self):
        gx = self.data['gx_power_sequence']
        self.assertEqual(gx['gdscr'], 0x905c)
        self.assertEqual(gx['poll']['offset'], 0x905c)
        self.assertEqual(gx['poll']['bit'], 31)
        self.assertEqual(gx['poll']['timeout_us'], 500)
        self.assertEqual(gx['poll']['post_timeout_settle_us'], 500)
        self.assertFalse(gx['poll']['second_poll'])
        self.assertEqual(gx['sw_reset_bcrs'], [
            {'offset': 0x9058, 'bit': 0},
            {'offset': 0x9358, 'bit': 0},
            {'offset': 0x958c, 'bit': 0},
        ])
        self.assertEqual(gx['domain']['offset'], 0x9504)
        self.assertEqual(gx['domain']['gmem_reset_bit'], 4)
        self.assertEqual(gx['domain']['clamp_io_bit'], 0)
        self.assertGreaterEqual(gx['reset_assert_delay_us'], 1)
        self.assertEqual(gx['parent']['resource'], 'mxc.lvl')
        self.assertEqual(gx['parent']['rail'], 'pm8350c_s2_gfx_voter_level')
        self.assertEqual(gx['parent']['upstream_resource'], 'gfx.lvl')
        self.assertNotEqual(gx['parent']['resource'], 'cx.lvl')

    def test_sequence_distinguishes_framework_and_direct_mmio(self):
        steps = self.data['first_boot_order']
        ids = [step['id'] for step in steps]
        self.assertEqual(ids, sorted(ids, key=lambda i: next(s['order'] for s in steps if s['id'] == i)))
        by_id = {step['id']: step for step in steps}
        self.assertEqual(by_id['cx_regulator']['owner'], 'regulator/RPMh provider')
        self.assertEqual(by_id['gmu_set_rates']['owner'], 'Linux clock provider')
        self.assertEqual(by_id['gmu_bulk_enable']['owner'], 'Linux clock provider')
        self.assertNotIn('gx_regulator', by_id,
                         'CPU GX regulator sequence is not part of gen7_gmu_first_boot')
        self.assertLess(by_id['cm3_sysreset']['order'], by_id['iommu_start']['order'])
        self.assertEqual(by_id['cm3_sysreset']['owner'], 'GMU register after GMU mapping')
        self.assertNotEqual(by_id['cm3_sysreset']['offset'], 0x9314)
        self.assertFalse(by_id['cm3_sysreset']['may_execute_before_gmu_mapping'])
        self.assertIn('gmu_core_gpmu_isenabled',
                      self.data['power_path_distinctions']['generic_kgsl_non_gmu'])
        iommu = self.data['iommu_clock_bulk']
        self.assertEqual(iommu['candidate_names_count'], 10)
        self.assertEqual(iommu['stock_fdt_references_count'], 6)
        self.assertEqual(iommu['acquisition'],
                         'for each of 10 names, devm_clk_get; errors are skipped; num_clks counts only successfully obtained clocks')
        self.assertNotEqual(iommu['runtime_enabled_count'], 6)
        self.assertIsNone(iommu['runtime_enabled_count'])
        missing = set(self.data['xnu_missing_backends'])
        self.assertTrue({'RPMh ARC/regulator', 'Linux clock/RCG provider',
                         'ICC paths', 'GMU/AO/RSCC mapping', 'IOMMU domains'} <= missing)

    def test_stock_binary_crosscheck_is_recorded(self):
        binary = self.data['stock_binary_crosscheck']
        self.assertEqual(binary['gmu_200m_row'], {'src_index': 2, 'pre_div_raw': 2})
        self.assertEqual(binary['hub_150m_row'], {'src_index': 2, 'pre_div_raw': 3})
        self.assertEqual(binary['gmu_parents'][-1], [2, 6])
        self.assertEqual(binary['hub_parents'][-1], [2, 6])
        self.assertEqual(binary['parent_map_struct_size_bytes'], 2)
        self.assertEqual(len(binary['sha256']), 64)

    def test_no_candidate_or_device_execution_is_claimed(self):
        self.assertFalse(self.data['hardware_tested'])
        self.assertFalse(self.data['xnu_backend_integrated'])
        self.assertFalse(self.data['gmU_firmware_loaded'] if 'gmU_firmware_loaded' in self.data
                         else self.data['gmu_firmware_loaded'])
        ops = self.data['device_operations']
        self.assertIn('stage3b', ops)
        self.assertIn('no clock writes', ops)
        observed = self.data['read_only_stage3b']
        self.assertEqual(observed['session'], '55EC11C7-A0A9-4A50-BFF3-7770CB35D913')
        self.assertEqual(observed['probe_end_rc'], 0)
        self.assertFalse(observed['gpu_gpll0_div_request'])
        self.assertEqual(observed['gpucc_ahb_0x911c'], 0)
        self.assertTrue(observed['gpucc_pll0_all_zero'])
        profile = json.loads(PROFILE.read_text())
        self.assertIn('qcom,adreno-gpu-gen7-4-0', profile['gpu']['compatible'])


if __name__ == '__main__':
    unittest.main(verbosity=2)
