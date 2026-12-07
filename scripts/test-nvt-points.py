#!/usr/bin/env python3
"""Host-side contract tests for the yudi NT36532 109-byte point report."""
import ctypes
import re
import subprocess
import tempfile
import tomllib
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

    def test_crc_failures_keep_bounded_raw_evidence(self):
        source = (ROOT / 'scripts/YudiSpi.cpp').read_text(encoding='utf-8')
        self.assertIn('unsigned crcFailLogs = 0;', source)
        self.assertIn('crcFailLogs < 8', source)
        self.assertIn('nvtHexLog("crc-fail"', source)
        self.assertIn('recoveryRc', source)

    def test_dma_mode_does_not_reclaim_se4_pins_for_bitbang_scan(self):
        source = (ROOT / 'scripts/YudiSpi.cpp').read_text(encoding='utf-8')
        self.assertIn('if (stage >= 4 && !board.spi.use_dma) {', source)
        self.assertIn('if (stage >= 5 && !board.spi.use_dma) {', source)
        self.assertIn('if (stage >= 6 && !board.spi.use_dma) {', source)
        self.assertIn('if (stage >= 8 && !board.spi.use_dma) {', source)
        self.assertIn('if (!board.spi.use_dma) {\n\t\t\t// Bit-banged fallback only', source)


def cpp_function(source, name):
    match = re.search(
        r'((?:(?:extern\s+"C")?\s*[\w:*&]+\s+)?\b' + re.escape(name) +
        r'\s*\([^;]*?\)\s*)\{', source, re.S)
    if not match:
        return None
    depth = 0
    for index in range(match.end() - 1, len(source)):
        if source[index] == '{':
            depth += 1
        elif source[index] == '}':
            depth -= 1
            if depth == 0:
                return source[match.start():index + 1]
    return None


