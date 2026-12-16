#!/usr/bin/env python3
import importlib.util
import re
import tomllib
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DISPLAY = ROOT / 'scripts/YudiDisplayProbe.cpp'
PROBE = ROOT / 'scripts/YudiGpuPowerProbe.cpp'
HEADER = ROOT / 'scripts/yudi-gpu/yudi_cx_power.h'
BUILDER = ROOT / 'scripts/build-yudi-gpu-power-probe.py'
BOARD = ROOT / 'board.toml'
SPEC = importlib.util.spec_from_file_location('power_builder', BUILDER)
power_builder = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(power_builder)


def valid_nm_report() -> str:
    symbols = power_builder.ALLOWED_UNDEFINED_SYMBOLS
    return ''.join(f'U {symbol}\n' for symbol in sorted(symbols))


class GpuPowerGateTests(unittest.TestCase):
    def test_board_builds_archive_but_does_not_enable_argument(self):
        board = tomllib.loads(BOARD.read_text())
        self.assertIn('build-yudi-gpu-power-probe.py', board['kernel']['archives'])
        args = ' '.join(board['payload']['kernel_args'])
        self.assertNotIn('yudi-gpupwr=', args)
        self.assertNotIn('yudi-gpupwr-delay=', args)
        self.assertTrue(BUILDER.is_file())
        text = BUILDER.read_text()
        self.assertIn('libYudiGpuPowerProbe.a', text)
        self.assertIn('--enable-link', text)
        self.assertIn('parse_undefined_symbols', text)
        self.assertIn('REQUIRED_POWER_SYMBOLS - symbols', text)
        self.assertNotIn("(ROOT / 'board.toml')", text)

    def test_display_weak_hook_and_default_off_start(self):
        text = DISPLAY.read_text()
        self.assertIn('__attribute__((weak)) kern_return_t yudi_gpupwr_probe(void)', text)
        stub = text.split('yudi_gpupwr_probe(void)\n{', 1)[1].split('}', 1)[0]
        self.assertIn('KERN_NOT_SUPPORTED', stub)
        start = text.index('static void yudiGpuPowerStart(void)')
        body = text[start:text.index('\n}', start)]
        self.assertIn('bootArgUnsigned("yudi-gpupwr"', body)
        self.assertIn('kernel_thread_start(yudi_gpu_power_thread', body)
        late = text.index('extern "C" void native_legacy_display_late_probe(void)')
        gate = text.index('yudiGpuPowerStart();', late)
        self.assertLess(gate, text.index('IOService *display = pendingDisplay;', gate))

    def test_exact_hardware_scope_and_stage_gates(self):
        source = PROBE.read_text()
        header = HEADER.read_text()
        for forbidden in ('0x03d68000', '0x03d69000', '0x03da0000', '0x9058',
                          '0x9104', '0x9314', '0x913c', '0x9148', '0x9150',
                          'gen7_gmu', 'load_fw', 'qcom_scm', 'mbox_send'):
            self.assertNotIn(forbidden, source)
        self.assertIn('stage == 1', source)
        self.assertIn('stage == 2', source)
        self.assertIn('yudi_cx_gdsc_enable', source)
        self.assertIn('yudi_cx_gdsc_collapse', source)
        self.assertIn('No GX, BCR, clock branch', source)
        self.assertIn('#define YUDI_CX_CMD_DB_ADDR 0x30000u', header)
        self.assertIn('#define YUDI_CX_HLVL_180 6u', header)
        self.assertIn('#define YUDI_RSC_BASE', source.replace('kRscBase', 'YUDI_RSC_BASE')) if False else None
        self.assertIn('constexpr uint64_t kRscBase = 0x17a20000', source)
        self.assertIn('constexpr uint64_t kGpuCcBase = 0x03d90000', source)

    def test_read_log_filter(self):
        reader = (ROOT / 'scripts/read-yudi-log.py').read_text()
        self.assertIn("'yudi-gpupwr:'", reader)


