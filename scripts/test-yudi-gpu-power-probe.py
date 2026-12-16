#!/usr/bin/env python3
"""Host tests for the real gated GPU power probe and shared RSC lease."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / "scripts"


def build_harness(directory: Path) -> Path:
    compiler = shutil.which("clang++")
    if not compiler:
        raise unittest.SkipTest("clang++ required")
    output = directory / "gpu-power-host"
    sources = [HERE / "test-yudi-power/main.cpp",
               HERE / "YudiGpuPowerProbe.cpp",
               HERE / "yudi-gpu/yudi_cx_power.c",
               HERE / "yudi-gpu/yudi_cx_lease.c",
               HERE / "yudi_rsc_runtime.c",
               HERE / "yudi-gpu/yudi_icc_lease.c"]
    sanitize = os.environ.get("YUDI_POWER_SANITIZE") == "1"
    cmd = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
           "-Wno-unused-parameter", "-Wno-c99-designator",
           "-Wno-reorder-init-list", "-DYUDI_POWER_WRITER_HOST=1",
           *(["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
             if sanitize else []),
           "-I", str(HERE), "-I", str(HERE / "yudi-gpu"),
           "-I", str(HERE / "test-yudi-power/include"),
           "-I", str(HERE / "test-iokit/include"),
           "-x", "c++", *map(str, sources),
           "-Wl,--wrap=yudi_rsc_runtime_acquire",
           "-Wl,--wrap=yudi_rsc_runtime_bind",
           "-Wl,--wrap=yudi_rsc_runtime_release",
           "-Wl,--wrap=yudi_rsc_runtime_register_writer",
           "-pthread", "-o", str(output)]
    proc = subprocess.run(cmd, text=True, capture_output=True)
    if proc.returncode:
        raise AssertionError(proc.stderr)
    return output


class GpuPowerProbeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="yudi-power-probe-")
        cls.binary = build_harness(Path(cls.temp.name))

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_probe(self, stage=2, lock=False, mode="success", fault=None,
                  expect_rc=0, env_extra=None):
        env = os.environ.copy()
        env.pop("YUDI_POWER_FAULT", None)
        if fault:
            env["YUDI_POWER_FAULT"] = fault
        if env_extra:
            env.update(env_extra)
        proc = subprocess.run([str(self.binary), str(stage),
                               "1" if lock else "0", mode],
                              text=True, capture_output=True, env=env,
                              timeout=90)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn(f"HARNESS_RC={expect_rc}", proc.stderr)
        payload = json.loads(proc.stderr.split("HARNESS_JSON=", 1)[1])
        payload["stdout"] = proc.stdout
        payload["stderr"] = proc.stderr
        return payload

    @staticmethod
    def digest(value):
        return hashlib.sha256(json.dumps(
            value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()

    @staticmethod
    def writes(result, window=None):
        return [op for op in result["mmio"] if op["kind"] == "W" and
                (window is None or op["window"] == window)]

    def test_stage1_never_initializes_or_acquires(self):
        off = self.run_probe(1, False)
        on = self.run_probe(1, True)
        self.assertEqual(on["mmio"], off["mmio"])
        self.assertEqual(on["lock_calls"], 0)
        self.assertEqual(on["unlock_calls"], 0)
        self.assertEqual(on["init_state"], 0)
        self.assertEqual(on["writes"] if "writes" in on else self.writes(on), [])
        self.assertEqual(on["unregistered"], 3)

    def test_lock_off_stage2_stage3_timeout_match_saved_baseline(self):
        for name, stage, mode in (("stage2", 2, "success"),
                                  ("stage3", 3, "success"),
                                  ("timeout", 2, "timeout")):
            with self.subTest(name=name):
                current = self.run_probe(stage, False, mode,
                                         expect_rc=5 if mode == "timeout" else 0)
                baseline = json.loads((HERE / "test-yudi-power" / "baseline" /
                                       f"{name}.json").read_text())
                self.assertEqual(len(current["mmio"]), baseline["mmio_ops"])
                self.assertEqual(len(self.writes(current)), baseline["mmio_writes"])
                self.assertEqual(self.digest(current["mmio"]),
                                 baseline["mmio_sha256"])
                self.assertEqual(self.digest(current["delays"]),
                                 baseline["delays_sha256"])
                self.assertEqual(len(current["delays"]), baseline["delay_count"])
                self.assertEqual(current["sleeps"], baseline["sleeps"])
                self.assertEqual(hashlib.sha256(current["stdout"].encode()).hexdigest(),
                                 baseline["stdout_sha256"])
                self.assertEqual(current["lock_calls"], 0)
                self.assertEqual(current["unlock_calls"], 0)

    def test_lock_on_success_releases_before_gdsc_and_sleep(self):
        for stage in (2, 3):
            with self.subTest(stage=stage):
                off = self.run_probe(stage, False)
                on = self.run_probe(stage, True)
                self.assertEqual(on["mmio"], off["mmio"])
                self.assertEqual(on["delays"], off["delays"])
                self.assertEqual(on["lock_calls"], 1)
                self.assertEqual(on["unlock_calls"], 1)
                self.assertEqual(on["locked"], 0)
                self.assertEqual(on["lease_state"], 4)
                self.assertEqual(on["releases"], 1)
                self.assertEqual(on["retained"], 0)
                clean = next(i for i, e in enumerate(on["events"])
                             if e.startswith("release-clean"))
                if stage == 3:
                    sleep = next(i for i, e in enumerate(on["events"])
                                 if e.startswith("sleep-5000"))
                    self.assertLess(clean, sleep)
                    release_mmio = int(on["events"][clean].split("mmio=")[1].split(":")[0])
                    sleep_mmio = int(on["events"][sleep].split("mmio=")[1].split(":")[0])
                    # Seven issue writes plus one status read per poll and
                    # cleanup reads/writes precede release; GDSC writes later.
                    self.assertEqual(release_mmio, 40)
                    self.assertGreater(sleep_mmio, release_mmio)
                self.assertEqual(on["unregistered"], 2)
                self.assertEqual(on["registry_rc"], 0)
                self.assertEqual((on["keyboard_registered"],
                                  on["keyboard_same"]), (0, 0))
                self.assertEqual((on["clock_registered"],
                                  on["clock_same"]), (1, 0))
                self.assertEqual(on["last_release_owner"], 2)
                self.assertEqual(on["last_release_cleanup"], 1)
                self.assertEqual(on["last_release_rc"], 0)

    def test_timeout_retains_tcs_without_extra_cleanup_or_gdsc(self):
        off = self.run_probe(2, False, "timeout", expect_rc=5)
        on = self.run_probe(2, True, "timeout", expect_rc=5,
                            env_extra={"YUDI_POWER_POST_ACQUIRE": "1"})
        self.assertEqual(on["mmio"], off["mmio"])
        self.assertEqual(on["delays"], off["delays"])
        self.assertEqual(on["lock_calls"], 1)
        self.assertEqual(on["unlock_calls"], 1)
        self.assertEqual(on["locked"], 0)
        self.assertEqual(on["lease_state"], 7)
        self.assertEqual(on["releases"], 0)
        self.assertEqual(on["retained"], 1)
        self.assertEqual(on["blocked0"], 1)
        self.assertEqual(on["post_acquire_rc"], -145)  # TCS RETAINED
        self.assertEqual(on["last_release_owner"], 2)
        self.assertEqual(on["last_release_cleanup"], 0)
        self.assertEqual(on["last_release_rc"], 0)
        self.assertEqual(on["sleeps"], [0])
        self.assertFalse(any(op["window"] == 0x03d90000 and op["kind"] == "W"
                             for op in on["mmio"]))
        self.assertEqual(len(self.writes(on)), 7)  # original seven issue writes only

    def test_all_busy_and_preblocked_tcs_clean_or_skip(self):
        busy = self.run_probe(2, True, fault="all-busy", expect_rc=5)
        self.assertEqual(self.writes(busy), [])
        self.assertEqual(busy["lock_calls"], 1)
        self.assertEqual(busy["unlock_calls"], 1)
        self.assertEqual(busy["lease_state"], 4)
        self.assertEqual(busy["releases"], 1)
        self.assertEqual(busy["retained"], 0)
        self.assertTrue(any(e.startswith("release-clean") for e in busy["events"]))

        blocked = self.run_probe(2, True, fault="preblock0")
        self.assertEqual(blocked["blocked0"], 1)
        binds = [e for e in blocked["events"]
                 if e.startswith("bind-enter:owner=2:")]
        self.assertEqual(len(binds), 1)
        self.assertIn("tcs=1", binds[0])
        self.assertEqual(blocked["releases"], 1)

    def test_init_register_acquire_and_binding_fail_closed(self):
        init = self.run_probe(2, True, fault="init", expect_rc=5)
        self.assertEqual(self.writes(init), [])
        self.assertEqual(init["lock_calls"], 0)
        self.assertEqual(init["init_state"], 3)

        register = self.run_probe(2, True, fault="register", expect_rc=5)
        self.assertEqual(self.writes(register), [])
        self.assertEqual(register["lock_calls"], 0)

        acquire = self.run_probe(2, True, fault="acquire", expect_rc=5)
        self.assertEqual(self.writes(acquire), [])
        self.assertEqual(acquire["lock_calls"], 0)
        self.assertEqual(acquire["unlock_calls"], 0)

        bind = self.run_probe(2, True, fault="bind", expect_rc=5)
        self.assertEqual(self.writes(bind), [])
        self.assertEqual(bind["lock_calls"], 1)
        self.assertEqual(bind["unlock_calls"], 1)
        self.assertEqual(bind["lease_state"], 7)
        self.assertEqual(bind["retained"], 1)
        self.assertEqual(bind["blocked0"], 1)

    def test_keyboard_power_threads_serialize_and_cannot_reuse_retained_tcs(self):
        proc = subprocess.run([str(self.binary), "race"], text=True,
                              capture_output=True, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("PASS: keyboard/power shared singleton race", proc.stdout)

    def test_release_failure_balances_mutex_but_blocks_stage3(self):
        result = self.run_probe(3, True, fault="release", expect_rc=5)
        self.assertEqual(result["lock_calls"], 1)
        self.assertEqual(result["unlock_calls"], 1)
        self.assertEqual(result["locked"], 0)
        self.assertEqual(result["lease_state"], 3)  # still HELD, not fake RELEASED
        self.assertEqual(result["releases"], 0)
        self.assertEqual(result["sleeps"], [0])
        self.assertFalse(any(e.startswith("sleep-5000") for e in result["events"]))
        self.assertFalse(any(op["window"] == 0x03d90000 and op["kind"] == "W"
                             for op in result["mmio"]))


if __name__ == "__main__":
    unittest.main(verbosity=2)
