#!/usr/bin/env python3
"""Host-side contract tests for the yudi NT36532 109-byte point report."""
import ctypes
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
NVT_DIR = ROOT / 'scripts/nvt'
DATA_LEN = 108
SLOTS = 10


class NvtFwInfo(ctypes.Structure):
    _fields_ = [
        ('fw_ver', ctypes.c_uint8),
        ('fw_type', ctypes.c_uint8),
        ('x_num', ctypes.c_uint8),
        ('y_num', ctypes.c_uint8),
        ('abs_x_max', ctypes.c_uint16),
        ('abs_y_max', ctypes.c_uint16),
        ('pid', ctypes.c_uint16),
        ('defaulted', ctypes.c_int),
    ]


class NvtPoint(ctypes.Structure):
    _fields_ = [
        ('id', ctypes.c_uint8),
        ('state', ctypes.c_uint8),
        ('x', ctypes.c_uint16),
        ('y', ctypes.c_uint16),
        ('pressure', ctypes.c_uint16),
    ]


def wire_slot(wire_id, event, x, y, pressure):
    """wire_id is the raw 5-bit field; yudi contact id is wire_id - 1."""
    return bytes([
        (wire_id << 3) | event,
        (x >> 8) & 0xff, x & 0xff,
        (y >> 8) & 0xff, y & 0xff,
        pressure & 0xff,
    ])


def protocol_frame(slots=()):
    """Build stock buf[0..108], drop buf[0], and return protocol data[0..107].

    data[0..63] == stock buf[1..64], data[64] == stock buf[65] checksum.
    """
    stock = bytearray([0]) + bytearray([0xff]) * DATA_LEN
    for index, value in slots:
        assert 0 <= index < SLOTS
        stock[1 + 6 * index:1 + 6 * index + 6] = value
    stock[0x41] = (-sum(stock[1:0x41])) & 0xff
    return (ctypes.c_uint8 * DATA_LEN)(*stock[1:])


class NvtPointParserTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        library = Path(cls.temp.name) / 'libnvt-points.so'
        command = [
            'cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
            '-shared', '-fPIC', '-I', str(NVT_DIR),
            str(NVT_DIR / 'NvtProtocol.c'), '-o', str(library),
        ]
        result = subprocess.run(command, capture_output=True, text=True)
        if result.returncode:
            raise RuntimeError('host compilation failed:\n' + result.stdout + result.stderr)
        cls.lib = ctypes.CDLL(str(library))
        cls.lib.nvt_parse_points.argtypes = [
            ctypes.POINTER(ctypes.c_uint8), ctypes.POINTER(NvtFwInfo),
            ctypes.POINTER(NvtPoint), ctypes.c_uint,
        ]
        cls.lib.nvt_parse_points.restype = ctypes.c_uint
        cls.lib.nvt_points_checksum_ok.argtypes = [ctypes.POINTER(ctypes.c_uint8)]
        cls.lib.nvt_points_checksum_ok.restype = ctypes.c_int
        cls.lib.nvt_points_recovery.argtypes = [ctypes.POINTER(ctypes.c_uint8)]
        cls.lib.nvt_points_recovery.restype = ctypes.c_int
        cls.info = NvtFwInfo(abs_x_max=28800, abs_y_max=18000)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def parse(self, frame, capacity=SLOTS):
        out = (NvtPoint * max(capacity, 1))()
        count = self.lib.nvt_parse_points(
            frame, ctypes.byref(self.info), out, capacity)
        return [
            (out[i].id, out[i].state, out[i].x, out[i].y, out[i].pressure)
            for i in range(count)
        ]

    def test_first_contact_uses_yudi_id_zero_and_slot_pressure(self):
        frame = protocol_frame([
            (0, wire_slot(1, 1, 1234, 5678, 42)),
        ])
        self.assertEqual(self.parse(frame), [(0, 1, 1234, 5678, 42)])

    def test_last_contact_id_nine_is_accepted_with_zero(self):
        frame = protocol_frame([
            (0, wire_slot(1, 1, 100, 200, 10)),
            (9, wire_slot(10, 2, 28799, 17999, 20)),
        ])
        self.assertEqual(self.parse(frame), [
            (0, 1, 100, 200, 10),
            (9, 2, 28799, 17999, 20),
        ])

    def test_wire_ids_zero_and_eleven_do_not_create_contacts(self):
        frame = protocol_frame([
            (0, wire_slot(0, 1, 100, 200, 10)),
            (1, wire_slot(11, 1, 300, 400, 20)),
        ])
        self.assertEqual(self.parse(frame), [])

    def test_only_down_and_move_events_are_contacts(self):
        frame = protocol_frame([
            (0, wire_slot(1, 0, 100, 200, 10)),
            (1, wire_slot(2, 3, 300, 400, 20)),
            (2, wire_slot(3, 7, 500, 600, 30)),
        ])
        self.assertEqual(self.parse(frame), [])

    def test_zero_pressure_defaults_to_one(self):
        frame = protocol_frame([
            (0, wire_slot(1, 2, 100, 200, 0)),
        ])
        self.assertEqual(self.parse(frame), [(0, 2, 100, 200, 1)])

    def test_checksum_covers_first_64_protocol_bytes(self):
        good = protocol_frame([(0, wire_slot(1, 1, 100, 200, 10))])
        self.assertEqual(self.lib.nvt_points_checksum_ok(good), 1)
        bad = bytearray(good)
        bad[1] ^= 0x01
        bad_frame = (ctypes.c_uint8 * DATA_LEN)(*bad)
        self.assertEqual(self.lib.nvt_points_checksum_ok(bad_frame), 0)

    def test_watchdog_and_esd_fills_are_recovery_not_points(self):
        for fill, recovery in ((0xfd, 2), (0xfe, 2), (0x77, 1)):
            raw = bytearray([fill]) * DATA_LEN
            frame = (ctypes.c_uint8 * DATA_LEN)(*raw)
            self.assertEqual(self.lib.nvt_points_recovery(frame), recovery)
            self.assertEqual(self.parse(frame), [])