class NanosicFrameTests(unittest.TestCase):
    """C191: the first yudi keyboard probe accepts only complete typed reports."""

    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        header = ROOT / 'scripts/NanosicFrame.h'
        if not header.is_file():
            cls.lib = None
            return
        library = Path(cls.temp.name) / 'libnanosic-frame.so'
        result = subprocess.run([
            'cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
            '-I', str(header.parent), '-x', 'c', '-', '-o', str(library),
        ], input=('#include "NanosicFrame.h"\n'
                  'int nanosic_test_reference(const uint8_t *f, uint32_t n, struct nanosic_report *r) '
                  '{ return nanosic_parse_frame(f, n, r); }\n'
                  'int nanosic_test_walk(const uint8_t *f, uint32_t n, '
                  'void (*fn)(void *, const uint8_t *, uint32_t), void *ctx) '
                  '{ return nanosic_walk_reports(f, n, fn, ctx); }\n'
                  'unsigned nanosic_test_touch(const uint8_t *in, uint8_t *out) '
                  '{ return nanosic_touchpad_report(in, out); }\n'), text=True, capture_output=True)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        cls.lib = ctypes.CDLL(str(library))

        class Report(ctypes.Structure):
            _fields_ = [('kind', ctypes.c_uint8), ('length', ctypes.c_uint8),
                        ('sequence', ctypes.c_uint16)]

        cls.Report = Report
        cls.lib.nanosic_test_reference.argtypes = [
            ctypes.POINTER(ctypes.c_uint8), ctypes.c_uint, ctypes.POINTER(Report)]
        cls.lib.nanosic_test_reference.restype = ctypes.c_int
        cls.lib.nanosic_test_walk.argtypes = [
            ctypes.POINTER(ctypes.c_uint8), ctypes.c_uint,
            ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint8), ctypes.c_uint),
            ctypes.c_void_p]
        cls.lib.nanosic_test_walk.restype = ctypes.c_int
        cls.lib.nanosic_test_touch.argtypes = [
            ctypes.POINTER(ctypes.c_uint8), ctypes.POINTER(ctypes.c_uint8)]
        cls.lib.nanosic_test_touch.restype = ctypes.c_uint

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def parse(self, kind, size, marker=0x39):
        if self.lib is None:
            self.fail('production NanosicFrame.h is missing')
        frame = (ctypes.c_uint8 * 68)()
        frame[0], frame[1], frame[2], frame[3] = 0x57, 0x12, marker, kind
        out = self.Report(0, 0, 0)
        rc = self.lib.nanosic_test_reference(frame, 68, ctypes.byref(out))
        self.assertEqual(rc, 0)
        self.assertEqual((out.kind, out.length, out.sequence), (kind, size, 0x12))

    def test_input_report_lengths(self):
        for kind, size in ((0x05, 9), (0x06, 5), (0x02, 8), (0x19, 21)):
            self.parse(kind, size)

    def test_all_frame_markers(self):
        for marker in (0x39, 0x4a, 0x5b, 0x6c):
            self.parse(0x05, 9, marker)

    def test_bad_headers_and_short_frame_are_rejected(self):
        if self.lib is None:
            self.fail('production NanosicFrame.h is missing')
        out = self.Report()
        frame = (ctypes.c_uint8 * 68)()
        frame[0], frame[2], frame[3] = 0x56, 0x39, 0x05
        self.assertNotEqual(self.lib.nanosic_test_reference(frame, 68, ctypes.byref(out)), 0)
        frame[0] = 0x57
        frame[2] = 0x38
        self.assertNotEqual(self.lib.nanosic_test_reference(frame, 68, ctypes.byref(out)), 0)
        frame[2] = 0x39
        self.assertNotEqual(self.lib.nanosic_test_reference(frame, 8, ctypes.byref(out)), 0)

    def test_real_vendor_keyboard_touch_frame_walks_by_official_lengths(self):
        raw = bytes.fromhex(
            '57476c22313880280101350000000000'
            '00000005000019000000000005000000'
            '000000000019000700a607dd02000000'
            '00000000000000000001000000000000'
            '000000a6')
        self.assertEqual(len(raw), 68)
        frame = (ctypes.c_uint8 * 68)(*raw)
        reports = []
        callback_type = ctypes.CFUNCTYPE(
            None, ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint8), ctypes.c_uint)

        @callback_type
        def collect(_ctx, data, length):
            reports.append(bytes(data[:length]))

        rc = self.lib.nanosic_test_walk(frame, 68, collect, None)
        self.assertEqual(rc, 3)
        self.assertEqual([r[0] for r in reports], [0x05, 0x05, 0x19])
        self.assertEqual([len(r) for r in reports], [9, 9, 21])
        touch = reports[-1]
        self.assertEqual(touch[0], 0x19)
        self.assertEqual(touch[2] & 7, 7)  # tip, in-range and touch-valid
        self.assertEqual(touch[20], 1)      # contact count
        # First finger starts at byte 2: flags, id, x at +4, y at +6.
        self.assertEqual(touch[4] | touch[5] << 8, 0x07a6)
        self.assertEqual(touch[6] | touch[7] << 8, 0x02dd)

    def test_touchpad_y_is_flipped_and_palms_are_lifted(self):
        report = (ctypes.c_uint8 * 21)()
        report[0] = 0x19
        # Confident finger at y=100.
        report[2:8] = bytes([7, 9, 0x34, 0x12, 100, 0])
        # Touching palm without confidence at y=200.
        report[8:14] = bytes([3, 10, 0x78, 0x56, 200, 0])
        # Untouched third slot with an out-of-range Y is clamped, not reported.
        report[14:20] = bytes([0, 11, 0, 0, 0xff, 0xff])
        out = (ctypes.c_uint8 * 21)()
        lifted = self.lib.nanosic_test_touch(report, out)
        self.assertEqual(lifted, 1)
        self.assertEqual(out[2] & 1, 1)
        self.assertEqual(out[6] | out[7] << 8, 1699)
        self.assertEqual(out[8] & 3, 0)
        self.assertEqual(out[12] | out[13] << 8, 1599)
        self.assertEqual(out[20], 0)


