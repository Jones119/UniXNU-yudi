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


class SetupRecoveryConfigTests(unittest.TestCase):
    def test_board_declares_the_official_skip_setup_tool(self):
        board = tomllib.loads((ROOT / 'board.toml').read_text(encoding='utf-8'))
        self.assertEqual(board['payload']['skip_setup_tool'],
                         'scripts/seed-data-skip-setup.py')

    def test_full_build_has_opt_in_skip_setup(self):
        script = (ROOT / 'scripts/dev/build-all.sh').read_text(encoding='utf-8')
        self.assertIn('SKIP_SETUP=${SKIP_SETUP:-0}', script)
        self.assertIn('SKIP_SETUP_ARGS=()', script)
        self.assertIn('SKIP_SETUP_ARGS=(--skip-setup)', script)
        self.assertIn('${SKIP_SETUP_ARGS[@]+"${SKIP_SETUP_ARGS[@]}"}', script)

    def test_install_reset_has_scoped_prelaunch_setup_fallback(self):
        series = (ROOT / 'patches/xnu/series').read_text(encoding='utf-8')
        self.assertIn('yudi-setup-skip.patch', series)
        patch = (ROOT / 'patches/xnu/yudi-setup-skip.patch').read_text(encoding='utf-8')
        self.assertIn('yudi_setup_skip_preferences', patch)
        self.assertIn('PE_parse_boot_argn("data-reset"', patch)
        self.assertIn('if (reset != 1)', patch)
        self.assertIn('O_EXCL', patch)
        self.assertIn('O_NOFOLLOW', patch)
        self.assertIn('const size_t length = strlen(xml);', patch)
        self.assertNotIn('preferences[i].length', patch)
        self.assertIn('fchown', patch)
        self.assertIn('fchmod', patch)
        for name in (
            'com.apple.purplebuddy',
            'com.apple.purplebuddy.notbackedup',
            'com.apple.managedconfiguration.notbackedup',
            'com.apple.migration',
            'com.apple.springboard',
        ):
            self.assertIn(name + '.plist', patch)
        for key in (
            'SetupDone', 'SetupFinishedAllSteps', 'SetupVersion',
            'daemonizeNeedsToRun', 'ShouldRunStandardMiniBuddy',
            'LockdownActivationIndicatesCloudConfigurationAvailable',
            'LastSystemVersion', 'DMUserDataDisposition', 'BKNoWatchdogs',
            'FBLaunchWatchdogExceptions', 'MCForceShowCloudConfigurationUI',
        ):
            self.assertIn(key, patch)


