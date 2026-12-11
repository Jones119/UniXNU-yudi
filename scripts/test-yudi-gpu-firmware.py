#!/usr/bin/env python3
import hashlib
import importlib.util
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / 'scripts/build-yudi-gpu-firmware.py'
SPEC = importlib.util.spec_from_file_location('yudi_gpu_firmware', TOOL)
builder = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = builder
SPEC.loader.exec_module(builder)


class GpuFirmwareArchiveTests(unittest.TestCase):
    ZAP = ROOT / '.cache/firmware/stock-firmware/vendor/firmware/a730_zap.mdt'

    def test_zap_elf_load_segments_fit_reservation(self):
        if not self.ZAP.is_file():
            self.skipTest('stock ZAP is not cached')
        data = self.ZAP.read_bytes()
        self.assertEqual(data[:4], b'\x7fELF')
        self.assertEqual(data[4], 1)  # ELF32
        self.assertEqual(data[5], 1)  # little endian
        phoff = int.from_bytes(data[28:32], 'little')
        entsize = int.from_bytes(data[42:44], 'little')
        count = int.from_bytes(data[44:46], 'little')
        self.assertEqual(entsize, 32)
        loads = []
        for i in range(count):
            off = phoff + i * entsize
            if int.from_bytes(data[off:off + 4], 'little') != 1:
                continue
            file_off = int.from_bytes(data[off + 4:off + 8], 'little')
            vaddr = int.from_bytes(data[off + 8:off + 12], 'little')
            file_size = int.from_bytes(data[off + 16:off + 20], 'little')
            mem_size = int.from_bytes(data[off + 20:off + 24], 'little')
            loads.append((vaddr, mem_size, file_off, file_size))
        self.assertEqual(loads, [(0x1000, 0x8bc, 0x1000, 0x8bc)])
        self.assertEqual(max(vaddr + size for vaddr, size, _, _ in loads), 0x18bc)
        self.assertLessEqual(max(vaddr + size for vaddr, size, _, _ in loads), 0x2000)

    def test_manifest_pins_all_required_images(self):
        pins = builder.load_pins(ROOT / 'proprietary-files.txt')
        self.assertEqual(set(pins), {'gmu_gen70000.bin', 'a730_sqe.fw'})
        self.assertEqual(pins['gmu_gen70000.bin'],
                         'b2d3f0e2a98fd6259ab9ffef16df63265542e6cc9a970d53d476e823d432042a')
        self.assertEqual(pins['a730_sqe.fw'],
                         'e67d1829f57fc8326d806234b932dc3b78e28a9940df34c70752f17d5f38b7aa')

    def test_package_emits_symbols_and_rejects_tampering(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            source = root / 'firmware'
            source.mkdir()
            payloads = {'gmu_gen70000.bin': b'gmu', 'a730_sqe.fw': b'sqe'}
            pins = {}
            for name, payload in payloads.items():
                (source / name).write_bytes(payload)
                pins[name] = hashlib.sha256(payload).hexdigest()
            output = root / 'out'
            report = builder.package(source, pins, output)
            self.assertTrue(report['firmware_qualified'] is False)
            self.assertEqual(report['images']['gmu_gen70000.bin']['bytes'], 3)
            assembly = (output / 'yudi-gpu-firmware.S').read_text()
            self.assertIn('_native_adreno_firmware_image:', assembly)
            self.assertIn('_native_adreno_sqe_firmware_image:', assembly)
            self.assertIn('.quad 3', assembly)
            (source / 'a730_sqe.fw').write_bytes(b'tampered')
            with self.assertRaisesRegex(ValueError, 'SHA-256'):
                builder.package(source, pins, output)


if __name__ == '__main__':
    unittest.main()