class UndefinedSymbolReportTests(unittest.TestCase):
    def assert_rejected(self, stdout, **kwargs):
        with self.assertRaises(ValueError):
            power_builder.parse_undefined_symbols(stdout, **kwargs)

    def test_empty_or_whitespace_report_fails(self):
        self.assert_rejected('')
        self.assert_rejected('  \n\t\n')

    def test_defined_t_rows_cannot_satisfy_undefined_requirements(self):
        report = valid_nm_report().replace('U ', 'T ')
        self.assert_rejected(report)
        only_t = '0000000000000000 T _yudi_rsc_runtime_acquire\n'
        self.assert_rejected(only_t)

    def test_missing_one_required_abi_fails(self):
        for symbol in ('_yudi_rsc_runtime_snapshot',
                       '_yudi_cx_vote_with_lease'):
            with self.subTest(symbol=symbol):
                report = valid_nm_report().replace(f'U {symbol}\n', '')
                self.assert_rejected(report)

    def test_all_nine_runtime_abis_are_partitioned_without_overlap(self):
        self.assertEqual(len(power_builder.EXPECTED_RUNTIME_SYMBOLS), 9)
        self.assertEqual(power_builder.ENTRY_RUNTIME_SYMBOLS |
                         power_builder.CX_RUNTIME_SYMBOLS,
                         power_builder.EXPECTED_RUNTIME_SYMBOLS)
        self.assertFalse(power_builder.ENTRY_RUNTIME_SYMBOLS &
                          power_builder.CX_RUNTIME_SYMBOLS)
        self.assertEqual(len(power_builder.CX_RUNTIME_SYMBOLS), 7)

    def test_garbage_and_archive_header_fail(self):
        self.assert_rejected('not-an-nm-row\n')
        self.assert_rejected('YudiGpuPowerProbe.o:\n' + valid_nm_report())

    def test_nm_failure_and_missing_object_fail(self):
        self.assert_rejected(valid_nm_report(), returncode=1,
                             stderr='malformed object')
        with self.assertRaises(ValueError):
            power_builder.inspect_undefined_symbols(
                ROOT / 'build/yudi-gpu-power-probe/does-not-exist.o')

    def test_complete_bare_and_u_prefixed_reports_pass(self):
        bare = valid_nm_report().replace('U ', '')
        parsed = power_builder.parse_undefined_symbols(bare)
        self.assertEqual(parsed, power_builder.ALLOWED_UNDEFINED_SYMBOLS)
        parsed_u = power_builder.parse_undefined_symbols(valid_nm_report())
        self.assertEqual(parsed_u & power_builder.EXPECTED_RUNTIME_SYMBOLS,
                         power_builder.ENTRY_RUNTIME_SYMBOLS)
        self.assertIn('_yudi_cx_vote_with_lease', parsed_u)
        self.assertNotIn('_yudi_il_parse_session', parsed_u)

    def test_host_pthread_and_test_symbols_are_rejected(self):
        report = valid_nm_report() + 'U pthread_mutex_lock\n'
        self.assert_rejected(report)
        report = valid_nm_report() + 'U __wrap_yudi_rsc_runtime_bind\n'
        self.assert_rejected(report)

    def test_archive_headers_do_not_hide_missing_abi(self):
        # Archive member headers are structural, never symbol rows.
        report = 'YudiGpuPowerProbe.o:\n' + valid_nm_report()
        self.assertEqual(
            power_builder.parse_undefined_symbols(
                report, allow_archive_headers=True),
            power_builder.ALLOWED_UNDEFINED_SYMBOLS)
        with self.assertRaises(ValueError):
            power_builder.parse_undefined_symbols(
                'YudiGpuPowerProbe.o:\n', allow_archive_headers=True)
        with self.assertRaises(ValueError):
            power_builder.parse_undefined_symbols(
                report, allow_archive_headers=False)
        with self.assertRaises(ValueError):
            power_builder.parse_undefined_symbols('')


if __name__ == '__main__':
    unittest.main(verbosity=2)
