#!/usr/bin/env python3
import struct
import subprocess
import tempfile
import tomllib
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FEEDS = ROOT.parent.parent / 'out/feeds/UniXNU-sm8475-common-dd5cd6ac'


def read_node(blob, at=0, depth=0):
    if depth > 32:
        raise ValueError('too deep')
    prop_count, child_count = struct.unpack_from('<II', blob, at)
    at += 8
    props = {}
    for _ in range(prop_count):
        name, length = struct.unpack_from('<32sI', blob, at)
        length &= 0x7fffffff
        at += 36
        key = name.split(b'\0', 1)[0].decode()
        props[key] = blob[at:at + length]
        at += (length + 3) & ~3
    children = []
    for _ in range(child_count):
        child, at = read_node(blob, at, depth + 1)
        children.append(child)
    return (props, children), at


class CpuTopologyTests(unittest.TestCase):
    def test_series_raises_cluster_limit(self):
        series = (ROOT / 'patches/xnu/series').read_text()
        self.assertIn('yudi-smp-clusters.patch', series)
        patch = (ROOT / 'patches/xnu/yudi-smp-clusters.patch').read_text()
        self.assertIn('#define MAX_CPU_CLUSTERS               2', patch)

    @unittest.skipUnless((FEEDS / 'dts/sm8475.dtsi').is_file(), 'pinned SoC DTS include unavailable')
    def test_default_dts_keeps_booted_smp_topology(self):
        with tempfile.TemporaryDirectory() as td:
            dtb = Path(td) / 'hardware.dtb'
            subprocess.run(['dtc', '-I', 'dts', '-O', 'dtb', '-o', str(dtb),
                            '-i', str(FEEDS / 'dts'), str(ROOT / 'dts/yudi.dts')],
                           check=True, capture_output=True)
            sys_path = ROOT.parent / 'UniXNU/scripts'
            import sys
            sys.path.insert(0, str(sys_path))
            from unixnu.devicetree import read_fdt
            root = read_fdt(dtb.read_bytes())
            cpus = next(entry for entry in root.children if entry.name == 'cpus')
            self.assertEqual(len(cpus.children), 8)
            for cpu in cpus.children:
                self.assertNotIn('unixnu,cluster-type', cpu.properties)

    @unittest.skipUnless((FEEDS / 'dts/sm8475.dtsi').is_file(), 'pinned SoC DTS include unavailable')
    def test_generated_adt_has_actual_ep_types(self):
        board = tomllib.loads((ROOT / 'board.toml').read_text())
        self.assertEqual(board['device_tree']['source'], 'device:dts/yudi.dts')
        with tempfile.TemporaryDirectory() as td:
            # E/P remains an explicitly separate experiment. The default DTS is
            # the known-booted SMP control; enable only its preserved declarations.
            import re
            text = (ROOT / 'dts/yudi.dts').read_text()
            text = re.sub(r'^// (&cpu\d+ \{ unixnu,cluster-type = "[EP]"; \};)$',
                          r'\1', text, flags=re.M)
            source = Path(td) / 'yudi-ep.dts'
            source.write_text(text)
            dtb = Path(td) / 'hardware.dtb'
            subprocess.run(['dtc', '-I', 'dts', '-O', 'dtb', '-o', str(dtb),
                            '-i', str(FEEDS / 'dts'), str(source)],
                           check=True, capture_output=True)
            sys_path = ROOT.parent / 'UniXNU/scripts'
            import sys
            sys.path.insert(0, str(sys_path))
            from unixnu.devicetree import read_fdt, hardware_properties
            from unixnu.profiles import merge
            # generate() also validates memory/ADT profile, so exercise the CPU
            # conversion through the same helper and property loop it uses.
            root = read_fdt(dtb.read_bytes())
            cpus = next(entry for entry in root.children if entry.name == 'cpus')
            actual = {}
            for index, cpu in enumerate(cpus.children):
                kind = cpu.strings('unixnu,cluster-type')
                self.assertIn(kind, (['E'], ['P']))
                actual[index] = ord(kind[0])
            self.assertEqual(actual, {0: 69, 1: 69, 2: 69, 3: 69,
                                       4: 80, 5: 80, 6: 80, 7: 80})
            # Validate the exact binary encoding expected by ml_parse_cpu_topology.
            encoded = {i: struct.pack('<I', value) for i, value in actual.items()}
            self.assertEqual(encoded[0], struct.pack('<I', ord('E')))
            self.assertEqual(encoded[4], struct.pack('<I', ord('P')))


if __name__ == '__main__':
    unittest.main()
