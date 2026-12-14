#!/usr/bin/env python3
"""Offline stage40 TCS/CMD decoder tests; never accesses hardware."""
from __future__ import annotations

import copy
import hashlib
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]


def load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


decoder = load("census_decode", ROOT / "scripts/yudi_icc_census_decode.py")
parser = decoder.census_parser
SESSION = "123e4567-e89b-12d3-a456-426614174000"

# Load the fixture under its real parser module name so asserted exception
# classes are identical to the parser used by the decoder.
sys.modules["yudi_icc_census_log"] = parser
census_test = load("census_fixture", ROOT / "scripts/test-yudi-icc-census-log.py")


def rows_text(rows):
    return census_test.text(rows)


def empty_commands(rows):
    for rec in rows:
        if rec["kind"] == "cmd":
            rec.update(msgid=0, addr=0, data=0, cmd_status=0)
    return rows


def set_cmd(rows, tcs, slot, *, addr=0x50000, msgid=0x10108,
            data=(1 << 30) | (1 << 29) | (1969 << 14) | 9936,
            status=0):
    rec = next(r for r in rows if r["kind"] == "cmd" and
               r["tcs"] == tcs and r["slot"] == slot)
    rec.update(msgid=msgid, addr=addr, data=data, cmd_status=status)
    return rec


class DecoderTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.topology = decoder.load_topology(decoder.DEFAULT_TOPOLOGY)
        cls.keyboard_addresses = decoder.load_keyboard_addresses(
            decoder.DEFAULT_KEYBOARD_SOURCE)

    def decode(self, rows, **kw):
        text = rows if isinstance(rows, str) else rows_text(rows)
        return decoder.decode_log(
            text, topology=self.topology,
            keyboard_addresses=self.keyboard_addresses, **kw)

    def test_empty_slots_and_nonzero_unrecognized_words(self):
        rows = empty_commands(census_test.valid_records())
        result = self.decode(rows)
        self.assertEqual(result["acquisition"]["record_count"], 145)
        self.assertEqual(result["summary"]["nonempty_commands"], 0)
        self.assertEqual([t["nonempty_slots"] for t in result["tcs"]], [0] * 8)

        set_cmd(rows, 0, 0, addr=0xffffff, msgid=0x10108, data=0x123)
        result = self.decode(rows)
        tcs0 = result["tcs"][0]
        self.assertEqual(tcs0["nonempty_slots"], 1)
        self.assertEqual(tcs0["decoded_commands"], 0)
        self.assertEqual(tcs0["unknown_commands"], 1)
        command = tcs0["commands"][0]
        self.assertTrue(command["nonempty"])
        self.assertEqual(command["evidence_level"], "UNKNOWN")
        self.assertIn("unmapped_addr", command["reasons"])

    def test_known_bcm_payload_is_static_mapping_not_current_owner(self):
        rows = empty_commands(census_test.valid_records())
        set_cmd(rows, 0, 0)
        result = self.decode(rows)
        cmd = result["tcs"][0]["commands"][0]
        self.assertEqual(cmd["resource"]["name"], "MC0")
        self.assertEqual(cmd["resource"]["slave"], 5)
        self.assertEqual(cmd["resource"]["vcd"], 0)
        self.assertEqual(cmd["payload"]["commit"], 1)
        self.assertEqual(cmd["payload"]["valid"], 1)
        self.assertEqual(cmd["payload"]["vote_x"], 1969)
        self.assertEqual(cmd["payload"]["vote_y"], 9936)
        self.assertEqual(cmd["msgid"]["response_requested"], True)
        self.assertEqual(cmd["msgid"]["write"], True)
        self.assertEqual(cmd["resource_evidence"], "DECODED_STATIC")
        self.assertEqual(cmd["evidence_level"], "HISTORY_OR_STALE_UNKNOWN")
        self.assertFalse(cmd["current_selection_proven"])
        self.assertEqual(cmd["owner"], "UNKNOWN")
        self.assertTrue(cmd["sources"])
        self.assertEqual(cmd["sources"][0]["commit"], decoder.SOURCE_REVISION)
        self.assertEqual(result["summary"]["decoded_resources"], 1)
        self.assertEqual(result["summary"]["current_commands"], 0)

    def test_illegal_msgid_and_non_bcm_payload_remain_unknown(self):
        rows = empty_commands(census_test.valid_records())
        set_cmd(rows, 0, 0, msgid=0xdeadbeef)
        cmd = self.decode(rows)["tcs"][0]["commands"][0]
        self.assertEqual(cmd["evidence_level"], "UNKNOWN")
        self.assertIn("illegal_msgid", cmd["reasons"])

        rows = empty_commands(census_test.valid_records())
        set_cmd(rows, 0, 0, addr=0x42e00, data=0x1800)
        result = self.decode(rows)
        cmd = result["tcs"][0]["commands"][0]
        self.assertEqual(cmd["resource"]["name"], "ldoc12_voltage")
        self.assertIsNone(cmd["payload"]["bcm_vote"])
        self.assertIn("non_bcm_regulator_payload", cmd["reasons"])
        self.assertEqual(cmd["candidate_matches"][0]["id"],
                         "keyboard_ldo12_ldo13_candidate")

    def test_missing_truncated_and_duplicate_sequence_are_rejected(self):
        rows = census_test.valid_records()
        rows[20].pop("addr")
        with self.assertRaises(parser.ParseError):
            self.decode(rows)
        with self.assertRaises(parser.ParseError):
            self.decode(rows[:80])
        rows = census_test.valid_records()
        rows[40]["seq"] = rows[39]["seq"]
        with self.assertRaises(parser.ParseError):
            self.decode(rows)

    def test_commands_are_grouped_by_their_actual_tcs(self):
        rows = empty_commands(census_test.valid_records())
        set_cmd(rows, 3, 7, addr=0x50004)
        result = self.decode(rows)
        self.assertEqual([t["nonempty_slots"] for t in result["tcs"]],
                         [0, 0, 0, 1, 0, 0, 0, 0])
        cmd = result["tcs"][3]["commands"][7]
        self.assertEqual(cmd["tcs"], 3)
        self.assertEqual(cmd["slot"], 7)
        self.assertEqual(cmd["resource"]["name"], "SH0")

    def test_msgid_and_bcm_reserved_bits_are_enforced(self):
        for msgid, reason in ((0x8, "write_required"),
                              (0x10009, "invalid_msgid_length"),
                              (0x30108, "illegal_msgid")):
            rows = empty_commands(census_test.valid_records())
            set_cmd(rows, 0, 0, msgid=msgid)
            cmd = self.decode(rows)["tcs"][0]["commands"][0]
            self.assertEqual(cmd["evidence_level"], "UNKNOWN")
            self.assertIn(reason, cmd["reasons"])

        for data in ((1 << 31) | (1 << 29), (1 << 28) | (1 << 29)):
            rows = empty_commands(census_test.valid_records())
            set_cmd(rows, 0, 0, data=data)
            cmd = self.decode(rows)["tcs"][0]["commands"][0]
            self.assertFalse(cmd["payload"]["bcm_vote"])
            self.assertIn("reserved_payload_bits", cmd["reasons"])
            self.assertEqual(cmd["evidence_level"], "UNKNOWN")

        # CE0 in the real snapshot has COMMIT=1, VALID=0, X=Y=0. That zero
        # vote is legal; only bits28/31 are reserved by the BCM_TCS_CMD mask.
        rows = empty_commands(census_test.valid_records())
        set_cmd(rows, 0, 12, addr=0x5003c, data=0x40000000)
        cmd = self.decode(rows)["tcs"][0]["commands"][12]
        self.assertTrue(cmd["payload"]["bcm_vote"])
        self.assertEqual(cmd["evidence_level"], "HISTORY_OR_STALE_UNKNOWN")

    def test_explicit_same_slot_runtime_evidence_can_mark_current_only(self):
        rows = empty_commands(census_test.valid_records())
        set_cmd(rows, 0, 0)
        evidence = [{
            "session": SESSION, "tcs": 0, "slot": 0,
            "operation_id": 0, "phase": "trigger",
            "source": "writer-v1", "locator": "op0/trigger",
            "register": "CONTROL", "value": 0x01010000,
            "timestamp": 147.5,
        }]
        result = self.decode(rows, current_evidence=evidence)
        cmd = result["tcs"][0]["commands"][0]
        self.assertEqual(cmd["evidence_level"], "DECODED_CURRENT")
        self.assertTrue(cmd["current_selection_proven"])
        self.assertEqual(cmd["owner"], "UNKNOWN")
        self.assertEqual(cmd["generation"], "UNKNOWN")
        self.assertEqual(result["summary"]["current_commands"], 1)

        evidence[0]["slot"] = 1
        result = self.decode(rows, current_evidence=evidence)
        self.assertEqual(result["summary"]["current_commands"], 0)

    def test_direct_keyboard_evidence_does_not_infer_owner_or_generation(self):
        rows = empty_commands(census_test.valid_records())
        set_cmd(rows, 0, 0, addr=0x42e00, data=1800)
        evidence = [{"session": SESSION, "tcs": 0, "slot": 0,
                     "operation_id": 0, "phase": "trigger",
                     "source": "writer-v1", "locator": "op0/trigger",
                     "register": "CONTROL", "value": 0x01010000,
                     "timestamp": 147.5}]
        cmd = self.decode(rows, current_evidence=evidence)["tcs"][0]["commands"][0]
        self.assertEqual(cmd["evidence_level"], "DECODED_CURRENT")
        self.assertEqual(cmd["owner"], "UNKNOWN")
        self.assertEqual(cmd["generation"], "UNKNOWN")

    def test_tcs_slot_match_without_phase_provenance_never_promotes(self):
        rows = empty_commands(census_test.valid_records())
        set_cmd(rows, 0, 0)
        for evidence in (
                {"session": SESSION, "tcs": 0, "slot": 0},
                {"session": SESSION, "tcs": 0, "slot": 0,
                 "source": "static-addr-match", "locator": "topology"},
                {"session": SESSION, "tcs": 0, "slot": 0,
                 "phase": "trigger", "source": "writer-v1"},
                {"session": SESSION, "tcs": 0, "slot": 0,
                 "phase": "bogus", "source": "writer-v1",
                 "locator": "x", "register": "CONTROL", "value": 0,
                 "timestamp": 1}):
            cmd = self.decode(rows, current_evidence=[evidence])["tcs"][0]["commands"][0]
            self.assertFalse(cmd["current_selection_proven"], evidence)
            self.assertEqual(cmd["evidence_level"], "HISTORY_OR_STALE_UNKNOWN")

    def test_later_keyboard_log_lines_are_not_snapshot_currentness(self):
        rows = empty_commands(census_test.valid_records())
        text = rows_text(rows)
        text += ("[  300.0]: yudi-keyboard: rpmh tcs=0 addr=42e00 data=1800 "
                 "status=00010101 ok\n")
        result = self.decode(text)
        keyboard = result["keyboard_candidates"]
        self.assertEqual(keyboard["command_count"], 0)
        self.assertEqual(len(keyboard["post_snapshot_same_log_writes"]), 1)
        self.assertTrue(keyboard["post_snapshot_same_log_writes"][0]
                        ["after_last_census_timestamp"])
        write = keyboard["post_snapshot_same_log_writes"][0]
        self.assertEqual(write["data"], 1800)
        self.assertEqual(write["source_format"], "decimal_u32")
        self.assertEqual(write["resource"], "ldoc12_voltage")
        self.assertEqual(result["summary"]["current_commands"], 0)

        text = rows_text(empty_commands(census_test.valid_records()))
        for address, data, resource, mv in (
                (0x42e00, 1800, "ldoc12_voltage", 1800),
                (0x42e08, 4, "ldoc12_mode", None),
                (0x42e04, 1, "ldoc12_enable", None),
                (0x41500, 2700, "ldoc13_voltage", 2700),
                (0x41508, 4, "ldoc13_mode", None),
                (0x41504, 1, "ldoc13_enable", None)):
            text += (f"[  300.0]: yudi-keyboard: rpmh tcs=0 addr={address:x} "
                     f"data={data} status=00010101 ok\n")
        writes = self.decode(text)["keyboard_candidates"]["post_snapshot_same_log_writes"]
        self.assertEqual([w["resource"] for w in writes],
                         ["ldoc12_voltage", "ldoc12_mode", "ldoc12_enable",
                          "ldoc13_voltage", "ldoc13_mode", "ldoc13_enable"])
        self.assertEqual([w["data"] for w in writes], [1800, 4, 1, 2700, 4, 1])
        self.assertEqual([w.get("voltage_mv") for w in writes],
                         [1800, None, None, 2700, None, None])
        self.assertTrue(all(w["source_format"] == "decimal_u32" for w in writes))

    def test_identical_early_view_is_one_acquisition_not_two(self):
        rows = census_test.valid_records()
        stream = rows_text(rows)
        early = rows_text(copy.deepcopy(rows))
        result = self.decode(rows, early_text=early)
        self.assertEqual(result["acquisition"]["view_count"], 2)
        self.assertEqual(result["acquisition"]["record_count"], 145)
        self.assertEqual(result["acquisition"]["normalized_views_equal"], True)
        self.assertEqual(result["summary"]["nonempty_commands"], 0)

        conflicting = copy.deepcopy(rows)
        conflicting[10]["data"] = 1
        with self.assertRaisesRegex(ValueError, "views differ"):
            self.decode(rows, early_text=rows_text(conflicting))

    def test_report_preserves_unknown_lock_generation_floor_and_allowed(self):
        rows = empty_commands(census_test.valid_records())
        set_cmd(rows, 0, 0)
        result = self.decode(rows)
        report = decoder.render_markdown(result)
        for text in ("一次采集", "145", "HISTORY_OR_STALE_UNKNOWN",
                     "owner", "RSC generation", "freshness", "unified lock",
                     "cross-voter", "cleanup", "completion", "floor",
                     "commit_eligible=0", "send_allowed=0",
                     "real_ddr_commit=0", "absolute_commit_allowed=0"):
            self.assertIn(text, report)
        self.assertFalse(result["eligibility"]["commit_eligible"])
        self.assertEqual(result["eligibility"]["allowed"],
                         {"send": 0, "real_ddr_commit": 0, "absolute_commit": 0})

    def test_synthetic_decode_does_not_require_ignored_log_directory(self):
        rows = empty_commands(census_test.valid_records())
        set_cmd(rows, 0, 0)
        old = decoder.DEFAULT_DIRECTORY
        try:
            decoder.DEFAULT_DIRECTORY = None
            result = self.decode(rows, directory={})
        finally:
            decoder.DEFAULT_DIRECTORY = old
        self.assertEqual(result["tcs"][0]["commands"][0]["resource"]["name"],
                         "MC0")
        self.assertIn("not_supplied", result["sources"]["directory"]["status"])

    @unittest.skipUnless((ROOT / "logs/yudi-log-B49C2E5D/kmsg-stream.txt").is_file(),
                         "real R11 log is a local ignored evidence file")
    def test_real_b49c_snapshot_offline(self):
        path = ROOT / "logs/yudi-log-B49C2E5D/kmsg-stream.txt"
        text = path.read_text(errors="replace")
        result = self.decode(text)
        self.assertEqual(hashlib.sha256(path.read_bytes()).hexdigest(),
                         "f06166f7254478882c27377c023e7a2eb5375eb6562ce60d2b823a4f530fc46e")
        self.assertEqual(result["acquisition"]["session"].upper(),
                         "B49C2E5D-09DE-418C-833A-5CB5ED0D95AA")
        self.assertEqual([t["nonempty_slots"] for t in result["tcs"]],
                         [16, 0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(result["summary"]["decoded_resources"], 16)
        self.assertEqual(result["summary"]["unknown_resources"], 0)
        self.assertEqual(result["summary"]["current_commands"], 0)
        names = [c["resource"]["name"] for c in result["tcs"][0]["commands"]
                 if c["nonempty"]]
        self.assertEqual(names, ["MC0", "SH1", "SH0", "SN2", "SN0", "CN0",
                                 "ACV", "SN1", "SN0", "MM1", "MM0", "CN0",
                                 "CE0", "QUP2", "QUP1", "QUP0"])
        self.assertEqual(result["keyboard_candidates"]["command_count"], 0)
        self.assertEqual(result["display_candidates"]["command_count"], 6)


if __name__ == "__main__":
    unittest.main(verbosity=2)
