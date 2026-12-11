#!/usr/bin/env python3
import hashlib
import importlib.util
import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / 'scripts/firmware_inventory.py'
SPEC = importlib.util.spec_from_file_location('firmware_inventory', TOOL)
fw = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = fw
SPEC.loader.exec_module(fw)


class FirmwareInventoryTests(unittest.TestCase):
    def test_real_inventory_covers_all_components_and_key_hashes(self):
        records = fw.load_records(ROOT / 'firmware-sources.toml', ROOT)
        groups = {record.group for record in records}
        self.assertEqual(groups, {'qca6490', 'bt', 'adsp', 'cdsp', 'slpi', 'gpu'})
        self.assertEqual(len(records), 303)
        by_name = {record.name: record for record in records}
        self.assertEqual(by_name['qca6490/amss.bin'].sha256,
                         'a626cfc1882b3e386154fac655652005e8f20ff0176b4c63de99cd082d5d75c2')
        self.assertEqual(by_name['qca6490/amss20.bin'].source, 'modem_a:/image/qca6490')
        self.assertEqual(by_name['adsp.mdt'].sha256,
                         '8f116df2cb9abe715db6a8914b1ab6683f95ef731a2baceb95498d826fc8cfbf')
        self.assertEqual(by_name['hpbtfw20.tlv'].source, 'bluetooth_a:/image')
        self.assertEqual(by_name['a730_sqe.fw'].source, 'vendor.img:/firmware')
        self.assertEqual(by_name['a730_zap.mbn'].sha256,
                         '9a3dbbaedda3615506bf46d5069b4bda57c33b5b280fca4ba28ddefbc0b54b7b')
        self.assertEqual(by_name['gmu_gen70000.bin'].sha256,
                         'b2d3f0e2a98fd6259ab9ffef16df63265542e6cc9a970d53d476e823d432042a')

    def test_verification_distinguishes_missing_and_exact_files(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            modem = root / 'modem'
            qca = modem / 'qca6490'
            qca.mkdir(parents=True)
            payload = b'wlan firmware'
            (qca / 'amss.bin').write_bytes(payload)
            record = fw.Record('qca6490', 'qca6490/amss.bin', 'modem_a:/image',
                               hashlib.sha256(payload).hexdigest(), '/mnt/yudi-modem/image/qca6490/amss.bin')
            result = fw.verify_record(record, {'modem': modem, 'bt': None, 'vendor': None})
            self.assertEqual(result.status, 'ok')
            self.assertEqual(Path(result.path), qca / 'amss.bin')

            (qca / 'amss.bin').write_bytes(b'tampered')
            result = fw.verify_record(record, {'modem': modem, 'bt': None, 'vendor': None})
            self.assertEqual(result.status, 'mismatch')
            self.assertIn('expected', result.detail)

            (qca / 'amss.bin').unlink()
            result = fw.verify_record(record, {'modem': modem, 'bt': None, 'vendor': None})
            self.assertEqual(result.status, 'missing')

            result = fw.verify_record(record, {'modem': None, 'bt': None, 'vendor': None})
            self.assertEqual(result.status, 'root-unavailable')

    def test_vendor_root_accepts_mount_and_firmware_layouts(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            payload = b'a730 firmware'
            digest = hashlib.sha256(payload).hexdigest()
            record = fw.Record('gpu', 'a730_sqe.fw', 'vendor.img:/firmware', digest,
                               '/mnt/yudi-vendor/firmware/a730_sqe.fw')
            mount = root / 'vendor-root'
            firmware = mount / 'firmware'
            firmware.mkdir(parents=True)
            (firmware / 'a730_sqe.fw').write_bytes(payload)
            for vendor_root in (mount, firmware):
                with self.subTest(vendor_root=vendor_root.name):
                    result = fw.verify_record(record, {'vendor': vendor_root})
                    self.assertEqual(result.status, 'ok', result.detail)
                    self.assertEqual(Path(result.path), firmware / 'a730_sqe.fw')

    def test_strict_group_and_json_report(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            inventory = root / 'inventory.txt'
            digest = hashlib.sha256(b'x').hexdigest()
            inventory.write_text(f'{digest}  /mnt/yudi-bt/image/hpbtfw20.tlv\n')
            config = root / 'sources.toml'
            config.write_text('''[group.bt]\ninventory = "inventory.txt"\nsource = "bluetooth_a:/image"\nmount = "/mnt/yudi-bt/image"\nkind = "bt"\ncache = "bt"\n''')
            records = fw.load_records(config, root)
            self.assertEqual(len(records), 1)
            bt = root / 'bt'
            bt.mkdir()
            (bt / 'hpbtfw20.tlv').write_bytes(b'x')
            report = fw.verify(records, {'modem': None, 'bt': bt, 'vendor': None})
            self.assertEqual(report['summary'], {'ok': 1, 'missing': 0, 'mismatch': 0, 'root-unavailable': 0})
            rendered = json.dumps(report)
            self.assertIn('hpbtfw20.tlv', rendered)
            self.assertTrue(fw.strict_success(report, {'bt'}))
            self.assertFalse(fw.strict_success(report, {'qca6490'}))

    def test_proprietary_manifest_key_hashes_match_inventory(self):
        records = {record.name: record.sha256 for record in fw.load_records(
            ROOT / 'firmware-sources.toml', ROOT)}
        rows = {}
        for raw in (ROOT / 'proprietary-files.txt').read_text(encoding='utf-8').splitlines():
            line = raw.strip()
            if not line or line.startswith('#'):
                continue
            name, separator, digest = line.partition('|')
            self.assertEqual(separator, '|', line)
            if name.startswith('stock-firmware/'):
                relative = name.removeprefix('stock-firmware/')
                for prefix in ('modem/image/', 'bluetooth/image/', 'vendor/firmware/'):
                    if relative.startswith(prefix):
                        relative = relative.removeprefix(prefix)
                        break
                rows[relative] = digest
        self.assertGreaterEqual(len(rows), 12)
        for name, digest in rows.items():
            self.assertIn(name, records)
            self.assertEqual(records[name], digest, name)

    def test_invalid_inventory_and_unsafe_relative_path_fail(self):
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / 'bad.txt'
            p.write_text('not-a-hash  /mnt/yudi-modem/image/adsp.mdt\n')
            with self.assertRaises(ValueError):
                fw.parse_inventory(p, 'adsp', 'modem_a:/image', '/mnt/yudi-modem/image')
            p.write_text('a' * 64 + '  /mnt/yudi-modem/image/../../escape.bin\n')
            with self.assertRaises(ValueError):
                fw.parse_inventory(p, 'adsp', 'modem_a:/image', '/mnt/yudi-modem/image')


if __name__ == '__main__':
    unittest.main()
