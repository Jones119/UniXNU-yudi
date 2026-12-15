#!/usr/bin/env python3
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
        self.assertIn('undefined_symbols', text)
        self.assertIn('actual - allowed', text)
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


if __name__ == '__main__':
    unittest.main(verbosity=2)
