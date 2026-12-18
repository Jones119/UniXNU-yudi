#!/usr/bin/env python3
"""Build and run the real stage40 emitter with host IOKit equivalents.

These are host memory reads, never MMIO or device evidence. Outputs are fed
through the strict census parser; failure profiles must parse as failures.
"""
from __future__ import annotations

import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / "scripts/yudi-gpu"
PARSER_PATH = ROOT / "scripts/yudi_icc_census_log.py"
SPEC = importlib.util.spec_from_file_location("census_log_e2e", PARSER_PATH)
assert SPEC and SPEC.loader
census_log = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(census_log)


def build_harness(directory: Path) -> Path:
    clang = shutil.which("clang++")
    if not clang:
        raise unittest.SkipTest("clang++ required for IOKit host emitter test")
    sources = [
        "test_yudi_icc_census_xnu_host.cpp",
        "yudi_icc_census_xnu.cpp", "yudi_icc_census_probe.c",
        "yudi_icc_census_jsonl.c",
        "yudi_icc_census.c", "yudi_icc_sampler.c", "yudi_icc.c",
        "yudi_cmd_db.c", "yudi_cx_power.c", "yudi_session_id.c",
    ]
    output = directory / "census-xnu-host"
    cmd = [clang, "-std=c++17", "-Wall", "-Wextra", "-Werror",
           "-Wno-deprecated", "-g", "-O1",
           "-DYUDI_ICC_CENSUS_HOST_FAULTS=1",
           "-I", str(HERE), "-I", str(HERE / "test-iokit/include")]
    for source in sources:
        # Compile C sources as C++ only for the existing archive-equivalent
        # host harness; production clang compiles them as C.
        cmd += ["-x", "c++", str(HERE / source)]
    cmd += ["-o", str(output)]
    proc = subprocess.run(cmd, text=True, capture_output=True)
    if proc.returncode:
        raise AssertionError(f"harness build failed:\n{proc.stderr}")
    return output


class EmitterTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="yudi-census-e2e-")
        cls.binary = build_harness(Path(cls.temp.name))

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_profile(self, profile: str):
        proc = subprocess.run([str(self.binary), profile], text=True,
                              capture_output=True, timeout=20)
        self.assertIn("HARNESS_RC=", proc.stderr)
        rows, lines = census_log.records_with_lines(proc.stdout)
        return proc, rows, lines

    def parse(self, proc, allow_errors=True):
        return census_log.parse_log(proc.stdout, allow_read_errors=allow_errors)

    def test_success_145_contiguous(self):
        proc, rows, _ = self.run_profile("success")
        self.assertEqual(len(rows), 145, proc.stdout[-2000:])
        self.assertEqual([r["seq"] for r in rows], list(range(1, 146)))
        self.assertEqual(rows[-1]["kind"], "summary")
        self.assertEqual(rows[-1]["seq"], 145)
        result = self.parse(proc, allow_errors=False)
        self.assertTrue(result["success"])
        self.assertEqual(result["sequence"], 145)
        self.assertEqual(result["profile"], "collection")

    def test_badsession_unbound_8(self):
        proc, rows, _ = self.run_profile("badsession")
        self.assertEqual(len(rows), 8)
        self.assertEqual([r["seq"] for r in rows], list(range(1, 9)))
        self.assertEqual(rows[0]["session"], "00000000-0000-0000-0000-000000000000")
        self.assertEqual(rows[-1]["bound"], 0)
        self.assertEqual(rows[-1]["rc"], -80)
        result = self.parse(proc)
        self.assertFalse(result["success"])
        self.assertEqual(result["profile"], "unbound-early")

    def test_nowindow_pre_geometry_8(self):
        proc, rows, _ = self.run_profile("nowindow")
        self.assertEqual(len(rows), 8)
        self.assertFalse(any(r["kind"] == "geometry" for r in rows))
        self.assertEqual(rows[-1]["rc"], -82)
        result = self.parse(proc)
        self.assertFalse(result["success"])
        self.assertEqual(result["profile"], "pre-geometry")

    def test_hwfail_null_and_cfg_skipped_9(self):
        proc, rows, _ = self.run_profile("hwfail")
        self.assertEqual(len(rows), 9)
        geometry = next(r for r in rows if r["kind"] == "geometry")
        self.assertIsNone(geometry["hw_config"])
        self.assertEqual(geometry["hw_read_status"], 2)
        self.assertEqual(geometry["cfg_attempted"], 0)
        self.assertNotEqual(geometry["cfg_rc"], 0)
        self.assertEqual(rows[-1]["seq"], 9)
        self.assertEqual(rows[-1]["read_errors"], 1)
        result = self.parse(proc)
        self.assertFalse(result["success"])
        self.assertEqual(result["profile"], "hw-config")

    def test_cmdstatusfail_partial_masks_and_counts(self):
        proc, rows, _ = self.run_profile("cmdstatusfail")
        summary = rows[-1]
        self.assertEqual(summary["kind"], "summary")
        self.assertEqual(summary["rc"], -82)
        self.assertEqual(summary["read_errors"], 1)
        failed = [r for r in rows if r["kind"] == "cmd" and
                  r["cmd_status_read"] != 0]
        self.assertEqual(len(failed), 1)
        self.assertEqual((failed[0]["tcs"], failed[0]["slot"]), (0, 0))
        self.assertIsNone(failed[0]["cmd_status"])
        tcs0 = next(r for r in rows if r["kind"] == "tcs" and r["tcs"] == 0)
        self.assertEqual(tcs0["masks_valid"], 0)
        self.assertEqual(tcs0["complete_mask"], 0)
        self.assertEqual(tcs0["cmd_status_ok_mask"], 0)
        self.assertEqual(summary["tcs_records"],
                         sum(r["kind"] == "tcs" for r in rows[:-1]))
        self.assertEqual(summary["cmd_records"],
                         sum(r["kind"] == "cmd" for r in rows[:-1]))
        result = self.parse(proc)
        self.assertFalse(result["success"])
        self.assertEqual(result["profile"], "collection")

    def test_sequence_tampering_and_summary_append_rejected(self):
        proc, rows, lines = self.run_profile("success")
        original = proc.stdout
        duplicate = json.loads(json.dumps(rows[40]))
        duplicate["seq"] = rows[39]["seq"]
        tampered = original.splitlines()
        marker = "yudi-icc-census "
        tampered[lines[40] - 1] = tampered[lines[40] - 1].split(marker)[0] + \
            marker + json.dumps(duplicate)
        with self.assertRaises(census_log.ParseError):
            census_log.parse_log("\n".join(tampered) + "\n")

        backward = json.loads(json.dumps(rows[60]))
        backward["seq"] = rows[59]["seq"] - 1
        tampered = original.splitlines()
        tampered[lines[60] - 1] = tampered[lines[60] - 1].split(marker)[0] + \
            marker + json.dumps(backward)
        with self.assertRaises(census_log.ParseError):
            census_log.parse_log("\n".join(tampered) + "\n")
        with self.assertRaises(census_log.ParseError):
            census_log.parse_log(original + original.splitlines()[-1] + "\n")

        wrap, wrap_rows, _ = self.run_profile("wrap")
        self.assertIn("HARNESS_RC=-80", wrap.stderr)
        self.assertLess(len(wrap_rows), 8)
        self.assertTrue(all(0 < r["seq"] <= 0xFFFFFFFF for r in wrap_rows))
        self.assertNotEqual(wrap_rows[-1]["kind"], "summary")
        with self.assertRaises(census_log.ParseError):
            self.parse(wrap)

    def test_internal_line_and_bad_rc_types_are_parse_errors(self):
        proc, rows, _ = self.run_profile("success")
        rec = dict(rows[0])
        rec["_line"] = 1
        with self.assertRaises(census_log.ParseError):
            census_log.parse_log("yudi-icc-census " + json.dumps(rec) + "\n")
        rec = dict(rows[-1])
        rec["rc"] = "0"
        with self.assertRaises(census_log.ParseError):
            census_log.parse_log("yudi-icc-census " + json.dumps(rec) + "\n")


if __name__ == "__main__":
    unittest.main(verbosity=2)
