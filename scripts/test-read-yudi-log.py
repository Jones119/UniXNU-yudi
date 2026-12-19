#!/usr/bin/env python3
"""Host tests for scripts/read-yudi-log.py without a device.

The waiting loop added for a freshly booted recovery image is exercised with a
fake clock and a fake adb, so every case is deterministic and none of them
touches USB, fastboot or the device. The real log read stays NOT_RUN here.
"""
from __future__ import annotations

import importlib.util
import subprocess
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts/read-yudi-log.py"
SPEC = importlib.util.spec_from_file_location("read_yudi_log", SCRIPT)
assert SPEC and SPEC.loader
read_log = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(read_log)


class FakeClock:
    """Deterministic monotonic clock; sleep advances it instead of waiting."""

    def __init__(self, start=1000.0):
        self.now = start
        self.sleeps: list[float] = []

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        self.sleeps.append(seconds)
        self.now += seconds


class FakeResult:
    def __init__(self, stdout="", stderr="", returncode=0):
        self.stdout = stdout
        self.stderr = stderr
        self.returncode = returncode


class FakeAdb:
    """Answers the three adb calls the reader makes, in order."""

    def __init__(self, devices=(), identities=(), listing=None):
        self.devices = list(devices)
        self.identities = list(identities)
        self.listing = listing or FakeResult(stdout=" unixnu\n")
        self.calls: list[tuple[str, ...]] = []
        self.device_calls = 0
        self.identity_calls = 0

    def __call__(self, serial, *args, capture=False, check=True):
        self.calls.append((serial,) + args)
        if args == ("devices",):
            index = min(self.device_calls, len(self.devices) - 1)
            self.device_calls += 1
            return FakeResult(stdout=self.devices[index])
        if args == ("shell", "id"):
            index = min(self.identity_calls, len(self.identities) - 1)
            self.identity_calls += 1
            return self.identities[index]
        if args == ("shell", "ls", "-l", "/dev/block/by-name"):
            return self.listing
        raise AssertionError("unexpected adb call: %r" % (args,))


NO_DEVICE = "List of devices attached\n\n"
ONE_DEVICE = "List of devices attached\n5329c7f4\trecovery\n"
TWO_DEVICES = ("List of devices attached\n5329c7f4\trecovery\n"
               "emulator-5554\tdevice\n")
ROOT_ID = FakeResult(stdout="uid=0(root) gid=0(root) context=u:r:su:s0\n")


class ReaderWaitTests(unittest.TestCase):
    def setUp(self):
        self.original_time = read_log.time
        self.original_adb = read_log.adb
        self.addCleanup(self.restore)
        self.clock = FakeClock()
        read_log.time = self.clock

    def restore(self):
        read_log.time = self.original_time
        read_log.adb = self.original_adb

    def install(self, fake):
        read_log.adb = fake
        return fake

    def test_explicit_serial_never_probes_adb(self):
        fake = self.install(FakeAdb(devices=[NO_DEVICE]))
        self.assertEqual(read_log.resolve_serial("5329c7f4", 240.0), "5329c7f4")
        self.assertEqual(fake.calls, [])

    def test_resolve_serial_waits_for_the_device(self):
        fake = FakeAdb(devices=[NO_DEVICE, NO_DEVICE, ONE_DEVICE])
        self.install(fake)
        self.assertEqual(read_log.resolve_serial(None, 10.0), "5329c7f4")
        self.assertEqual(fake.device_calls, 3)
        self.assertEqual(len(self.clock.sleeps), 2)
        self.assertTrue(all(0.1 <= value <= 2.0 for value in self.clock.sleeps))

    def test_resolve_serial_timeout_zero_reports_absence(self):
        fake = FakeAdb(devices=[NO_DEVICE])
        self.install(fake)
        with self.assertRaises(SystemExit) as caught:
            read_log.resolve_serial(None, 0.0)
        self.assertIn("no adb device", str(caught.exception))
        self.assertEqual(fake.device_calls, 1)
        self.assertEqual(self.clock.sleeps, [])

    def test_resolve_serial_rejects_several_devices(self):
        self.install(FakeAdb(devices=[TWO_DEVICES]))
        with self.assertRaises(SystemExit) as caught:
            read_log.resolve_serial(None, 10.0)
        self.assertIn("several adb devices", str(caught.exception))
        self.assertEqual(self.clock.sleeps, [])

    def test_reader_environment_waits_for_the_root_shell(self):
        fake = FakeAdb(devices=[ONE_DEVICE],
                       identities=[FakeResult(stdout="", returncode=1),
                                   FakeResult(stdout="", returncode=1),
                                   ROOT_ID])
        self.install(fake)
        identity = read_log.reader_environment("5329c7f4", "unixnu", 10.0)
        self.assertIn("uid=0", identity)
        self.assertEqual(fake.identity_calls, 3)
        self.assertEqual(len(self.clock.sleeps), 2)

    def test_reader_environment_timeout_zero_probes_once(self):
        fake = FakeAdb(devices=[ONE_DEVICE],
                       identities=[FakeResult(stdout="", returncode=1)])
        self.install(fake)
        with self.assertRaises(SystemExit) as caught:
            read_log.reader_environment("5329c7f4", "unixnu", 0.0)
        self.assertIn("not a root shell", str(caught.exception))
        self.assertEqual(fake.identity_calls, 1)
        self.assertEqual(self.clock.sleeps, [])

    def test_reader_environment_requires_the_partition_node(self):
        fake = FakeAdb(devices=[ONE_DEVICE], identities=[ROOT_ID],
                       listing=FakeResult(stdout=" mmcblk0\n"))
        self.install(fake)
        with self.assertRaises(SystemExit) as caught:
            read_log.reader_environment("5329c7f4", "unixnu", 0.0)
        self.assertIn("/dev/block/by-name/unixnu is missing",
                      str(caught.exception))


class CommandLineTests(unittest.TestCase):
    def run_script(self, *args):
        return subprocess.run([sys.executable, str(SCRIPT)] + list(args),
                              text=True, capture_output=True, timeout=60)

    def test_help_documents_the_wait_option(self):
        proc = self.run_script("--help")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("--wait-adb", proc.stdout)
        self.assertIn("--partition", proc.stdout)

    def test_invalid_partition_is_rejected_before_adb(self):
        proc = self.run_script("--partition", "bad/name", "--wait-adb", "0")
        self.assertEqual(proc.returncode, 1, proc.stderr)
        self.assertIn("invalid partition name", proc.stderr)

    def test_non_numeric_wait_is_a_usage_error(self):
        proc = self.run_script("--wait-adb", "soon")
        self.assertEqual(proc.returncode, 2)
        self.assertIn("--wait-adb", proc.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