class SetupTraceAndLogNoiseTests(unittest.TestCase):
    def test_setup_process_matcher_is_bounded_and_specific(self):
        import ctypes
        import re
        patch_path = ROOT / 'patches/xnu/yudi-setup-process-trace.patch'
        self.assertTrue(patch_path.is_file(), 'Setup process trace patch is missing')
        text = patch_path.read_text(encoding='utf-8')
        match = re.search(r'yudi_setup_trace_match\(const char \*name\)\s*\n?\+?\s*\{(.*?)\n\+\}', text, re.S)
        self.assertIsNotNone(match, 'self-contained matcher is missing')
        body = '\n'.join(line[1:] if line.startswith('+') else line
                         for line in match.group(0).splitlines())
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / 'matcher.c'
            library = Path(td) / 'libmatcher.so'
            source.write_text('#include <string.h>\n' + body.replace(
                'yudi_setup_trace_match(const char *name)',
                'static int yudi_setup_trace_match(const char *name)', 1) +
                '\nint yudi_test_setup_match(const char *name) '
                '{ return yudi_setup_trace_match(name); }\n')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-shared', '-fPIC', str(source), '-o', str(library)],
                           check=True, capture_output=True, text=True)
            lib = ctypes.CDLL(str(library))
            lib.yudi_test_setup_match.argtypes = [ctypes.c_char_p]
            lib.yudi_test_setup_match.restype = ctypes.c_int
            for name in ('bud', 'budd', 'Setup', 'PurpleBuddy', 'mobileactivationd',
                         'datamigrator', 'com.apple.datamigrator', 'DataMigration',
                         'KeyStore', 'AppleKeyStoreState', 'setupassistant',
                         'devicedataresetd', 'mobile_obliterator'):
                self.assertEqual(lib.yudi_test_setup_match(name.encode()), 1, name)
            for name in ('launchd', 'backboardd', 'SpringBoard', 'yudi-keyboard',
                         'not-a-setup-process', '', None):
                self.assertEqual(lib.yudi_test_setup_match(
                    name.encode() if isinstance(name, str) else name), 0, name)
            self.assertEqual(lib.yudi_test_setup_match(b'x' * 200), 0)
        self.assertNotIn('YUDI_SETUP_TRACE_LIMIT', text)
        self.assertIn('proc_getpid(p)', text)
        self.assertNotIn('uap->', text, 'must not read executable arguments')
        self.assertIn('yudi_log_flush_wait("setup-exec")', text)
        self.assertIn('yudi_log_flush_wait("setup-exit")', text)

    def test_exec_trace_covers_posix_spawn_and_execve(self):
        text = (ROOT / 'patches/xnu/yudi-setup-process-trace.patch').read_text(encoding='utf-8')
        code = [line[1:] for line in text.splitlines()
                if (line.startswith('+') and not line.startswith('+++'))
                or (line.startswith(' ') and not line.startswith('---'))]
        signature_sites = [i for i, line in enumerate(code)
                           if 'error = process_signature(p, imgp);' in line]
        self.assertGreaterEqual(len(signature_sites), 2)
        spawn_anchor = signature_sites[0]
        self.assertTrue(any('yudi_setup_trace_event(p, "exec", error);' in line
                            for line in code[spawn_anchor:spawn_anchor+6]))
        self.assertGreaterEqual(sum('yudi_setup_trace_event(p, "exec", error);' in line
                                    for line in code), 2)
        self.assertIn('void yudi_setup_trace_event(proc_t p, const char *stage, int rv);', code)

    def test_crash_report_repeat_export_is_suppressed(self):
        crash = (ROOT / 'scripts/YudiCrashLog.cpp').read_text(encoding='utf-8')
        self.assertIn('static char exportedPath[256];', crash)
        self.assertIn('static uint64_t exportedSize;', crash)
        self.assertIn('unchanged_report(', crash)
        self.assertIn('exportedTargetPath', crash)
        self.assertIn('exportedTargetSize', crash)
        self.assertIn('exportedAnyPath', crash)
        self.assertIn('exportedAnySize', crash)
        self.assertIn('same report already exported; next candidate', crash)
        self.assertIn('if (strcmp(selected, picks.target) == 0)', crash)
        self.assertIn('if (strcmp(selected, picks.any) == 0)', crash)
        self.assertIn('exportedPath, path, sizeof(exportedPath)', crash)
        self.assertIn('exportedSize = size;', crash)

    def test_private_var_unmount_has_bounded_phase_markers(self):
        path = ROOT / 'patches/xnu/yudi-private-var-unmount-trace.patch'
        self.assertTrue(path.is_file(), 'unmount phase trace patch is missing')
        text = path.read_text(encoding='utf-8')
        self.assertIn('strcmp(mp->mnt_vfsstat.f_mntonname, "/private/var")', text)
        for phase in ('sync-enter', 'sync-exit', 'vflush-enter', 'vflush-exit',
                      'iterdrain-enter', 'iterdrain-exit', 'vfs-unmount-enter',
                      'vfs-unmount-exit', 'dev-close-enter', 'dev-close-exit',
                      'refdrain-enter', 'refdrain-exit'):
            self.assertIn(phase, text)
        self.assertIn('yudi_log_flush_wait("unmount")', text)
        self.assertIn('error = VFS_SYNC(mp, MNT_WAIT, ctx);', text)
        self.assertNotIn('VFS_SYNC(mp, MNT_NOWAIT', text)
        # The probe must not alter the force flags or retry policy.
        self.assertIn('error = vflush(mp, NULLVP, SKIPSWAP | SKIPSYSTEM  | SKIPROOT | lflags);', text)
        self.assertIn('error = VFS_UNMOUNT(mp, flags, ctx);', text)

    def test_vflush_trace_covers_iteration_drain_reclaim_and_clean(self):
        series = (ROOT / 'patches/xnu/series').read_text(encoding='utf-8')
        self.assertIn('yudi-vflush-trace.patch', series)
        path = ROOT / 'patches/xnu/yudi-vflush-trace.patch'
        self.assertTrue(path.is_file(), 'vflush phase trace patch is missing')
        text = path.read_text(encoding='utf-8')
        self.assertIn('strcmp(mp->mnt_vfsstat.f_mntonname, "/private/var")', text)
        self.assertIn('mp->mnt_lflag & MNT_LUNMOUNT', text)
        self.assertNotIn('YUDI_VFLUSH_TRACE_LIMIT', text)
        self.assertNotIn('__sync_fetch_and_add(&yudi_vflush_trace_events', text)
        self.assertIn('yudi_log_flush_wait("vflush")', text)
        for phase in ('iterate-lock', 'prepare-enter', 'prepare-exit',
                      'terminate-wait', 'drain-enter', 'drain-exit',
                      'vgone-enter', 'vgone-exit', 'vclean-enter',
                      'vclean-exit', 'reload-enter', 'reload-exit',
                      'clear-enter', 'clear-exit'):
            self.assertIn(phase, text)
        self.assertIn('yudi_log_flush_wait("vflush")', text)
        self.assertIn('msleep(&vp->v_lflag, &vp->v_lock, PVFS, "vflush", NULL);', text)
        self.assertIn('vnode_drain(vnode_t vp)', text)
        self.assertIn('vclean(vp, flags | DOCLOSE);', text)
        self.assertIn('vclean(vp, 0);', text)
        # This patch is additive: no existing wait, reclaim or retry line is replaced.
        removed = [line for line in text.splitlines()
                   if line.startswith('-') and not line.startswith('---')]
        self.assertEqual(removed, [])

    def test_last_unmount_pass_keeps_read_only_volumes(self):
        series = (ROOT / 'patches/xnu/series').read_text(encoding='utf-8')
        self.assertIn('yudi-reboot-readonly-unmount.patch', series)
        self.assertLess(series.index('yudi-vflush-trace.patch'),
                        series.index('yudi-reboot-readonly-unmount.patch'))
        path = ROOT / 'patches/xnu/yudi-reboot-readonly-unmount.patch'
        self.assertTrue(path.is_file(), 'read-only shutdown skip patch is missing')
        text = path.read_text(encoding='utf-8')
        self.assertIn('!uip->u_only_non_system && (mp->mnt_flag & MNT_RDONLY)', text)
        self.assertIn('skipped (read-only)', text)
        self.assertIn('mount_iterdrop(mp);     // VFS_ITERATE_CB_DROPREF', text)
        # The first pass still unmounts and syncs Data; only the last pass skips.
        self.assertIn('unmount(%d) %s\\n', text)
        removed = [line for line in text.splitlines()
                   if line.startswith('-') and not line.startswith('---')]
        self.assertEqual(removed, [])

    def test_drain_wait_reports_output_owner_and_iocount_holders(self):
        text = (ROOT / 'patches/xnu/yudi-vflush-trace.patch').read_text(encoding='utf-8')
        board = (ROOT / 'board.toml').read_text(encoding='utf-8')
        self.assertIn('out=%d owner=%p', text)
        self.assertIn('yudi_iocount_dump(vp)', text)
        self.assertGreaterEqual(text.count('yudi_iocount_record(vp, 1, __LINE__'), 5)
        self.assertGreaterEqual(text.count('yudi_iocount_record(vp, -1, __LINE__'), 1)
        header = (ROOT / 'patches/xnu/yudi-iocount-history.patch').read_text(encoding='utf-8')
        self.assertIn('v_iocount_history', header)
        self.assertIn('#define YUDI_IOCOUNT_HISTORY 64', header)
        self.assertIn('uint32_t dumped;', header)
        self.assertIn('yudi-iocount-history.patch',
                      (ROOT / 'patches/xnu/series').read_text(encoding='utf-8'))
        self.assertIn('OSBacktrace', text)
        self.assertIn('YUDI_IOCOUNT_STACK_FRAMES', text)
        self.assertIn('void *stack[', text)
        self.assertIn('YUDI_IOCOUNT_TRACK_LIMIT', text)
        self.assertIn('yudi-iocount: stack', text)
        self.assertIn('yudi-iocount-trace', text)
        self.assertNotIn('"yudi-iocount-trace=1"', board)
        self.assertIn('yudi-log=3:0x08', board)
        self.assertIn('yudi_iocount_trace_active', text)
        self.assertNotIn('no_vnode_drain', board)
        self.assertIn('yudi_iocount_history', text)

    def test_persistent_log_is_append_only_and_reports_gaps(self):
        boot_log = (ROOT / 'scripts/YudiBootLog.cpp').read_text(encoding='utf-8')
        reader = (ROOT / 'scripts/read-yudi-log.py').read_text(encoding='utf-8')
        self.assertIn('kYudiLogStreamBlock', boot_log)
        self.assertIn('streamSequence', boot_log)
        self.assertIn('streamDropped', boot_log)
        self.assertIn('ringOverruns', boot_log)
        self.assertIn('streamOverflow', boot_log)
        self.assertIn('native_ufs_log_write', boot_log)
        self.assertIn('YUDILOGS', boot_log)
        self.assertIn('FLAG_STREAM', reader)
        self.assertIn('streamDropped', reader)
        self.assertIn('truncated', reader)
        # A later flush from a surviving CPU must not overwrite the panic header.
        self.assertIn('panicRecorded', boot_log)

    def test_high_frequency_input_logs_are_rate_limited(self):
        keyboard = (ROOT / 'scripts/YudiKeyboardProbe.cpp').read_text(encoding='utf-8')
        self.assertIn('const bool shouldLogTrial = gReads <= 3 || (gReads % 500) == 0;', keyboard)
        self.assertIn('if (shouldLogTrial)', keyboard)
        self.assertIn('constexpr uint32_t kStatusInterval = 500;', keyboard)

        spi = (ROOT / 'scripts/YudiSpi.cpp').read_text(encoding='utf-8')
        self.assertIn('changes <= 8 || (changes % 256) == 0', spi)
        self.assertIn('mcapSamples <= 8 || (mcapSamples % 60) == 0', spi)
        self.assertIn('liveSamples % 120 == 0', spi)
        self.assertIn('evtSamples % 120 == 0', spi)

        touch = (ROOT / 'scripts/YudiTouch.cpp').read_text(encoding='utf-8')
        self.assertIn('nextStatusMs = ms + 30000', touch)
        self.assertIn('IOSleep(30000)', touch)
        self.assertIn('(coverReports % 250) == 1', touch)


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
