#!/usr/bin/env python3
import hashlib
import importlib.util
import sys
import tempfile
import tomllib
import unittest
from unittest import mock
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / 'scripts/check-yudi.py'
SPEC = importlib.util.spec_from_file_location('check_yudi', TOOL)
check = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = check
SPEC.loader.exec_module(check)


class PreflightTests(unittest.TestCase):
    def test_real_board_arguments_fit(self):
        board = tomllib.loads((ROOT / 'board.toml').read_text(encoding='utf-8'))
        args = board['payload']['kernel_args']
        size = check.kernel_args_bytes(args)
        self.assertLess(size, 1000)
        # 40 B, not 50 B: on 2026-12-20 the maintainer lowered the margin so the
        # stage31 clock write candidate could add yudi-gmu31-clock-write=0
        # (932 B -> 957 B, 53 -> 54 switches; the count exception is recorded in
        # AGENTS.md). The margin itself is still enforced here.
        self.assertGreaterEqual(1000 - size, 40)
        joined = ' '.join(args)
        self.assertNotIn('yudi-sig-regs=1', joined)
        self.assertNotIn('yudi-ioservice=1', joined)
        self.assertNotIn('offline-legacy-unit-scale=2', joined)
        self.assertIn('yudi-kb=2', joined)

    def test_missing_input_fails_with_path(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            board = {'payload': {'kernel_args': ['x=1']}}
            problems = check.check_inputs(root, board, root / 'missing-uefi', None, require_seed=True)
            self.assertTrue(any('vendor_boot.img' in problem for problem in problems))
            self.assertTrue(any('owner-data-100g.dbr' in problem for problem in problems))
            self.assertTrue(any('yudi.dtb' in problem for problem in problems))

    def test_hash_mismatch_is_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            target = root / 'input.img'
            target.write_bytes(b'actual')
            problems = check.check_hash(target, '0' * 64, 'test input')
            self.assertEqual(len(problems), 1)
            self.assertIn('SHA-256', problems[0])
            self.assertEqual(check.check_hash(target, hashlib.sha256(b'actual').hexdigest(), 'test'), [])

    def test_boot_dtb_must_be_base_not_adt(self):
        self.assertTrue(check.dtb_is_boot_base(480 * 1024))
        self.assertFalse(check.dtb_is_boot_base(2800))
        self.assertFalse(check.dtb_is_boot_base(0))

    def test_stage_boot_dtb_is_idempotent_and_refuses_overwrite(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            source = root / 'uefi/Resources/DTBs/yudi.dtb'
            source.parent.mkdir(parents=True)
            data = bytes(range(256)) * (480 * 1024 // 256)
            source.write_bytes(data)
            digest = hashlib.sha256(data).hexdigest()
            with mock.patch.object(check, 'BOOT_DTB_SHA256', digest):
                self.assertEqual(check.stage_boot_dtb(root, root / 'uefi', root / 'tree'), [])
                destination = root / 'tree/build/yudi/yudi.dtb'
                self.assertEqual(destination.read_bytes(), data)
                self.assertEqual(check.stage_boot_dtb(root, root / 'uefi', root / 'tree'), [])
                destination.write_bytes(b'unexpected')
                problems = check.stage_boot_dtb(root, root / 'uefi', root / 'tree')
                self.assertTrue(any('refusing to overwrite' in p for p in problems))
                self.assertEqual(destination.read_bytes(), b'unexpected')
                destination.unlink()
                outside = root / 'outside.dtb'
                outside.write_bytes(b'outside')
                destination.symlink_to(outside)
                problems = check.stage_boot_dtb(root, root / 'uefi', root / 'tree')
                self.assertTrue(any('symlink' in p for p in problems))
                self.assertFalse(outside.is_symlink())
                self.assertEqual(outside.read_bytes(), b'outside')

    def test_default_series_keeps_symbols_referenced_by_display_archive(self):
        series = (ROOT / 'patches/xnu/series').read_text()
        self.assertIn('yudi-bb-sample.patch', series)
        self.assertNotIn('yudi-signal-trace.patch\n', series)
        self.assertNotIn('yudi-open-trace.patch\n', series)
        probe = (ROOT / 'scripts/YudiDisplayProbe.cpp').read_text()
        self.assertIn('yudi_bb_sample()', probe)

    def test_firmware_only_does_not_require_payload_seed(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            uefi = root / 'uefi'
            (uefi / 'Platforms/Xiaomi/yudiPkg').mkdir(parents=True)
            (uefi / 'Platforms/Xiaomi/yudiPkg/yudi.dsc').write_text('# test')
            board = {'firmware': {'dsc': 'Platforms/Xiaomi/yudiPkg/yudi.dsc'},
                     'payload': {'kernel_args': []}}
            problems = check.check_firmware(uefi, board)
            self.assertEqual(problems, [])


if __name__ == '__main__':
    unittest.main()