class KeyboardProbeContractTests(unittest.TestCase):
    def test_tlmm_mapping_covers_reset_gpio83(self):
        source = (ROOT / 'scripts/YudiKeyboardProbe.cpp').read_text(encoding='utf-8')
        size = int(re.search(r'kTlmmSize = (0x[0-9a-fA-F]+)', source).group(1), 16)
        stride = int(re.search(r'kTlmmStride = (0x[0-9a-fA-F]+)', source).group(1), 16)
        pins = [int(value) for value in re.findall(r'gpio(\d+)', source)]
        # Explicit register offsets used in the diagnostic log are also pins.
        pins += [48, 49, 50, 83]
        required = max(pins) * stride + 8
        self.assertGreaterEqual(size, required,
                                'GPIO83 reset register at +0x53000 must stay inside the mapping')
        self.assertIn('kVoteMahb = 1u << 20', source)
        self.assertIn('kVoteSahb = 1u << 21', source)
        vote = re.search(r'rd\(gGcc\.va, kGccVote\) \| (.*?)\);', source, re.S)
        self.assertIsNotNone(vote)
        for name in ('kVoteCore2x', 'kVoteCore', 'kVoteMahb', 'kVoteSahb', 'kVoteSe5'):
            self.assertIn(name, vote.group(1))
        self.assertIn('kRcgSe5 + 4, (rd(gGcc.va, kRcgSe5 + 4) & (1u << 20)) | 1u);', source)
        self.assertNotIn('kRcgSe5 + 4, (rd(gGcc.va, kRcgSe5 + 4) & (1u << 20)) | (1u << 8));', source)
        self.assertIn('kI2cFunction = (1u << 2) | (2u << 6) | 3u;', source)
        self.assertIn('(7u << 2) | 3u | (7u << 6)', source)
        self.assertIn('SCL/SDA not high; refusing to start a transfer', source)

    def test_stock_cmd_db_regulator_resources_and_tcs_layout(self):
        source = (ROOT / 'scripts/YudiKeyboardProbe.cpp').read_text(encoding='utf-8')
        self.assertIn('kRscBase = 0x17a20000', source)
        self.assertIn('kTcsOffset = 0xd00', source)
        self.assertIn('kTcsStride = 672', source)
        self.assertIn('kCmdStride = 20', source)
        # cmd-db on the device reports these exact addresses; they are not
        # inferred from PMIC peripheral numbers on this downstream platform.
        self.assertIn('kLdo12Addr = 0x42e00', source)
        self.assertIn('kLdo13Addr = 0x41500', source)
        self.assertIn('kLdoModeIdle = 4', source)
        for expression in (
            'rpmhRegulatorWrite(tcs, kLdo12Addr, 1800)',
            'rpmhRegulatorWrite(tcs, kLdo12Addr + 8, kLdoModeIdle)',
            'rpmhRegulatorWrite(tcs, kLdo12Addr + 4, 1)',
            'rpmhRegulatorWrite(tcs, kLdo13Addr, 2700)',
            'rpmhRegulatorWrite(tcs, kLdo13Addr + 8, kLdoModeIdle)',
            'rpmhRegulatorWrite(tcs, kLdo13Addr + 4, 1)',
        ):
            self.assertIn(expression, source)

    def test_supply_vote_precedes_gpio_and_requires_idle_active_tcs(self):
        source = (ROOT / 'scripts/YudiKeyboardProbe.cpp').read_text(encoding='utf-8')
        self.assertIn('if ((control & kTcsAmcTrigger) || enabled)', source)
        self.assertIn('if (!powerKeyboardSupplies())', source)
        supply = source.index('if (!powerKeyboardSupplies())')
        mux = source.index('wr(gTlmm.va, 48 * kTlmmStride,')
        reset = source.index('powerController();')
        self.assertLess(supply, mux)
        self.assertLess(supply, reset)
        self.assertIn('kCmdStatusComplete = 1u << 16', source)
        self.assertIn('kTcsOffset + kRscIrqClear, 1u << tcs', source)

    def test_first_bus_trials_cover_write_direct_read_and_register_read(self):
        source = (ROOT / 'scripts/YudiKeyboardProbe.cpp').read_text(encoding='utf-8')
        self.assertIn('geni_i2c_start_write_buffer(&gBus, &command, 1)', source)
        self.assertIn('geni_i2c_start_direct_read_buffer(&gBus, frame, sizeof frame)', source)
        self.assertIn('gReads == 2', source)
        self.assertIn('changed && gRawDumps < 40', source)
        geni = (ROOT / 'scripts/GeniI2c.c').read_text(encoding='utf-8')
        self.assertIn('int geni_i2c_start_direct_read_buffer(', geni)
        self.assertIn('(GENI_OP_READ << 27)', geni)


class CoverPointerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        source = (ROOT / 'scripts/YudiKeyboardProbe.cpp').read_text(encoding='utf-8')
        start = source.index('struct CoverPointerState')
        end = source.index('void recordTouchpad', start)
        # The mapper only needs stdint and string.h; extract its self-contained block.
        block = source[start:end]
        path = Path(cls.temp.name) / 'cover-pointer.cpp'
        path.write_text('#include <stdint.h>\n#include <string.h>\n' + block +
                        '\nextern "C" unsigned yudi_test_pointer('
                        'CoverPointerState *s, const uint8_t *in, uint8_t *out) '
                        '{ return coverPointerReport(s, in, out); }\n', encoding='utf-8')
        result = subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                                '-shared', '-fPIC', str(path), '-o',
                                str(Path(cls.temp.name) / 'cover-pointer.so')],
                               capture_output=True, text=True)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        cls.lib = ctypes.CDLL(str(Path(cls.temp.name) / 'cover-pointer.so'))

        class State(ctypes.Structure):
            _fields_ = [('valid', ctypes.c_uint8), ('active', ctypes.c_uint8 * 3),
                        ('ids', ctypes.c_uint8 * 3),
                        ('x', ctypes.c_uint16 * 3), ('y', ctypes.c_uint16 * 3),
                        ('buttons', ctypes.c_uint8)]
        cls.State = State
        cls.lib.yudi_test_pointer.argtypes = [ctypes.POINTER(State), ctypes.POINTER(ctypes.c_uint8),
                                              ctypes.POINTER(ctypes.c_uint8)]
        cls.lib.yudi_test_pointer.restype = ctypes.c_uint

    def report(self, fingers, buttons=0):
        data = (ctypes.c_uint8 * 21)()
        data[0] = 0x19
        data[1] = buttons
        for i, (flags, ident, x, y) in enumerate(fingers):
            at = 2 + i * 6
            data[at] = flags
            data[at + 1] = ident
            data[at + 2] = x & 0xff
            data[at + 3] = x >> 8
            data[at + 4] = y & 0xff
            data[at + 5] = y >> 8
        data[20] = len(fingers)
        return data

    def test_single_finger_motion_and_lift(self):
        state = self.State()
        out = (ctypes.c_uint8 * 8)()
        first = self.report([(7, 4, 1000, 800)])
        self.assertEqual(self.lib.yudi_test_pointer(ctypes.byref(state), first, out), 0)
        second = self.report([(7, 4, 1020, 790)])
        self.assertEqual(self.lib.yudi_test_pointer(ctypes.byref(state), second, out), 8)
        self.assertEqual(list(out), [0x1a, 0, 20, 0, 10, 0, 0, 0])
        lifted = self.report([(2, 4, 1020, 790)])
        self.assertEqual(self.lib.yudi_test_pointer(ctypes.byref(state), lifted, out), 0)
        # A new contact with the same ID must not emit a stale delta.
        again = self.report([(7, 4, 400, 200)])
        self.assertEqual(self.lib.yudi_test_pointer(ctypes.byref(state), again, out), 0)

    def test_two_finger_vertical_motion_becomes_wheel(self):
        state = self.State()
        out = (ctypes.c_uint8 * 8)()
        self.lib.yudi_test_pointer(ctypes.byref(state), self.report([
            (7, 4, 1000, 800), (7, 5, 1100, 800)]), out)
        moved = self.report([(7, 4, 1000, 760), (7, 5, 1100, 760)])
        length = self.lib.yudi_test_pointer(ctypes.byref(state), moved, out)
        self.assertEqual(length, 8)
        self.assertEqual(out[6], 1)  # positive wheel after Y inversion

    def test_button_change_is_reported_with_motion_and_wheel(self):
        state = self.State()
        out = (ctypes.c_uint8 * 8)()
        first = self.report([(7, 4, 1000, 800)])
        self.lib.yudi_test_pointer(ctypes.byref(state), first, out)

        moved_click = self.report([(7, 4, 1020, 790)], buttons=1)
        length = self.lib.yudi_test_pointer(ctypes.byref(state), moved_click, out)
        self.assertEqual(length, 8)
        self.assertEqual(out[1], 1)
        self.assertEqual(state.buttons, 1)

        self.lib.yudi_test_pointer(ctypes.byref(state), self.report([
            (7, 4, 1000, 800), (7, 5, 1100, 800)]), out)
        wheel_click = self.report([(7, 4, 1000, 760), (7, 5, 1100, 760)], buttons=2)
        length = self.lib.yudi_test_pointer(ctypes.byref(state), wheel_click, out)
        self.assertEqual(length, 8)
        self.assertEqual(out[1], 2)
        self.assertEqual(out[6], 1)
        self.assertEqual(state.buttons, 2)