class SpiDiagnosticGateTests(unittest.TestCase):
    def test_smmu_audit_is_explicitly_enabled(self):
        source = (ROOT / 'scripts/YudiSpi.cpp').read_text(encoding='utf-8')
        match = re.search(
            r'unsigned smmuAudit = 0;\s*bootArg\("yudi-smmu", &smmuAudit\);'
            r'\s*if \(smmuAudit\) \{\s*auditSmmu\(board\);\s*\}',
            source)
        self.assertIsNotNone(
            match, 'C176 SMMU audit must be opt-in via yudi-smmu=1, not run for every SPI stage')

    def test_periodic_fw_status_clear_is_opt_in(self):
        source = (ROOT / 'scripts/YudiSpi.cpp').read_text(encoding='utf-8')
        self.assertIn('unsigned fwStatusClear = 0;', source)
        self.assertIn('bootArg("yudi-fw-status", &fwStatusClear);', source)
        match = re.search(
            r'if \(fwStatusClear && \(i % 20\) == 19\) \{\s*'
            r'\(void\)nvt_write_byte\(&chip, chip\.map->event_buf \+ NVT_EVENT_FW_STATUS, 0x00\);',
            source)
        self.assertIsNotNone(
            match,
            'stock normal point-report path never clears +0x51; periodic writes must be opt-in')

    def test_full_nvt_session_uses_geni_when_dma_is_ready(self):
        source = (ROOT / 'scripts/YudiSpi.cpp').read_text(encoding='utf-8')
        match = re.search(
            r'io\.bus\.ctx = &b;\s*'
            r'io\.bus\.xfer = b\.spi\.use_dma \? busXfer : padXfer;\s*'
            r'io\.bus\.delay_ms = padDelayMs;', source)
        self.assertIsNotNone(
            match, 'firmware download/report path must not stay bit-banged after SE DMA succeeds')

    def test_dma_mode_does_not_reclaim_se4_pins_for_bitbang_scan(self):
        source = (ROOT / 'scripts/YudiSpi.cpp').read_text(encoding='utf-8')
        self.assertIn('if (stage >= 4 && !board.spi.use_dma) {', source)
        self.assertIn('if (stage >= 5 && !board.spi.use_dma) {', source)
        self.assertIn('if (stage >= 6 && !board.spi.use_dma) {', source)
        self.assertIn('if (stage >= 8 && !board.spi.use_dma) {', source)
        self.assertIn('if (!board.spi.use_dma) {\n\t\t\t// Bit-banged fallback only', source)


if __name__ == '__main__':
    unittest.main(verbosity=2)
