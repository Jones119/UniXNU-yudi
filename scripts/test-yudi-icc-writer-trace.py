#!/usr/bin/env python3
"""Host tests for opt-in keyboard RPMh writer observation.

The real keyboard C++ is compiled with IOKit/MMIO stubs. No device or kernel
image is used. Trace-on/off MMIO operation streams must be identical.
"""
from __future__ import annotations

import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / "scripts"
PARSER_PATH = HERE / "yudi_icc_writer_log.py"
SPEC = importlib.util.spec_from_file_location("yudi_icc_writer_log", PARSER_PATH)
assert SPEC and SPEC.loader
writer_parser = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(writer_parser)


def build_harness(directory: Path) -> Path:
    clang = shutil.which("clang++")
    if not clang:
        raise unittest.SkipTest("clang++ required")
    output = directory / "keyboard-writer-host"
    sources = [HERE / "test_yudi_keyboard_writer_host.cpp",
               HERE / "YudiKeyboardProbe.cpp", HERE / "GeniI2c.c"]
    cmd = [clang, "-std=c++17", "-Wall", "-Wextra", "-Werror",
           "-Wno-deprecated-declarations", "-Wno-unused-parameter",
           "-Wno-c99-designator", "-Wno-reorder-init-list",
           "-DYUDI_KEYBOARD_WRITER_HOST=1",
           "-I", str(HERE), "-I", str(HERE / "yudi-gpu"),
           "-I", str(HERE / "test-iokit/include"),
           "-I", str(HERE / "yudi-gpu/test-iokit/include"),
           "-x", "c++", *map(str, sources), "-o", str(output)]
    proc = subprocess.run(cmd, text=True, capture_output=True)
    if proc.returncode:
        raise AssertionError(proc.stderr)
    return output


class WriterTraceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="yudi-kb-writer-")
        cls.binary = build_harness(Path(cls.temp.name))

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_host(self, mode: str, trace: bool = True):
        proc = subprocess.run([str(self.binary), mode, "1" if trace else "0"],
                              text=True, capture_output=True, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("HARNESS_RC=0", proc.stderr)
        payload = json.loads(proc.stderr.split("HARNESS_JSON=", 1)[1])
        payload["stdout"] = proc.stdout
        return proc, payload

    def test_success_mmio_sequence_identical_trace_off_on(self):
        off, a = self.run_host("success", False)
        on, b = self.run_host("success", True)
        self.assertEqual(a["mmio"], b["mmio"])
        self.assertEqual(a["delays"], b["delays"])
        self.assertEqual(a["legacy"], b["legacy"])
        self.assertNotIn(writer_parser.MARKER, off.stdout)
        result = writer_parser.parse_log(on.stdout)
        self.assertEqual(result["operations"], 6)
        self.assertEqual(result["successes"], 6)
        self.assertEqual(result["timeouts"], 0)
        self.assertGreaterEqual(result["records"], 6 * 9 + 1)

    def test_timeout_preserves_real_rc_and_no_fake_cleanup(self):
        _, result = self.run_host("timeout", True)
        parsed = writer_parser.parse_log(result["stdout"], expect_six=False)
        self.assertEqual(parsed["operations"], 1)
        self.assertEqual(parsed["timeouts"], 1)
        summary = json.loads("{}") if False else None
        rows = writer_parser.records(result["stdout"])
        summary = next(r for r, _ in rows if r["kind"] == "summary")
        self.assertNotEqual(summary["rc"], 0)
        self.assertEqual(summary["cleanup_performed"], 0)
        self.assertEqual(summary["complete_seen"], 0)
        cleanup = next(r for r, _ in rows if r["kind"] == "cleanup")
        self.assertEqual(cleanup["performed"], 0)

    def test_session_failure_is_explicit_unbound(self):
        _, result = self.run_host("badsession", True)
        rows = writer_parser.records(result["stdout"])
        self.assertTrue(rows)
        for rec, _ in rows:
            self.assertEqual(rec["session"], writer_parser.ZERO_SESSION)
            self.assertNotEqual(rec["session_parse_rc"], 0)
        self.assertEqual(rows[0][0]["kind"], "run")
        parsed = writer_parser.parse_log(result["stdout"])
        self.assertEqual(parsed["operations"], 0)
        self.assertIn(parsed["session_parse_rc"], (-1, -2))

    def test_timeout_mmio_identical_and_bounded(self):
        off, a = self.run_host("timeout", False)
        on, b = self.run_host("timeout", True)
        self.assertEqual(a["mmio"], b["mmio"])
        self.assertEqual(a["delays"], b["delays"])
        self.assertEqual(len(b["delays"]), 5000)
        rows = writer_parser.records(b["stdout"])
        self.assertLessEqual(len(rows), 12)

    def test_default_off_has_no_trace_or_extra_mmio(self):
        proc, result = self.run_host("success", False)
        self.assertNotIn(writer_parser.MARKER, proc.stdout)
        self.assertGreater(len(result["mmio"]), 0)
        self.assertEqual(result["delays"], [])  # first poll completes immediately

    def test_malformed_types_and_extra_fields_are_rejected(self):
        _, result = self.run_host("success", True)
        rows = writer_parser.records(result["stdout"])
        rec = dict(rows[2][0])
        rec["value"] = "1"
        text = result["stdout"].splitlines()
        line = next(line for line in text if '"kind": "phase"' in line or
                    '"kind":"phase"' in line)
        marker = writer_parser.MARKER
        prefix = line.split(marker, 1)[0]
        bad = prefix + marker + json.dumps(rec)
        text = [bad if item == line else item for item in text]
        with self.assertRaises(writer_parser.ParseError):
            writer_parser.parse_log("\n".join(text))

    def test_sequence_anomaly_is_rejected(self):
        _, result = self.run_host("success", True)
        text = result["stdout"]
        lines = text.splitlines()
        marker = writer_parser.MARKER
        index = next(i for i, line in enumerate(lines) if marker in line)
        rec = json.loads(lines[index].split(marker, 1)[1])
        rec["seq"] += 1
        lines[index] = lines[index].split(marker, 1)[0] + marker + json.dumps(rec)
        with self.assertRaises(writer_parser.ParseError):
            writer_parser.parse_log("\n".join(lines))

    def test_complete_and_cleanup_do_not_prove_global_or_lock(self):
        _, result = self.run_host("success", True)
        parsed = writer_parser.parse_log(result["stdout"])
        self.assertFalse(parsed["complete_is_global_completion"])
        self.assertFalse(parsed["cleanup_proves_unified_lock"])
        self.assertEqual(parsed["owner"], "UNKNOWN")
        self.assertEqual(parsed["rsc_generation"], "UNKNOWN")
        self.assertEqual(parsed["unified_lock"], "UNKNOWN")
        self.assertEqual(parsed["cross_voter_order"], "UNKNOWN")


if __name__ == "__main__":
    unittest.main(verbosity=2)