class KeyboardHidRoutingTests(unittest.TestCase):
    def test_existing_hid_device_carries_cover_report_ids(self):
        source = (ROOT / 'scripts/YudiTouch.cpp').read_text(encoding='utf-8')
        self.assertIn('0x85, 0x05', source)  # nanosic keyboard, 9 bytes
        self.assertIn('0x85, 0x19', source)  # nanosic touchpad, 21 bytes
        self.assertIn('0x09, 0x05', source)  # Touch Pad application usage
        self.assertIn('0x09, 0x22', source)  # Finger collections
        self.assertIn('0x65, 0x11', source)  # centimetres for iPadOS surface dimensions
        self.assertIn('0x85, 0x07, 0x09, 0x66', source)
        self.assertIn('IOReturn YudiTouch::getReport', source)

    def test_every_parsed_input_report_is_forwarded(self):
        probe = (ROOT / 'scripts/YudiKeyboardProbe.cpp').read_text(encoding='utf-8')
        self.assertRegex(probe, r'nanosic_walk_reports\(\s*frame, sizeof frame, forwardInputReport,')
        self.assertIn('yudi_keyboard_cover_input(report, length)', probe)
        self.assertIn('nanosic_touchpad_report(report, transformed)', probe)
        hid = (ROOT / 'scripts/YudiTouch.cpp').read_text(encoding='utf-8')
        self.assertIn('void yudi_keyboard_cover_input(const uint8_t *report, uint32_t length)', hid)
        self.assertIn('(length == 9 && report[0] == 0x05)', hid)
        self.assertIn('(length == 21 && report[0] == 0x19)', hid)
        self.assertIn('(length == 8 && report[0] == 0x1a)', hid)
        self.assertIn('yudi-kb=2', probe)

    def test_cover_logging_never_reads_past_short_reports(self):
        source = (ROOT / 'scripts/YudiTouch.cpp').read_text(encoding='utf-8')
        function = cpp_function(source, 'yudi_keyboard_cover_input')
        self.assertIsNotNone(function)
        self.assertNotIn('report[18]', function)
        self.assertNotIn('report[19]', function)
        self.assertNotIn('report[20]', function)
        self.assertIn('report[7]', function)
        self.assertIn('length', function)

    def test_pointer_mode_omits_absolute_touchpad_collection(self):
        hid = (ROOT / 'scripts/YudiTouch.cpp').read_text(encoding='utf-8')
        self.assertIn('bool mouseOnly = false;', hid)
        self.assertIn('cover->mouseOnly = mode == 2;', hid)
        descriptor = hid[hid.index('if (coverOnly) {'):hid.index('} else {', hid.index('if (coverOnly) {'))]
        self.assertIn('if (!mouseOnly)', descriptor)
        self.assertIn('if (mouseOnly)', descriptor)
        self.assertIn('yudiCoverMouseDescriptor', descriptor)

    def test_cover_is_a_separate_device_without_touchscreen_guard(self):
        hid = (ROOT / 'scripts/YudiTouch.cpp').read_text(encoding='utf-8')
        self.assertIn('volatile uint64_t coverDevice', hid)
        self.assertIn('extern "C" IOService *yudi_cover_allocate()', hid)
        self.assertIn('coverOnly = true', hid)
        self.assertIn('if (coverOnly) {', hid)
        self.assertIn('startCoverDevice(resource, coverMode)', hid)
        # The existing digitizer guard must only traverse the touchscreen device.
        self.assertIn('findEventDriver(device, 4)', hid)
        self.assertNotIn('findEventDriver(coverDevice', hid)
        # Cover descriptor excludes touchscreen report ID 3 and synthetic consumers.
        descriptor = hid[hid.index('IOReturn YudiTouch::newReportDescriptor'):
                         hid.index('bool YudiTouch::start')]
        self.assertIn('if (coverOnly)', descriptor)
        cover_branch = descriptor.split('if (coverOnly)', 1)[1].split('else', 1)[0]
        self.assertNotIn('yudiReportDescriptor', cover_branch)
        self.assertIn('yudiCoverTouchpadDescriptor', cover_branch)


