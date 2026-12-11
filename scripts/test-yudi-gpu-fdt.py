#!/usr/bin/env python3
import importlib.util
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / 'scripts/check-yudi-gpu-fdt.py'
SPEC = importlib.util.spec_from_file_location('yudi_gpu_fdt', TOOL)
gpu = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = gpu
SPEC.loader.exec_module(gpu)

DTS = ROOT / 'logs/yudi-dram-20261203/runtime.dts'


class YudiGpuFdtTests(unittest.TestCase):
    def test_stock_fdt_yields_exact_gpu_profile(self):
        report = gpu.audit_file(DTS)
        self.assertEqual(report['gpu']['model'], 'Adreno730v3')
        self.assertEqual(report['gpu']['chip_id'], '0x07030002')
        self.assertEqual(report['gpu']['windows']['kgsl_3d0_reg_memory'],
                         {'base': '0x03d00000', 'size': 0x40000})
        self.assertEqual(report['gpu']['interrupts']['kgsl_3d0_irq'], 300)
        self.assertEqual(report['gpu']['initial_pwrlevel'], 11)
        self.assertEqual(len(report['gpu']['power_levels']), 13)
        self.assertEqual(report['gpu']['power_levels'][11], {
            'index': 11, 'gpu_freq_hz': 0x10fcc140, 'level': 0x38,
            'cx_level': 0x40, 'bus_min': 1, 'bus_max': 5,
            'acd_level': 0xc02c5ffd})
        self.assertEqual(report['gpu']['bus_table_ddr'][0], 0)
        self.assertEqual(report['gpu']['bus_table_ddr'][1], 0xbebc2)
        self.assertEqual(report['gpu']['bus_table_ddr'][-1], 0xc7acf1)
        default_level = report['gpu']['initial_pwrlevel']
        bus_index = report['gpu']['power_levels'][default_level]['bus_min']
        self.assertEqual(bus_index, 1)
        self.assertEqual(report['gpu']['bus_table_ddr'][bus_index], 781250)
        self.assertEqual(report['gpu']['interconnects'],
                         [0x49, 0x15, 0x46, 0x200])
        self.assertEqual(report['gmu']['windows']['gmu'],
                         {'base': '0x03d68000', 'size': 0x37000})
        self.assertEqual(report['gmu']['windows']['gmu_pdc'],
                         {'base': '0x0b290000', 'size': 0x10000})
        self.assertEqual(report['gmu']['interrupts'], {'hfi': 304, 'gmu': 305})
        self.assertEqual(report['gmu']['clocks']['gmu_clk'], [0x28, 4])
        self.assertEqual(report['gmu']['clocks']['cxo_clk'], [0x28, 7])
        self.assertEqual(report['gmu']['clocks']['ahb_clk'], [0x28, 0])
        self.assertEqual(report['gmu']['clocks']['hub_clk'], [0x28, 0x16])
        self.assertEqual(report['gmu']['regulators'],
                         {'vddcx': [0x220], 'vdd': [0x22b]})
        self.assertEqual(report['gmu']['aop_mailbox'], [0x90, 0])
        self.assertEqual(report['gpu']['resets']['freq_limiter_irq_clear'], [0x28, 8])
        self.assertEqual(report['gpu']['interconnects'], [0x49, 0x15, 0x46, 0x200])
        self.assertEqual(report['smmu']['clocks']['gpu_cc_cx_gmu'], [0x28, 4])
        self.assertEqual(report['smmu']['clocks']['gpu_cc_hlos1_vote_gpu_smmu'], [0x28, 18])
        self.assertEqual(report['smmu']['regulators']['vdd'], [0x220])
        self.assertEqual(report['power_domains']['cx'], {
            'reg': [0x3d99108, 4], 'hw_ctrl_phandle': 0x30,
            'parent_phandle': 0x1e, 'no_status_check_on_disable': True})
        self.assertEqual(report['power_domains']['gx'], {
            'reg': [0x3d9905c, 4], 'domain_phandle': 0x31,
            'sw_reset_phandles': [0x32, 0x33, 0x34], 'parent_phandle': 0x35,
            'reset_aon_logic': True})
        self.assertEqual(report['smmu']['base'], '0x03da0000')
        self.assertEqual(report['smmu']['actlr'], [0, 2047, 0x32b])
        self.assertEqual(report['contexts']['gfx3d_user'], [0x221, 0, 0x400])
        self.assertEqual(report['contexts']['gfx3d_lpac'], [0x221, 1, 0x400])
        self.assertEqual(report['contexts']['gfx3d_secure'], [0x221, 2, 0x400])
        self.assertEqual(report['gmu']['iommus'], [[0x221, 5, 0x400]])
        self.assertEqual(report['reserved']['zap'],
                         {'base': '0x8b91a000', 'size': 0x2000, 'no_map': True})
        self.assertTrue(any('stream-id to context-bank/ASID assignment' in item
                            for item in report['unknowns']))

    def test_sm8550_pdc_and_wrong_chip_are_rejected(self):
        text = DTS.read_text(encoding='utf-8')
        wrong_pdc = text.replace('0xb290000 0x10000 0x3d40000 0x10000',
                                 '0xb280000 0x10000 0x3d40000 0x10000', 1)
        with self.assertRaisesRegex(ValueError, 'gmu_pdc'):
            gpu.audit_text(wrong_pdc)
        wrong_chip = text.replace('qcom,chipid = <0x7030002>;',
                                  'qcom,chipid = <0x43050a01>;', 1)
        with self.assertRaisesRegex(ValueError, 'chip_id'):
            gpu.audit_text(wrong_chip)

    def test_current_simplified_dtsi_is_not_silentely_accepted_as_stock(self):
        dtsi = ROOT.parent.parent / 'out/feeds/UniXNU-sm8475-common-dd5cd6ac/dts/sm8475.dtsi'
        if not dtsi.is_file():
            self.skipTest('pinned local sm8475 feed is unavailable')
        with self.assertRaisesRegex(ValueError, 'missing node|missing property|reg-names|compatible'):
            gpu.audit_file(dtsi)

    def test_cmddb_layout_matches_pinned_linux_source(self):
        source = Path('/tmp/yudi-kernel-oss/drivers/soc/qcom/cmd-db.c')
        header = ROOT / 'scripts/yudi-gpu/yudi_cmd_db.h'
        if not source.is_file():
            self.skipTest('pinned yudi kernel source is unavailable')
        text = source.read_text()
        rsc = text.split('struct rsc_hdr {', 1)[1].split('};', 1)[0]
        self.assertIn('__le16 reserved[3]', rsc)
        self.assertEqual(2 + 2 + 2 + 2 + 2 + 3 * 2, 16)
        dbh = text.split('struct cmd_db_header {', 1)[1].split('};', 1)[0]
        self.assertIn('struct rsc_hdr header[MAX_SLV_ID]', dbh)
        self.assertIn('u8 data[]', dbh)
        constants = header.read_text()
        self.assertIn('YUDI_CMD_DB_HEADER_BYTES = 144', constants)
        self.assertIn('YUDI_CMD_DB_RSC_HEADER_BYTES = 16', constants)
        self.assertIn('YUDI_CMD_DB_ENTRY_BYTES = 24', constants)

    def test_c_profile_matches_extracted_stock_cells(self):
        report = gpu.audit_file(DTS)
        header = (ROOT / 'scripts/yudi-gpu/yudi_gpu_profile.h').read_text()
        source = (ROOT / 'scripts/yudi-gpu/yudi_gpu_profile.c').read_text()

        for role, key in [('gmu', 'gmu'), ('pdc', 'gmu_pdc'),
                          ('ao', 'gmu_ao_blk_dec0')]:
            window = report['gmu']['windows'][key]
            self.assertIn(f'{{"{key}", 0x{int(window["base"], 16):08x}ull, '
                          f'0x{window["size"]:x}u}}', source, role)
        rscc = report['gpu']['windows']['rscc']
        self.assertIn(f'{{"gpu:rscc", 0x{int(rscc["base"], 16):08x}ull, '
                      f'0x{rscc["size"]:x}u}}', source)

        pairs = [
            ('YUDI_GPUCC_CLK_CX_GMU', report['gmu']['clocks']['gmu_clk'][1]),
            ('YUDI_GPUCC_CLK_CXO', report['gmu']['clocks']['cxo_clk'][1]),
            ('YUDI_GPUCC_CLK_HLOS1_SMMU',
             report['smmu']['clocks']['gpu_cc_hlos1_vote_gpu_smmu'][1]),
            ('YUDI_GPUCC_RESET_FREQ_LIMITER',
             report['gpu']['resets']['freq_limiter_irq_clear'][1]),
        ]
        for symbol, expected in pairs:
            match = re.search(rf'\b{symbol}\s*=\s*(\d+)', header)
            self.assertIsNotNone(match, symbol)
            self.assertEqual(int(match.group(1)), expected, symbol)

        for role, context, expected_sid in [('USER', 'gfx3d_user', 0),
                                             ('LPAC', 'gfx3d_lpac', 1),
                                             ('SECURE', 'gfx3d_secure', 2)]:
            phandle, sid, mask = report['contexts'][context]
            self.assertIn(f'YUDI_GPU_SMMU_ROLE_{role}', header)
            self.assertEqual((phandle, sid, mask), (0x221, expected_sid, 0x400))
        phandle, sid, mask = report['gmu']['iommus'][0]
        self.assertEqual((phandle, sid, mask), (0x221, 5, 0x400))
        self.assertIn('{0, 1, 2, 5}', source)


if __name__ == '__main__':
    unittest.main()
