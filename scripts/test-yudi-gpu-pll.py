#!/usr/bin/env python3
import importlib.util
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    'yudi_gpu_pll', ROOT / 'scripts/yudi_gpu_pll.py')
pll = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(pll)


class GpuPllTests(unittest.TestCase):
    def test_expected_600mhz_encoding_is_only_a_reference_vector(self):
        # Hypothetical vector: L=31, alpha=0.4 => 19.2*(31+0.4)=602.88,
        # rounded up to 603 MHz. It is NOT a claim about the real register.
        result = pll.decode_lucid_evo(0x80000005, 31, 26214, 0)
        self.assertTrue(result['locked'])
        self.assertEqual(result['l'], 31)
        self.assertEqual(result['alpha'], 26214)
        self.assertEqual(result['pll_rate_hz'], 602_880_000)
        self.assertEqual(result['main_div2_hz'], 301_440_000)
        self.assertFalse(result['postdiv_known'])
        self.assertTrue(result['postdiv_defaulted'])
        # fabia recalc defaults div=1 for an unlisted raw value.
        self.assertEqual(result['postdiv'], 1)
        self.assertEqual(result['gpu_gpll0_div_hz'], 602_880_000)

    def test_exact_600mhz_integer_vector(self):
        result = pll.decode_lucid_evo(0x80000005, 31, 0x4000, 0x400)
        self.assertEqual(result['pll_rate_hz'], 600_000_000)
        self.assertEqual(result['main_div2_hz'], 300_000_000)
        self.assertTrue(result['postdiv_known'])
        self.assertEqual(result['postdiv'], 2)
        self.assertEqual(result['gpu_gpll0_div_hz'], 300_000_000)

    def test_cal_high_half_is_not_used_as_l(self):
        result = pll.decode_lucid_evo(0x80000005, (44 << 16) | 31, 0, 0)
        self.assertEqual(result['l'], 31)
        self.assertEqual(result['pll_rate_hz'], 595_200_000)

    def test_unlocked_and_zero_l_are_not_accepted_as_clock_evidence(self):
        unlocked = pll.decode_lucid_evo(0x00000005, 31, 0, 0)
        self.assertFalse(unlocked['locked'])
        self.assertFalse(unlocked['rate_valid'])
        zero = pll.decode_lucid_evo(0x80000005, 0, 0, 0)
        self.assertFalse(zero['rate_valid'])

    def test_vote_branch_bits_are_reported_without_halt_verdict(self):
        result = pll.decode_gpu_gpll0_branches(0x00018000)
        self.assertTrue(result['gpll0_main_request'])
        self.assertTrue(result['gpll0_div_request'])
        off = pll.decode_gpu_gpll0_branches(0)
        self.assertFalse(off['gpll0_main_request'])
        self.assertFalse(off['gpll0_div_request'])

    def test_cape_pll_decode_separates_configuration_from_running_state(self):
        stopped = pll.decode_gpucc_cape_pll(0, 0x80000004, 0, 0x1d, 0xb000)
        self.assertTrue(stopped['matches_cape_fixup'])
        self.assertTrue(stopped['locked'])
        self.assertFalse(stopped['opmode_run'])
        self.assertFalse(stopped['enabled'])
        self.assertEqual(stopped['nominal_rate_hz'], 570_000_000)

        running = pll.decode_gpucc_cape_pll(1, 0x80000005, 1, 0x34, 0x1555)
        self.assertTrue(running['matches_cape_fixup'])
        self.assertTrue(running['enabled'])
        self.assertEqual(running['nominal_rate_hz'], 1_000_000_000)
        with self.assertRaises(ValueError):
            pll.decode_gpucc_cape_pll(2, 0, 0, 0, 0)

    def test_cape_log_parser_keeps_sessions_separate_and_skips_incomplete(self):
        def block(mode0, mode1):
            return '\n'.join([
                'yudi-gpuclk: stage=3',
                f'yudi-gpuclk: gpucc+0x0000 gpu_pll0_pll_mode={mode0:08x}',
                'yudi-gpuclk: gpucc+0x0004 gpu_pll0_pll_opmode=00000001',
                'yudi-gpuclk: gpucc+0x0010 gpu_pll0_pll_l_val=0000001d',
                'yudi-gpuclk: gpucc+0x0014 gpu_pll0_pll_alpha=0000b000',
                f'yudi-gpuclk: gpucc+0x1000 gpu_pll1_pll_mode={mode1:08x}',
                'yudi-gpuclk: gpucc+0x1004 gpu_pll1_pll_opmode=00000000',
                'yudi-gpuclk: gpucc+0x1010 gpu_pll1_pll_l_val=00000034',
                'yudi-gpuclk: gpucc+0x1014 gpu_pll1_pll_alpha=00001555',
            ])
        text = (block(0x80000005, 0x80000004) + '\n' +
                block(0x80000004, 0x80000004))
        snapshots = pll.parse_gpucc_cape_pll_sets(text)
        self.assertEqual(len(snapshots), 2)
        self.assertTrue(snapshots[0]['pll0']['enabled'])
        self.assertFalse(snapshots[1]['pll0']['enabled'])
        incomplete = '\n'.join(block(0x80000005, 0x80000004).splitlines()[:-1])
        self.assertEqual(pll.parse_gpucc_cape_pll_sets(incomplete), [])

    def test_parent_chain_uses_out_even_and_gmu_hub_table_arithmetic(self):
        values = pll.parse_log_line(
            'gpll0_mode=80000005 gpll0_opmode=00000001 '
            'gpll0_l_val=0000001f gpll0_alpha=00004000 '
            'gpll0_user_ctl=00000400 gpll0_vote=00000001 '
            'gpu_gpll0_branches=00018000')
        parent = pll.summarize(values)['parent_chain']
        self.assertEqual(parent['gpll0_hz'], 600_000_000)
        self.assertEqual(parent['out_even_hz'], 300_000_000)
        self.assertEqual(parent['gmu']['derived_hz'], 200_000_000)
        self.assertEqual(parent['hub']['derived_hz'], 150_000_000)
        self.assertTrue(parent['derived_matches_freq_table'])
        self.assertTrue(parent['gpll0_nominal_600mhz'])
        self.assertTrue(parent['a1_parent_usable'])
        self.assertEqual(parent['a1_blocked_by'], [])
        self.assertTrue(parent['pll_run_outctrl'])
        self.assertFalse(parent['fsm_vote_run'])
        self.assertTrue(parent['vote_request'])
        self.assertTrue(parent['div_branch_request'])

    def test_parent_chain_flags_non_nominal_parent_and_blocked_states(self):
        non_nominal = pll.summarize(pll.parse_log_line(
            'gpll0_mode=80000005 gpll0_opmode=00000001 '
            'gpll0_l_val=00000020 gpll0_alpha=00000000 '
            'gpll0_user_ctl=00000400 gpu_gpll0_branches=00010000'))
        parent = non_nominal['parent_chain']
        self.assertEqual(parent['gpll0_hz'], 614_400_000)
        self.assertEqual(parent['gmu']['derived_hz'], 204_800_000)
        self.assertEqual(parent['hub']['derived_hz'], 153_600_000)
        self.assertFalse(parent['derived_matches_freq_table'])
        self.assertFalse(parent['gpll0_nominal_600mhz'])
        # A1 must not run an unreviewed 204.8/153.6 MHz configuration.
        self.assertFalse(parent['a1_parent_usable'])
        self.assertIn('parent_rate_not_nominal', parent['a1_blocked_by'])

        missing_opmode = pll.summarize(pll.parse_log_line(
            'gpll0_mode=80000005 gpll0_l_val=0000001f gpll0_alpha=00004000 '
            'gpll0_user_ctl=00000400 gpu_gpll0_branches=00010000'))['parent_chain']
        self.assertFalse(missing_opmode['a1_parent_usable'])
        self.assertIn('gpll0_opmode_missing', missing_opmode['a1_blocked_by'])

        stopped = pll.summarize(pll.parse_log_line(
            'gpll0_mode=00000000 gpll0_opmode=00000000 '
            'gpll0_l_val=0000001f gpll0_alpha=00004000 '
            'gpll0_user_ctl=00000400 gpu_gpll0_branches=00010000'))['parent_chain']
        self.assertFalse(stopped['a1_parent_usable'])
        self.assertIn('gpll0_not_locked', stopped['a1_blocked_by'])
        self.assertIn('gpll0_not_run_outctrl', stopped['a1_blocked_by'])
        self.assertIn('gpll0_out_even_unknown', stopped['a1_blocked_by'])
        self.assertFalse(stopped['derived_matches_freq_table'])

    def test_fsm_vote_run_is_detected_from_user_ctl_bit25(self):
        parent = pll.summarize(pll.parse_log_line(
            'gpll0_mode=80000005 gpll0_opmode=00000001 '
            'gpll0_l_val=0000001f gpll0_alpha=00004000 '
            'gpll0_user_ctl=02000400 gpu_gpll0_branches=00010000'))['parent_chain']
        self.assertTrue(parent['fsm_vote_run'])

    def test_observed_stage3b_fsm_snapshot_is_not_blocked_by_opmode_zero(self):
        # Session 55EC11C7, 2026-12-09: MODE=e0000005, OPMODE=0, L=31,
        # ALPHA=0x4000, USER_CTL=02000403, vote=1, 0x62000=00e0257f.
        parent = pll.summarize(pll.parse_log_line(
            'gpll0_mode=e0000005 gpll0_opmode=00000000 '
            'gpll0_l_val=4444001f gpll0_alpha=00004000 '
            'gpll0_user_ctl=02000403 gpll0_vote=00000001 '
            'gpu_gpll0_branches=00e0257f'))['parent_chain']
        self.assertTrue(parent['fsm_vote_run'])
        self.assertIsNotNone(parent['gpll0_hz'])
        self.assertFalse(parent['pll_run_outctrl'])
        self.assertTrue(parent['vote_request'])
        self.assertFalse(parent['main_branch_request'])
        self.assertFalse(parent['div_branch_request'])
        self.assertEqual(parent['gpll0_hz'], 600_000_000)
        self.assertTrue(parent['derived_matches_freq_table'])
        self.assertTrue(parent['a1_parent_usable'])
        self.assertEqual(parent['a1_blocked_by'], [])

    def test_fsm_zero_vote_is_settable_but_missing_vote_is_unknown(self):
        parent = pll.summarize(pll.parse_log_line(
            'gpll0_mode=e0000005 gpll0_opmode=00000000 '
            'gpll0_l_val=0000001f gpll0_alpha=00004000 '
            'gpll0_user_ctl=02000403 gpll0_vote=00000000 '
            'gpu_gpll0_branches=00010000'))['parent_chain']
        # A zero vote is readable and A1 may set bit0; it is not an unknown.
        self.assertFalse(parent['vote_request'])
        self.assertTrue(parent['a1_parent_usable'])
        self.assertNotIn('gpll0_vote_unknown', parent['a1_blocked_by'])

        missing = pll.summarize(pll.parse_log_line(
            'gpll0_mode=e0000005 gpll0_opmode=00000000 '
            'gpll0_l_val=0000001f gpll0_alpha=00004000 '
            'gpll0_user_ctl=02000403 '
            'gpu_gpll0_branches=00010000'))['parent_chain']
        self.assertIn('gpll0_vote_unknown', missing['a1_blocked_by'])

    def test_cli_parses_hex_snapshot(self):
        text = 'gpll0_mode=80000005 gpll0_l_val=0000001f gpll0_alpha=00004000 gpll0_user_ctl=00000400 gpll0_vote=00000001 gpu_gpll0_branches=00018000'
        values = pll.parse_log_line(text)
        self.assertEqual(values['gpll0_l_val'], 0x1f)
        summary = pll.summarize(values)
        self.assertEqual(summary['pll_rate_hz'], 600_000_000)
        self.assertTrue(summary['gpll0_vote_request'])
        self.assertTrue(summary['gpll0_div_request'])


if __name__ == '__main__':
    unittest.main(verbosity=2)