class HidCoordinateRotationTests(unittest.TestCase):
    """Compile and call the production coordinate mapper on the host."""

    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.source = (ROOT / 'scripts/YudiTouch.cpp').read_text(encoding='utf-8')
        axis = cpp_function(cls.source, 'hidAxis')
        map_point = cpp_function(cls.source, 'yudi_hid_map_point')
        if not axis or not map_point:
            cls.library = None
            return
        source_path = Path(cls.temp.name) / 'hid-coordinates.cpp'
        library_path = Path(cls.temp.name) / 'libhid-coordinates.so'
        source_path.write_text(axis + '\n' + map_point + '\n', encoding='utf-8')
        result = subprocess.run([
            'c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
            str(source_path), '-o', str(library_path),
        ], capture_output=True, text=True)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        cls.library = ctypes.CDLL(str(library_path))
        cls.library.yudi_hid_map_point.argtypes = [
            ctypes.c_int, ctypes.c_int, ctypes.c_uint,
            ctypes.POINTER(ctypes.c_uint), ctypes.POINTER(ctypes.c_uint),
        ]

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def map_point(self, x, y, rotation):
        if self.library is None:
            self.fail('production yudi_hid_map_point is missing')
        out_x, out_y = ctypes.c_uint(), ctypes.c_uint()
        self.library.yudi_hid_map_point(
            x, y, rotation, ctypes.byref(out_x), ctypes.byref(out_y))
        return out_x.value, out_y.value

    def test_measured_corners_map_to_requested_landscape_positions(self):
        samples = {
            'left-top': ((600, 270), (491, 32085)),
            'right-top': ((28200, 250), (455, 682)),
            'right-bottom': ((28300, 17650), (32131, 568)),
            'left-bottom': ((700, 17660), (32149, 31971)),
            'center': ((13370, 9030), (16439, 17555)),
        }
        for name, ((raw_x, raw_y), expected) in samples.items():
            self.assertEqual(self.map_point(raw_x, raw_y, 90), expected, name)

    def test_identity_and_clamping(self):
        self.assertEqual(self.map_point(-1, 0, 0), (0, 0))
        self.assertEqual(self.map_point(0, 0, 0), (0, 0))
        self.assertEqual(self.map_point(28800, 18000, 0), (32767, 32767))


class SwipeHomeGestureTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        source = (ROOT / 'scripts/YudiTouch.cpp').read_text(encoding='utf-8')
        mapper = cpp_function(source, 'yudi_bottom_swipe_home')
        if not mapper:
            cls.lib = None
            return
        path = Path(cls.temp.name)
        (path / 'swipe.cpp').write_text(mapper + '\n', encoding='utf-8')
        result = subprocess.run([
            'c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
            str(path / 'swipe.cpp'), '-o', str(path / 'libswipe.so'),
        ], capture_output=True, text=True)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        cls.lib = ctypes.CDLL(str(path / 'libswipe.so'))
        cls.lib.yudi_bottom_swipe_home.argtypes = [
            ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_uint]
        cls.lib.yudi_bottom_swipe_home.restype = ctypes.c_uint

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def swipe(self, *args):
        if self.lib is None:
            self.fail('yudi_bottom_swipe_home is missing')
        return self.lib.yudi_bottom_swipe_home(*args)

    def test_bottom_upward_swipe_triggers_once_per_stroke_condition(self):
        self.assertEqual(self.swipe(16000, 30000, 16500, 21000, 500), 1)

    def test_top_short_sideways_and_slow_strokes_do_not_trigger(self):
        self.assertEqual(self.swipe(16000, 20000, 16000, 12000, 500), 0)
        self.assertEqual(self.swipe(16000, 30000, 16000, 25000, 500), 0)
        self.assertEqual(self.swipe(16000, 30000, 25000, 22000, 500), 0)
        self.assertEqual(self.swipe(16000, 30000, 16000, 22000, 2001), 0)


class ButtonMaskTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        source = (ROOT / 'scripts/YudiTouch.cpp').read_text(encoding='utf-8')
        mapper = cpp_function(source, 'yudi_button_mask')
        if not mapper:
            cls.lib = None
            return
        path = Path(cls.temp.name)
        (path / 'buttons.cpp').write_text(
            '#include <cstdint>\n' + mapper + '\n', encoding='utf-8')
        result = subprocess.run([
            'c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
            str(path / 'buttons.cpp'), '-o', str(path / 'libbuttons.so'),
        ], capture_output=True, text=True)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        cls.lib = ctypes.CDLL(str(path / 'libbuttons.so'))
        cls.lib.yudi_button_mask.argtypes = [ctypes.c_uint8, ctypes.c_uint8]
        cls.lib.yudi_button_mask.restype = ctypes.c_uint

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def mask(self, pon, gpio):
        if self.lib is None:
            self.fail('yudi_button_mask is missing')
        return self.lib.yudi_button_mask(pon, gpio)

    def test_uefi_verified_power_resin_and_active_low_gpio6(self):
        self.assertEqual(self.mask(0x10, 0x01), 0)
        self.assertEqual(self.mask(0x90, 0x01), 2)  # Consumer Power
        self.assertEqual(self.mask(0x10, 0x00), 4)  # Volume Increment
        self.assertEqual(self.mask(0x50, 0x01), 8)  # Volume Decrement

    def test_multiple_buttons_report_independent_bits(self):
        self.assertEqual(self.mask(0xd0, 0x00), 14)
        self.assertEqual(self.mask(0x10, 0x01), 0)


