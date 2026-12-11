#!/usr/bin/env python3
"""Host tests for the yudi module log-level parser and high-noise gates."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / 'scripts/YudiLogConfig.h'
SPI = ROOT / 'scripts/YudiSpi.cpp'
TOUCH = ROOT / 'scripts/YudiTouch.cpp'
BOOTLOG = ROOT / 'scripts/YudiBootLog.cpp'
VFLUSH = ROOT / 'patches/xnu/yudi-vflush-trace.patch'
BOARD = ROOT / 'board.toml'

HARNESS = r'''
#include <assert.h>
#include <stdio.h>
#include "YudiLogConfig.h"

int main(void) {
    struct yudi_log_config c;
    yudi_log_config_default(&c);
    assert(c.all_level == 1 && c.mask == 0);
    assert(yudi_log_enabled(&c, YUDI_LOG_SPI, 1));
    assert(!yudi_log_enabled(&c, YUDI_LOG_SPI, 2));

    assert(yudi_log_parse("2", &c));
    assert(yudi_log_enabled(&c, YUDI_LOG_SPI, 2));
    assert(!yudi_log_enabled(&c, YUDI_LOG_SPI, 3));

    assert(yudi_log_parse("3:0x08", &c));
    assert(yudi_log_enabled(&c, YUDI_LOG_VFLUSH, 3));
    assert(!yudi_log_enabled(&c, YUDI_LOG_SPI, 2));
    assert(yudi_log_enabled(&c, YUDI_LOG_SPI, 1));

    assert(yudi_log_parse("2:1", &c));
    assert(yudi_log_enabled(&c, YUDI_LOG_SPI, 2));
    assert(!yudi_log_enabled(&c, YUDI_LOG_TOUCH, 2));

    assert(yudi_log_parse("0", &c));
    assert(!yudi_log_enabled(&c, YUDI_LOG_VFLUSH, 1));

    yudi_log_config_default(&c);
    assert(!yudi_log_parse("4", &c));
    assert(yudi_log_enabled(&c, YUDI_LOG_SPI, 1));
    assert(!yudi_log_parse("3:", &c));
    assert(yudi_log_enabled(&c, YUDI_LOG_SPI, 1));
    assert(!yudi_log_parse("3:not-a-mask", &c));
    assert(yudi_log_enabled(&c, YUDI_LOG_SPI, 1));
    puts("PASS log parser");
    return 0;
}
'''


class YudiLogTests(unittest.TestCase):
    def test_parser_compiles_and_enforces_module_levels(self):
        self.assertTrue(HEADER.is_file())
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / 'test.c'
            binary = Path(directory) / 'test'
            source.write_text(HARNESS)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(HEADER.parent), str(source), '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
            self.assertIn('PASS log parser', result.stdout)

    def test_default_board_does_not_enable_iocount_tracking(self):
        self.assertNotIn('"yudi-iocount-trace=1"', BOARD.read_text())

    def test_noisy_paths_consult_module_levels_without_changing_hid(self):
        spi = SPI.read_text()
        self.assertIn('yudi_log_enabled(YUDI_LOG_SPI, 2)', spi)
        self.assertIn('yudi_log_enabled(YUDI_LOG_SPI, 3)', spi)
        self.assertIn('nativeTouchPublish(parsed, points)', spi)
        touch = TOUCH.read_text()
        self.assertIn('yudi_log_enabled(YUDI_LOG_TOUCH, 2)', touch)
        boot = BOOTLOG.read_text()
        self.assertIn('PE_parse_boot_arg_str("yudi-log"', boot)
        vflush = VFLUSH.read_text()
        self.assertIn('yudi_log_enabled(8, 3)', vflush)
        self.assertIn('yudi_log_enabled(8, 1)', vflush)
        self.assertIn('yudi_iocount_trace_active()', vflush)
        self.assertIn('yudi-log=3:0x08', BOARD.read_text())


if __name__ == '__main__':
    unittest.main()
