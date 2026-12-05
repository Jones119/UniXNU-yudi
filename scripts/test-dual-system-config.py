#!/usr/bin/env python3
"""Regression checks for the yudi split layout and reproducible build inputs."""
import importlib.util
import subprocess
import sys
import tempfile
import tomllib
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


class DualSystemConfigTests(unittest.TestCase):
    def test_board_describes_android_and_unixnu_geometry(self):
        board = tomllib.loads((ROOT / 'board.toml').read_text(encoding='utf-8'))
        self.assertEqual(board['userdata']['first_lba'], 3413504)
        self.assertEqual(board['userdata']['last_lba'], 29627903)
        self.assertEqual(board['unixnu'], {
            'first_lba': 29627904,
            'last_lba': 61731583,
            'lba_bytes': 4096,
        })
        self.assertIn('native-ufs-root-partition=unixnu', board['payload']['kernel_args'])

    def test_log_reader_accepts_partition_selection(self):
        result = subprocess.run(
            [sys.executable, str(ROOT / 'scripts/read-yudi-log.py'), '--help'],
            capture_output=True, text=True, check=True)
        self.assertIn('--partition', result.stdout)
        self.assertIn('unixnu', result.stdout)

    def test_build_uses_preserved_100g_data_seed(self):
        script = (ROOT / 'scripts/dev/build-all.sh').read_text(encoding='utf-8')
        self.assertIn('owner-data-100g.dbr', script)

    def test_fixed_unixnu_journal_is_disabled(self):
        patches = list((ROOT / 'patches/shengu-ufs').glob('*journal*.patch'))
        self.assertEqual(len(patches), 1, 'one dedicated journal policy patch is required')
        text = patches[0].read_text(encoding='utf-8')
        self.assertIn('gJournalLba = 0', text)
        self.assertNotIn('+  gJournalLba = layout->userdataFirst + 2400000ULL', text)


class UfsPatchIdempotenceTests(unittest.TestCase):
    def test_applied_patch_with_changed_context_is_not_reapplied(self):
        spec = importlib.util.spec_from_file_location(
            'build_yudi_ufs', ROOT / 'scripts/build-yudi-ufs.py')
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)

        with tempfile.TemporaryDirectory() as temporary:
            tree = Path(temporary)
            repo = tree / 'driver'
            repo.mkdir()
            source = repo / 'NativeUfs.cpp'
            source.write_text(''.join(f'line {i:02d}\n' for i in range(1, 21)), encoding='utf-8')
            subprocess.run(['git', '-C', str(repo), 'init', '-q'], check=True)
            subprocess.run(['git', '-C', str(repo), 'config', 'user.email', 'test@example.invalid'], check=True)
            subprocess.run(['git', '-C', str(repo), 'config', 'user.name', 'Test'], check=True)
            subprocess.run(['git', '-C', str(repo), 'add', 'NativeUfs.cpp'], check=True)
            subprocess.run(['git', '-C', str(repo), 'commit', '-qm', 'base'], check=True)

            lines = source.read_text(encoding='utf-8').splitlines()
            lines[7] = 'applied yudi diagnostic'
            source.write_text('\n'.join(lines) + '\n', encoding='utf-8')
            patch_dir = tree / 'patches/shengu-ufs'
            patch_dir.mkdir(parents=True)
            patch = patch_dir / '0001-context-drift.patch'
            patch.write_text(subprocess.check_output(
                ['git', '-C', str(repo), 'diff', '--', 'NativeUfs.cpp'], text=True), encoding='utf-8')
            subprocess.run(['git', '-C', str(repo), 'add', 'NativeUfs.cpp'], check=True)
            subprocess.run(['git', '-C', str(repo), 'commit', '-qm', 'diagnostic'], check=True)

            # A later UFS patch changes a context line, exactly like 0001 vs 0002+.
            lines[9] = 'later adjacent change'
            source.write_text('\n'.join(lines) + '\n', encoding='utf-8')
            subprocess.run(['git', '-C', str(repo), 'add', 'NativeUfs.cpp'], check=True)
            subprocess.run(['git', '-C', str(repo), 'commit', '-qm', 'later'], check=True)
            self.assertEqual(subprocess.run(
                ['git', '-C', str(repo), 'apply', '--reverse', '--check', '-C0', str(patch)],
                capture_output=True).returncode, 0)

            before = source.read_bytes()
            module.apply_driver_patches(tree, source)
            self.assertEqual(source.read_bytes(), before)


if __name__ == '__main__':
    unittest.main()
