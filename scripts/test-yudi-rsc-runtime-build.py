#!/usr/bin/env python3
"""Build-metadata guards for the single shared apps RSC runtime archive."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
import unittest.mock

ROOT = Path(__file__).resolve().parents[1]


class RuntimeBuildMetadataTests(unittest.TestCase):
    def test_board_builds_runtime_and_cx_once_before_consumers(self):
        text = (ROOT / "board.toml").read_text()
        for builder in ("build-yudi-rsc-runtime.py",
                        "build-yudi-cx-runtime.py"):
            matches = re.findall(rf'"([^"]*{re.escape(builder)}[^"]*)"', text)
            self.assertEqual(matches, [builder])
        runtime = text.index('"build-yudi-rsc-runtime.py"')
        cx = text.index('"build-yudi-cx-runtime.py"')
        self.assertLess(runtime, cx)
        for consumer in ("build-yudi-gpu-power-probe.py",
                         "build-yudi-gpu-clock-probe.py",
                         "build-yudi-keyboard.py"):
            self.assertLess(runtime, text.index(f'"{consumer}"'), consumer)
        for consumer in ("build-yudi-gpu-power-probe.py",
                         "build-yudi-gpu-clock-probe.py"):
            self.assertLess(cx, text.index(f'"{consumer}"'), consumer)

    def test_defconfig_force_loads_runtime_and_cx_once_adjacent(self):
        text = (ROOT / "configs/yudi_defconfig").read_text()
        runtime = "{tree}/build/yudi-rsc-runtime/libYudiRscRuntime.a"
        cx = "{tree}/build/yudi-cx-runtime/libYudiCxRuntime.a"
        keyboard = "{tree}/build/yudi-keyboard/libYudiKeyboard.a"
        for needle in (runtime, cx):
            self.assertEqual(text.count(needle), 1, needle)
            self.assertIn("-Wl,-force_load," + needle, text)
        line = next(line for line in text.splitlines()
                    if "CONFIG_XNU_EXTRA_LD_ARCHIVES" in line)
        runtime_flag = "-Wl,-force_load," + runtime
        cx_flag = "-Wl,-force_load," + cx
        self.assertIn(runtime_flag + " " + cx_flag, line)
        self.assertLess(line.index(cx), line.index(keyboard))
        # CX/runtime are base archives; GPU probes remain opt-in at link time.
        self.assertNotIn("libYudiGpuPowerProbe.a", line)
        self.assertNotIn("libYudiGpuClockProbe.a", line)

    def test_keyboard_archive_has_no_second_lease_object(self):
        text = (ROOT / "scripts/build-yudi-keyboard.py").read_text()
        self.assertNotIn("yudi_icc_lease.c", text)
        self.assertNotIn("yudi_icc_lease.o", text)
        self.assertIn("YudiKeyboardProbe.o", text)

    def test_runtime_archive_excludes_host_stubs_and_keyboard(self):
        text = (ROOT / "scripts/build-yudi-rsc-runtime.py").read_text()
        for source in ("yudi_icc_lease.c", "yudi_rsc_runtime.c",
                       "yudi_rsc_runtime_xnu.cpp"):
            self.assertEqual(text.count(source), 1, source)
        for forbidden in ("test_yudi", "test-iokit", "pthread",
                          "YudiKeyboardProbe", "YudiGpuPowerProbe",
                          "YudiGpuClockProbe"):
            self.assertNotIn(forbidden, text)

    def test_keyboard_has_no_private_runtime_or_lock(self):
        text = (ROOT / "scripts/YudiKeyboardProbe.cpp").read_text()
        self.assertNotIn("gRscRuntime", text)
        self.assertNotIn("gRscLock", text)
        self.assertNotIn("IORecursiveLockAlloc", text)
        self.assertNotIn("yudi_il_runtime_init", text)
        self.assertIn("yudi_rsc_runtime_initialize", text)
        self.assertIn("yudi_rsc_runtime_acquire", text)
        self.assertIn("yudi_rsc_runtime_bind", text)
        self.assertIn("yudi_rsc_runtime_release", text)

    def test_no_second_device_archive_compiles_runtime_or_lease(self):
        runtime = "build-yudi-rsc-runtime.py"
        for pattern in ("yudi_icc_lease.c", "yudi_rsc_runtime.c"):
            owners = []
            for path in (ROOT / "scripts").glob("build-*.py"):
                if pattern in path.read_text():
                    owners.append(path.name)
            self.assertEqual(owners, [runtime], pattern)
        cx = "build-yudi-cx-runtime.py"
        for pattern in ("yudi_cx_power.c", "yudi_cx_lease.c"):
            owners = []
            for path in (ROOT / "scripts").glob("build-*.py"):
                if pattern in path.read_text():
                    owners.append(path.name)
            self.assertEqual(owners, [cx], pattern)
        for consumer in ("build-yudi-gpu-power-probe.py",
                         "build-yudi-gpu-clock-probe.py"):
            text = (ROOT / "scripts" / consumer).read_text()
            self.assertNotIn("yudi_icc_lease.c", text, consumer)
            self.assertNotIn("yudi_rsc_runtime.c", text, consumer)
            self.assertNotIn("yudi_rsc_runtime_xnu.cpp", text, consumer)
            self.assertNotIn("yudi_cx_power.c", text, consumer)
            self.assertNotIn("yudi_cx_lease.c", text, consumer)

    def test_cx_builder_members_and_stale_archive_replacement(self):
        import importlib.util
        from pathlib import Path as PathType
        spec = importlib.util.spec_from_file_location(
            "cx_builder", ROOT / "scripts/build-yudi-cx-runtime.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        self.assertEqual(module.EXPECTED_MEMBERS,
                         ("yudi_cx_power.o", "yudi_cx_lease.o"))
        with tempfile.TemporaryDirectory(prefix="yudi-cx-ar-") as directory:
            out = PathType(directory)
            stale = out / "stale-host-test.o"
            stale.write_bytes(b"not a Mach-O object but must not be packed")
            archive = out / "libYudiCxRuntime.a"
            # A pre-existing archive containing a stale member is replaced,
            # not opened with `ar rcs` and appended to.
            subprocess.run(["xcrun", "ar", "rcs", str(archive), str(stale)],
                           check=True, capture_output=True)
            objects = [out / "yudi_cx_power.o", out / "yudi_cx_lease.o"]
            for obj in objects:
                obj.write_bytes(b"placeholder")
            module.archive_objects(archive, objects)
            self.assertEqual(module.archive_members(archive),
                             list(module.EXPECTED_MEMBERS))
            # A second consecutive build must also replace, not append.
            module.archive_objects(archive, objects)
            self.assertEqual(module.archive_members(archive),
                             list(module.EXPECTED_MEMBERS))

    def test_power_and_clock_use_line_archive_member_parser(self):
        for consumer in ("build-yudi-gpu-power-probe.py",
                         "build-yudi-gpu-clock-probe.py"):
            text = (ROOT / "scripts" / consumer).read_text()
            with self.subTest(consumer=consumer):
                self.assertIn("archive_object_members", text)
                self.assertNotIn(".stdout.split()", text)

    def test_cx_archive_members_ignore_only_exact_bsd_symdef_rows(self):
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            "cx_builder_ar", ROOT / "scripts/build-yudi-cx-runtime.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        expected = ["yudi_cx_power.o", "yudi_cx_lease.o"]
        for metadata in ("__.SYMDEF SORTED", "__.SYMDEF"):
            with self.subTest(metadata=metadata):
                result = subprocess.CompletedProcess(
                    args=["ar", "t"], returncode=0,
                    stdout=metadata + "\n" + "\n".join(expected) + "\n",
                    stderr="")
                with unittest.mock.patch("yudi_kernel_archive.subprocess.run",
                                          return_value=result):
                    self.assertEqual(
                        module.archive_members(Path("libYudiCxRuntime.a")),
                        expected)

    def test_cx_member_exactness_rejects_extra_and_missing(self):
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            "cx_builder_members", ROOT / "scripts/build-yudi-cx-runtime.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        module.validate_members(list(module.EXPECTED_MEMBERS))
        for members in (
            ["yudi_cx_power.o"],
            ["yudi_cx_power.o", "yudi_cx_lease.o", "stale-host-test.o"],
            ["yudi_cx_power.o", "yudi_cx_lease.o", "__.SYMDEF_EXTRA"],
        ):
            with self.subTest(members=members):
                with self.assertRaises(SystemExit):
                    module.validate_members(members)

    def test_cx_strict_nm_rejects_empty_garbage_missing_and_host(self):
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            "cx_builder_nm", ROOT / "scripts/build-yudi-cx-runtime.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        complete = module.ALLOWED_UNDEFINED_SYMBOLS
        report = ''.join(f'U {symbol}\n' for symbol in sorted(complete))
        self.assertEqual(module.parse_undefined_symbols(report), complete)
        for bad in ('', '  \n', 'garbage\n'):
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    module.parse_undefined_symbols(bad)
        with self.assertRaises(ValueError):
            module.parse_undefined_symbols(report, returncode=1,
                                           stderr='bad object')
        missing = report.replace('U _yudi_rsc_runtime_bind\n', '')
        with self.assertRaises(ValueError):
            module.parse_undefined_symbols(missing)
        with self.assertRaises(ValueError):
            module.parse_undefined_symbols(report + 'U pthread_mutex_lock\n')
        with self.assertRaises(ValueError):
            module.parse_undefined_symbols(
                '0000000000000000 T _yudi_rsc_runtime_acquire\n')

    def test_registry_snapshot_is_diagnostics_not_hardware_generation(self):
        header = (ROOT / "scripts/yudi_rsc_runtime.h").read_text()
        source = (ROOT / "scripts/yudi_rsc_runtime.c").read_text()
        self.assertIn("yudi_rsc_runtime_registry_snapshot", header)
        self.assertIn("last_release_cleanup_complete", header)
        self.assertIn("same_lock", header)
        self.assertNotIn("hardware_rsc_generation", header)
        self.assertNotIn("hardware_rsc_generation", source)

    def test_single_global_singleton_and_atomic_once(self):
        text = (ROOT / "scripts/yudi_rsc_runtime.c").read_text()
        self.assertEqual(text.count("static YudiIccRuntime g_runtime"), 1)
        self.assertIn("__atomic_compare_exchange_n", text)
        self.assertNotIn("if (!g_runtime.initialized)", text)
        xnu = (ROOT / "scripts/yudi_rsc_runtime_xnu.cpp").read_text()
        self.assertIn("IORecursiveLockAlloc", xnu)
        self.assertNotIn("pthread", xnu)


if __name__ == "__main__":
    unittest.main(verbosity=2)