class RecoveryPolicyTests(unittest.TestCase):
    """A later watchdog stall may recover again only after real points returned."""

    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        source = (ROOT / 'scripts/YudiSpi.cpp').read_text(encoding='utf-8')
        struct_match = re.search(r'struct NvtRecoveryState \{.*?\n\};', source, re.S)
        init_fn = cpp_function(source, 'nvtRecoveryInit')
        observe_fn = cpp_function(source, 'nvtRecoveryObserve')
        scan_fn = cpp_function(source, 'nvtRecoveryScan')
        reset_fn = cpp_function(source, 'nvtRecoveryResetRuns')
        if not all((struct_match, init_fn, observe_fn, scan_fn, reset_fn)):
            cls.lib = None
            return
        path = Path(cls.temp.name)
        (path / 'recovery.cpp').write_text(
            '#include <cstdint>\n#include <cstring>\n' + struct_match.group(0) + '\n' +
            init_fn + '\n' + observe_fn + '\n' + scan_fn + '\n' + reset_fn + '\n',
            encoding='utf-8')
        result = subprocess.run([
            'c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
            str(path / 'recovery.cpp'), '-o', str(path / 'librecovery.so'),
        ], capture_output=True, text=True)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        cls.lib = ctypes.CDLL(str(path / 'librecovery.so'))

        class State(ctypes.Structure):
            _fields_ = [
                ('stuckRun', ctypes.c_uint),
                ('esdRun', ctypes.c_uint),
                ('recoveries', ctypes.c_uint),
                ('flatRun', ctypes.c_uint),
                ('liveRun', ctypes.c_uint),
                ('armed', ctypes.c_bool),
            ]

        cls.State = State
        cls.lib.nvtRecoveryInit.argtypes = [ctypes.POINTER(State)]
        cls.lib.nvtRecoveryObserve.argtypes = [
            ctypes.POINTER(State), ctypes.POINTER(ctypes.c_uint8), ctypes.c_uint]
        cls.lib.nvtRecoveryObserve.restype = ctypes.c_bool
        cls.lib.nvtRecoveryScan.argtypes = [ctypes.POINTER(State), ctypes.c_uint]
        cls.lib.nvtRecoveryScan.restype = ctypes.c_bool
        cls.lib.nvtRecoveryResetRuns.argtypes = [ctypes.POINTER(State)]

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        if self.lib is None:
            self.fail('production recovery policy is missing')
        self.state = self.State()
        self.lib.nvtRecoveryInit(ctypes.byref(self.state))

    def observe(self, fill, points=0):
        report = (ctypes.c_uint8 * 65)(*([fill] * 65))
        return self.lib.nvtRecoveryObserve(ctypes.byref(self.state), report, points)

    def stall_and_recover(self, fill=0xfd, expected=1):
        triggered = [self.observe(fill) for _ in range(10)]
        self.assertEqual(sum(triggered), 1)
        self.assertEqual(self.state.recoveries, expected)
        self.lib.nvtRecoveryResetRuns(ctypes.byref(self.state))

    def test_first_watchdog_triggers_once_and_does_not_loop_without_points(self):
        self.stall_and_recover()
        for _ in range(30):
            self.assertFalse(self.observe(0xfd))
        self.assertEqual(self.state.recoveries, 1)

    def test_real_points_after_recovery_rearm_a_later_watchdog_recovery(self):
        self.stall_and_recover()
        self.assertFalse(self.observe(0xff))
        self.assertFalse(self.observe(0xff, points=1))
        self.assertTrue(self.state.armed)
        self.stall_and_recover(expected=2)
        self.assertEqual(self.state.recoveries, 2)

    def test_normal_frames_reset_watchdog_run(self):
        for _ in range(9):
            self.assertFalse(self.observe(0xfd))
        self.assertFalse(self.observe(0x0a))
        self.assertEqual(self.state.stuckRun, 0)
        self.assertFalse(self.observe(0xfd))
        self.assertEqual(self.state.recoveries, 0)

    def test_flat_scan_windows_recover_after_six_samples(self):
        triggered = [self.lib.nvtRecoveryScan(ctypes.byref(self.state), 0)
                     for _ in range(6)]
        self.assertEqual(sum(triggered), 1)
        self.assertEqual(self.state.recoveries, 1)

    def test_occasional_scan_activity_does_not_trigger_flat_recovery(self):
        for _ in range(5):
            self.assertFalse(self.lib.nvtRecoveryScan(ctypes.byref(self.state), 0))
        self.assertFalse(self.lib.nvtRecoveryScan(ctypes.byref(self.state), 1))
        self.assertEqual(self.state.flatRun, 0)
        self.assertFalse(self.lib.nvtRecoveryScan(ctypes.byref(self.state), 0))
        self.assertEqual(self.state.recoveries, 0)

    def test_recovery_requires_three_live_windows_before_rearming(self):
        self.stall_and_recover()
        for _ in range(5):
            self.assertFalse(self.lib.nvtRecoveryScan(ctypes.byref(self.state), 0))
        self.assertFalse(self.lib.nvtRecoveryScan(ctypes.byref(self.state), 0))
        self.assertEqual(self.state.recoveries, 1)
        for _ in range(3):
            self.assertFalse(self.lib.nvtRecoveryScan(ctypes.byref(self.state), 1))
        self.assertTrue(self.state.armed)
        self.stall_and_recover(fill=0x77, expected=2)
        self.assertEqual(self.state.recoveries, 2)


