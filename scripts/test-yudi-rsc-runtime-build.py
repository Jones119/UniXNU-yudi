#!/usr/bin/env python3
"""Build-metadata guards for the single shared apps RSC runtime archive."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]


class RuntimeBuildMetadataTests(unittest.TestCase):
    def test_board_builds_runtime_once_before_consumers(self):
        text = (ROOT / "board.toml").read_text()
        matches = re.findall(r'"([^"]*build-yudi-rsc-runtime\.py[^"]*)"', text)
        self.assertEqual(matches, ["build-yudi-rsc-runtime.py"])
        runtime = text.index('"build-yudi-rsc-runtime.py"')
        for consumer in ("build-yudi-gpu-power-probe.py",
                         "build-yudi-gpu-clock-probe.py",
                         "build-yudi-keyboard.py"):
            self.assertLess(runtime, text.index(f'"{consumer}"'), consumer)

    def test_defconfig_force_loads_runtime_exactly_once_before_keyboard(self):
        text = (ROOT / "configs/yudi_defconfig").read_text()
        needle = "{tree}/build/yudi-rsc-runtime/libYudiRscRuntime.a"
        self.assertEqual(text.count(needle), 1)
        self.assertIn("-Wl,-force_load," + needle, text)
        line = next(line for line in text.splitlines()
                    if "CONFIG_XNU_EXTRA_LD_ARCHIVES" in line)
        self.assertLess(line.index(needle),
                        line.index("{tree}/build/yudi-keyboard/libYudiKeyboard.a"))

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
        for consumer in ("build-yudi-gpu-power-probe.py",
                         "build-yudi-gpu-clock-probe.py"):
            text = (ROOT / "scripts" / consumer).read_text()
            self.assertNotIn("yudi_icc_lease.c", text, consumer)
            self.assertNotIn("yudi_rsc_runtime.c", text, consumer)
            self.assertNotIn("yudi_rsc_runtime_xnu.cpp", text, consumer)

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
