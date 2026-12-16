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
import os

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
               HERE / "YudiKeyboardProbe.cpp", HERE / "GeniI2c.c",
               HERE / "yudi_rsc_runtime.c",
               HERE / "yudi-gpu/yudi_icc_lease.c"]
    cmd = [clang, "-std=c++17", "-Wall", "-Wextra", "-Werror",
           "-Wno-deprecated-declarations", "-Wno-unused-parameter",
           "-Wno-c99-designator", "-Wno-reorder-init-list",
           "-DYUDI_KEYBOARD_WRITER_HOST=1",
           "-I", str(HERE), "-I", str(HERE / "yudi-gpu"),
           "-I", str(HERE / "test-iokit/include"),
           "-I", str(HERE / "yudi-gpu/test-iokit/include"),
           "-x", "c++", *map(str, sources), "-pthread", "-o", str(output)]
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

    def run_host(self, mode: str, trace: bool = True, interleave: bool = False,
                 rsc_lock: bool | None = None, all_busy: bool = False,
                 fault: str | None = None, expect_rc: int = 0):
        env = os.environ.copy()
        if interleave:
            env["YUDI_KB_HOST_INTERLEAVE"] = "1"
        if rsc_lock is not None:
            env["YUDI_KB_HOST_LOCK"] = "1" if rsc_lock else "0"
        if all_busy:
            env["YUDI_KB_HOST_ALL_BUSY"] = "1"
        if fault is not None:
            env["YUDI_KB_HOST_FAULT"] = fault
        proc = subprocess.run([str(self.binary), mode, "1" if trace else "0"],
                              text=True, capture_output=True, timeout=30, env=env)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn(f"HARNESS_RC={expect_rc}", proc.stderr)
        payload = json.loads(proc.stderr.split("HARNESS_JSON=", 1)[1])
        payload["stdout"] = proc.stdout
        return proc, payload

    def mutated(self, text, target_seq, **changes):
        lines = text.splitlines()
        target = None
        for index, line in enumerate(lines):
            if writer_parser.MARKER not in line:
                continue
            rec = json.loads(line.split(writer_parser.MARKER, 1)[1])
            if rec.get("seq") == target_seq:
                target = index
                break
        self.assertIsNotNone(target, f"seq {target_seq} missing")
        rec = json.loads(lines[target].split(writer_parser.MARKER, 1)[1])
        rec.update(changes)
        prefix = lines[target].split(writer_parser.MARKER, 1)[0]
        lines[target] = prefix + writer_parser.MARKER + json.dumps(rec)
        return "\n".join(lines) + "\n"

    def rewrite_rows(self, text, transform):
        """Transform parsed writer rows and emit contiguous valid seq numbers."""
        rows = [json.loads(line.split(writer_parser.MARKER, 1)[1])
                for line in text.splitlines()
                if writer_parser.MARKER in line]
        rows = transform(rows)
        output = []
        for seq, rec in enumerate(rows, 1):
            rec["seq"] = seq
            output.append(writer_parser.MARKER + json.dumps(rec))
        return "\n".join(output) + "\n"

    def test_success_exact_85_single_iolog_and_success_flag(self):
        _, result = self.run_host("success", True)
        parsed = writer_parser.parse_log(result["stdout"])
        self.assertTrue(parsed["success"])
        self.assertEqual(parsed["records"], 85)
        self.assertEqual(parsed["sequence"], 85)
        self.assertEqual(parsed["successes"], 6)
        self.assertEqual(result["writer_calls"], 85)
        self.assertEqual(result["writer_bad_calls"], 0)
        writer_lines = [line for line in result["stdout"].splitlines()
                        if writer_parser.MARKER in line]
        self.assertEqual(len(writer_lines), 85)
        for line in writer_lines:
            json.loads(line.split(writer_parser.MARKER, 1)[1])

    def test_writer_emit_has_exactly_one_iolog_after_bounded_formatting(self):
        source = (HERE / "YudiKeyboardProbe.cpp").read_text()
        start = source.index("bool writerEmit(")
        end = source.index("\nint writerSessionParse", start)
        body = source[start:end]
        self.assertEqual(body.count("IOLog("), 1)
        self.assertIn("snprintf", body)
        self.assertIn("vsnprintf", body)
        self.assertIn("sizeof line", body)
        self.assertIn("line[length - 2] != '}'", body)
        self.assertIn("gWriterTrace = false", body)

    def test_interleaved_analytics_cannot_split_one_json_call(self):
        _, result = self.run_host("success", True, interleave=True)
        self.assertEqual(result["writer_calls"], 85)
        self.assertEqual(result["writer_bad_calls"], 0)
        parsed = writer_parser.parse_log(result["stdout"])
        self.assertTrue(parsed["success"])
        self.assertEqual(result["stdout"].count("CoreAnalyticsHub"), 85)

    def test_field_binding_tampering_is_rejected(self):
        _, result = self.run_host("success", True)
        text = result["stdout"]
        cases = [
            (3, "offset", 0x9999),       # op0 wait
            (4, "value", 0xdeadbeef),   # op0 msgid
            (6, "write_kind", 0),       # op0 addr
            (2, "offset", 0x9999),      # op record
            (2, "address", 0x41500),
            (2, "data", 2700),
            (13, "first_status", 0xdeadbeef),
            (13, "final_status", 0xdeadbeef),
            (13, "polls", 4999),
            (13, "issued_seen", 0),
            (15, "polls", 4999),
            (15, "final_status", 0xdeadbeef),
            (14, "control_restored", 0),
        ]
        for seq, key, value in cases:
            bad = self.mutated(text, seq, **{key: value})
            with self.assertRaises(writer_parser.ParseError,
                                   msg=f"seq{seq}.{key}"):
                writer_parser.parse_log(bad)

    def test_missing_and_extra_records_are_rejected_even_without_seq_gap(self):
        _, result = self.run_host("success", True)
        text = result["stdout"]

        def drop_kind(kind):
            def transform(rows):
                return [r for r in rows if not (r.get("op") == 0 and r["kind"] == kind)]
            return transform

        for kind in ("poll", "cleanup", "summary"):
            bad = self.rewrite_rows(text, drop_kind(kind))
            with self.assertRaises(writer_parser.ParseError, msg=kind):
                writer_parser.parse_log(bad, expect_six=False,
                                         allow_partial=True, allow_failure=True)

        def extra_phase(rows):
            index = next(i for i, r in enumerate(rows)
                         if r.get("op") == 0 and r["kind"] == "poll")
            extra = dict(rows[index - 1])
            rows.insert(index, extra)
            return rows

        bad = self.rewrite_rows(text, extra_phase)
        with self.assertRaises(writer_parser.ParseError):
            writer_parser.parse_log(bad)

        def append_after_summary(rows):
            extra = dict(next(r for r in rows if r["kind"] == "summary"))
            extra["kind"] = "phase"
            extra["phase"] = "control_restore"
            rows.append(extra)
            return rows

        bad = self.rewrite_rows(text, append_after_summary)
        with self.assertRaises(writer_parser.ParseError):
            writer_parser.parse_log(bad)

    def test_complete_prefix_missing_last_op_is_explicit_failure_profile(self):
        _, result = self.run_host("success", True)
        text = self.rewrite_rows(
            result["stdout"],
            lambda rows: [r for r in rows if r.get("op") != 5])
        parsed = writer_parser.parse_log(text, expect_six=False,
                                         allow_partial=True)
        self.assertTrue(parsed["ok"])
        self.assertFalse(parsed["success"])
        self.assertEqual(parsed["operations"], 5)
        self.assertEqual(parsed["missing_ops"], [5])
        self.assertEqual(parsed["failed_ops"], [5])
        self.assertEqual(parsed["incomplete_ops"], [])

    def test_real_coreanalytics_corruption_positions_are_rejected(self):
        _, result = self.run_host("success", True)
        text = result["stdout"]
        for seq in (17, 31, 32, 36, 54, 60):
            lines = text.splitlines()
            for index, line in enumerate(lines):
                if f'"seq":{seq}' not in line.replace(" ", ""):
                    continue
                marker = writer_parser.MARKER
                prefix, payload = line.split(marker, 1)
                rec = json.loads(payload)
                # Reproduce the observed truncation immediately after
                # session_parse_rc, then place the remaining JSON on an
                # unprefixed continuation line separated by other output.
                common = (f'{{"kind":"{rec["kind"]}","schema":1,'
                          f'"domain":"{rec["domain"]}","session":"{rec["session"]}",'
                          f'"seq":{seq},"session_parse_rc":')
                rest = json.dumps({k: v for k, v in rec.items()
                                   if k not in ("kind", "schema", "domain",
                                                "session", "seq",
                                                "session_parse_rc")},
                                  separators=(",", ":"))[1:]
                lines[index] = (prefix + marker + common +
                                '0void CoreAnalyticsHub::messageClients of 1 '
                                'available events')
                lines.insert(index + 1, "unrelated concurrent log line")
                lines.insert(index + 2, "[  67480.0]: " + rest)
                break
            else:
                self.fail(f"seq {seq} not found")
            with self.assertRaises(writer_parser.ParseError, msg=f"corrupt seq{seq}"):
                writer_parser.parse_log("\n".join(lines))

        real = ROOT / "logs/yudi-log-DE17044B/kmsg-stream.txt"
        if real.is_file():
            with self.assertRaises(writer_parser.ParseError):
                writer_parser.parse_log(real.read_text(errors="replace"))

    def test_seq_exhaustion_stops_only_software_trace(self):
        off, baseline = self.run_host("success", False)
        _, wrapped = self.run_host("wrap", True)
        self.assertEqual(wrapped["mmio"], baseline["mmio"])
        self.assertEqual(wrapped["delays"], [])
        self.assertLess(wrapped["writer_calls"], 85)
        self.assertEqual(wrapped["writer_bad_calls"], 0)
        rows = writer_parser.records(wrapped["stdout"])
        self.assertTrue(rows)
        self.assertTrue(all(0 < r["seq"] <= 0xFFFFFFFF for r, _ in rows))
        self.assertNotEqual(rows[-1][0]["kind"], "summary")
        with self.assertRaises(writer_parser.ParseError):
            writer_parser.parse_log(wrapped["stdout"], expect_six=False,
                                    allow_partial=True)

    def test_post_vote_sleep_and_gpio_log_follow_lease_release(self):
        source = (HERE / "YudiKeyboardProbe.cpp").read_text()
        start = source.index("bool powerKeyboardSupplies()")
        end = source.index("\nvoid driveOutput", start)
        body = source[start:end]
        release = body.index("keyboardLeaseRelease(cleanup)")
        sleep = body.index("IOSleep(20);")
        gpio_log = body.index("supplies-on")
        self.assertLess(release, sleep)
        self.assertLess(release, gpio_log)

    def test_rsc_lock_off_on_preserves_mmio_and_releases_once(self):
        _, off = self.run_host("success", True, rsc_lock=False)
        _, on = self.run_host("success", True, rsc_lock=True)
        self.assertEqual(on["mmio"], off["mmio"])
        self.assertEqual(on["delays"], off["delays"])
        self.assertEqual(on["legacy"], off["legacy"])
        self.assertEqual(off["rsc_lock_calls"], 0)
        self.assertEqual(on["rsc_lock_calls"], 1)
        self.assertEqual(on["rsc_unlock_calls"], 1)
        self.assertEqual(on["rsc_locked"], 0)
        self.assertEqual(on["lease_state"], 4)  # RELEASED
        self.assertEqual(on["lease_releases"], 1)
        self.assertEqual(on["lease_retained"], 0)
        self.assertEqual(on["registry_rc"], 0)
        self.assertEqual((on["keyboard_registered"], on["keyboard_same"]),
                         (1, 1))
        self.assertEqual((on["power_registered"], on["power_same"]), (1, 0))
        self.assertEqual((on["clock_registered"], on["clock_same"]), (1, 0))
        self.assertEqual(on["last_release_owner"], 1)
        self.assertEqual(on["last_release_cleanup"], 1)
        self.assertEqual(on["last_release_rc"], 0)
        self.assertIn("yudi-keyboard: rsc-registry phase=release-clean",
                      on["stdout"])

        _, timeout_off = self.run_host("timeout", True, rsc_lock=False)
        _, timeout_on = self.run_host("timeout", True, rsc_lock=True)
        self.assertEqual(timeout_on["mmio"], timeout_off["mmio"])
        self.assertEqual(timeout_on["delays"], timeout_off["delays"])
        self.assertEqual(timeout_on["rsc_lock_calls"], 1)
        self.assertEqual(timeout_on["rsc_unlock_calls"], 1)
        self.assertEqual(timeout_on["rsc_locked"], 0)
        self.assertEqual(timeout_on["lease_state"], 7)  # RETAINED
        self.assertEqual(timeout_on["lease_releases"], 0)
        self.assertEqual(timeout_on["lease_retained"], 1)
        self.assertEqual(timeout_on["last_release_owner"], 1)
        self.assertEqual(timeout_on["last_release_cleanup"], 0)
        self.assertEqual(timeout_on["last_release_rc"], 0)
        self.assertIn("yudi-keyboard: rsc-registry phase=release-retain",
                      timeout_on["stdout"])

        _, busy = self.run_host("success", True, rsc_lock=True, all_busy=True,
                                expect_rc=-1)
        self.assertEqual(busy["rsc_lock_calls"], 1)
        self.assertEqual(busy["rsc_unlock_calls"], 1)
        self.assertEqual(busy["lease_state"], 4)
        self.assertEqual(busy["lease_releases"], 1)
        self.assertEqual(busy["lease_retained"], 0)
        self.assertFalse(any(op["kind"] == "W" and op["offset"] >= 0xd00
                             for op in busy["mmio"]))

    def test_keyboard_observer_cannot_downgrade_power_or_clock(self):
        source = (HERE / "YudiKeyboardProbe.cpp").read_text()
        start = source.index("bool keyboardRuntimeInit()")
        end = source.index("\nbool keyboardLeaseAcquire()", start)
        body = source[start:end]
        self.assertIn("YUDI_RSC_WRITER_GPU_POWER", body)
        self.assertIn("YUDI_RSC_WRITER_GPU_CLOCK", body)
        self.assertNotIn("power.uses_same_lock_entry || clock.uses_same_lock_entry", body)
        self.assertIn("yudi_rsc_runtime_writer_info", body)

    def test_bind_and_release_owner_failures_are_not_ignored(self):
        _, bind = self.run_host("success", True, rsc_lock=True, fault="bind",
                                expect_rc=-1)
        self.assertFalse(any(op["kind"] == "W" and op["offset"] >= 0xd00
                             for op in bind["mmio"]))
        self.assertEqual(bind["lease_state"], 7)  # RETAINED after failed bind
        self.assertEqual(bind["lease_releases"], 0)
        self.assertEqual(bind["lease_retained"], 1)
        self.assertEqual(bind["rsc_unlock_calls"], 1)
        self.assertIn("RSC lease bind", bind["stdout"])
        self.assertIn("rc=-143", bind["stdout"])
        self.assertIn("RSC lease release", bind["stdout"])

        _, release = self.run_host("success", True, rsc_lock=True,
                                   fault="release", expect_rc=-1)
        self.assertEqual(release["lease_state"], 3)  # HELD; no fake release
        self.assertEqual(release["lease_releases"], 0)
        self.assertEqual(release["rsc_lock_calls"], 1)
        self.assertEqual(release["rsc_unlock_calls"], 0)
        self.assertIn("RSC lease release rc=-144", release["stdout"])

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
        parsed = writer_parser.parse_log(result["stdout"], expect_six=False,
                                         allow_partial=True)
        self.assertFalse(parsed["success"])
        self.assertTrue(parsed["ok"])
        self.assertEqual(parsed["operations"], 1)
        self.assertEqual(parsed["timeouts"], 1)
        self.assertEqual(parsed["failed_ops"], [0, 1, 2, 3, 4, 5])
        parsed_failure = writer_parser.parse_log(result["stdout"],
                                                  expect_six=False,
                                                  allow_failure=True)
        self.assertFalse(parsed_failure["success"])
        self.assertEqual(parsed_failure["timeouts"], 1)
        with self.assertRaises(writer_parser.ParseError):
            writer_parser.parse_log(result["stdout"], expect_six=False)
        rows = writer_parser.records(result["stdout"])
        summary = next(r for r, _ in rows if r["kind"] == "summary")
        self.assertNotEqual(summary["rc"], 0)
        self.assertEqual(summary["cleanup_performed"], 0)
        self.assertEqual(summary["complete_seen"], 0)
        cleanup = next(r for r, _ in rows if r["kind"] == "cleanup")
        self.assertEqual(cleanup["performed"], 0)

        log_path = Path(self.temp.name) / "timeout.log"
        log_path.write_text(result["stdout"])
        base = [sys.executable, str(PARSER_PATH), str(log_path)]
        default = subprocess.run(base, text=True, capture_output=True)
        self.assertNotEqual(default.returncode, 0)
        partial = subprocess.run(base + ["--allow-partial"],
                                 text=True, capture_output=True)
        self.assertEqual(partial.returncode, 0, partial.stderr)
        cli_result = json.loads(partial.stdout)
        self.assertTrue(cli_result["ok"])
        self.assertFalse(cli_result["success"])
        self.assertEqual(cli_result["timeouts"], 1)
        failure = subprocess.run(base + ["--allow-partial", "--allow-failure"],
                                 text=True, capture_output=True)
        self.assertEqual(failure.returncode, 0, failure.stderr)
        self.assertFalse(json.loads(failure.stdout)["success"])

    def test_session_failure_is_explicit_unbound(self):
        _, result = self.run_host("badsession", True)
        rows = writer_parser.records(result["stdout"])
        self.assertTrue(rows)
        for rec, _ in rows:
            self.assertEqual(rec["session"], writer_parser.ZERO_SESSION)
            self.assertNotEqual(rec["session_parse_rc"], 0)
        self.assertEqual(rows[0][0]["kind"], "run")
        parsed = writer_parser.parse_log(result["stdout"], allow_failure=True)
        self.assertFalse(parsed["success"])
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
        for seq, bad_seq in ((2, 1), (2, 3), (3, 1)):
            with self.subTest(seq=seq, bad_seq=bad_seq):
                bad = self.mutated(result["stdout"], seq, seq=bad_seq)
                with self.assertRaises(writer_parser.ParseError):
                    writer_parser.parse_log(bad)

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