class KernelHidPersonalityTests(unittest.TestCase):
    """The 21H461 prelink has no digitizer personality; match the keyboard first."""

    @classmethod
    def setUpClass(cls):
        cls.source = (ROOT / 'scripts/YudiTouch.cpp').read_text(encoding='utf-8')
        cls.board = tomllib.loads((ROOT / 'board.toml').read_text(encoding='utf-8'))

    def test_combined_descriptor_has_keyboard_consumer_and_touch_report_three(self):
        self.assertIn('yudiKeyboardDescriptor', self.source)
        self.assertIn('yudiReportDescriptor', self.source)
        self.assertIn('0x09, 0x06', self.source)
        self.assertIn('0x85, 0x01', self.source)
        self.assertIn('0x85, 0x02', self.source)
        self.assertIn('0x85, 0x03', self.source)
        self.assertIn('0x09, 0x40', self.source)
        self.assertIn('0x09, 0x30', self.source)
        self.assertIn('0x09, 0xe9', self.source)
        self.assertIn('0x09, 0xea', self.source)
        self.assertIn('yudi-buttons', self.source)
        start = self.source.index('bool YudiTouch::start(IOService *provider)')
        body = self.source[start:start + 1400]
        self.assertIn('setProperty("HIDDefaultBehavior", kOSBooleanTrue)', body)
        self.assertIn('setProperty("DigitizerCollectionDispatch", true)', body)

    def test_combined_layout_is_not_gated_by_the_report_producer(self):
        descriptor_start = self.source.index(
            'IOReturn YudiTouch::newReportDescriptor(')
        descriptor_end = self.source.index('\nbool YudiTouch::start', descriptor_start)
        descriptor = self.source[descriptor_start:descriptor_end]
        self.assertIn('sizeof yudiKeyboardDescriptor + sizeof yudiReportDescriptor', descriptor)
        self.assertNotIn('if (realHid)', descriptor)
        start = self.source.index('bool YudiTouch::start(IOService *provider)')
        before_start = self.source[start:self.source.index(
            'IOHIDDevice::start(provider)', start)]
        self.assertNotIn('if (realHid)', before_start)
        self.assertIn('setProperty("HIDDefaultBehavior", kOSBooleanTrue)', before_start)

    def test_real_touch_and_home_report_ids_do_not_collide(self):
        self.assertEqual(self.source.count('uint8_t report[kTouchReportLen] = {3};'), 2)
        self.assertNotIn('uint8_t report[7]', self.source)
        self.assertNotIn('uint8_t lift[7]', self.source)
        self.assertIn('uint8_t down[2] = {2, 0x01};', self.source)
        self.assertIn('uint8_t up[2] = {2, 0x00};', self.source)

    def test_home_diagnostic_is_bounded_and_retryable(self):
        self.assertIn('unsigned homeDelayMs = 20000;', self.source)
        self.assertIn('unsigned homeRetries = 3;', self.source)
        self.assertIn('unsigned homeRetryIntervalMs = 10000;', self.source)
        self.assertIn('unsigned homeSent = 0;', self.source)
        self.assertIn('homeSent = homeSent + 1;', self.source)
        self.assertIn('startedMs >= homeDelayMs + homeSent * homeRetryIntervalMs', self.source)
        self.assertIn('homeSent < homeRetries', self.source)

    def test_dk_disables_driverkit_and_boot_args_stay_within_limit(self):
        args = self.board['payload']['kernel_args']
        self.assertIn('dk=0', args)
        self.assertLessEqual(len(' '.join(args).encode()), 1000)


if __name__ == '__main__':
    unittest.main(verbosity=2)
