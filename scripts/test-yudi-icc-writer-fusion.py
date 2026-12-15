#!/usr/bin/env python3
"""Offline writer/census fusion tests; no device or MMIO access."""
from __future__ import annotations

import copy
import importlib.util
import json
from pathlib import Path
import sys
import unittest

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
SCRIPTS = ROOT / "scripts"
SESSION = "4a3b5837-ebe0-48b7-954b-804874e25a01"
OTHER_SESSION = "123e4567-e89b-12d3-a456-426614174000"


def load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


decoder = load("census_decode_for_fusion", SCRIPTS / "yudi_icc_census_decode.py")
writer_parser = decoder.writer_parser
sys.modules["yudi_icc_census_log"] = decoder.census_parser
census_fixture = load("census_fixture_for_fusion",
                      SCRIPTS / "test-yudi-icc-census-log.py")


def census_rows_with_command(addr=0x42E00, data=1800):
    rows = census_fixture.valid_records()
    for rec in rows:
        if rec["kind"] == "cmd":
            rec.update(msgid=0, addr=0, data=0, cmd_status=0)
    rec = next(r for r in rows if r["kind"] == "cmd" and
               r["tcs"] == 0 and r["slot"] == 0)
    rec.update(msgid=0x10108, addr=addr, data=data, cmd_status=0x10101)
    tcs0 = next(r for r in rows if r["kind"] == "tcs" and r["tcs"] == 0)
    tcs0.update(complete_mask=1, cmd_status_ok_mask=1, masks_valid=1)
    return rows


def census_text_with_timestamps(rows):
    lines = []
    for rec in rows:
        rec["session"] = SESSION
        timestamp = 200.0 + rec["seq"] * 0.001
        lines.append(f"[{timestamp:.6f}]: yudi-icc-census " +
                     json.dumps(rec, separators=(",", ":")))
    return "\n".join(lines) + "\n"


def make_writer(session=SESSION, start=147.0):
    records = [{"kind": "run", "enabled": 1,
                "writer": "keyboard-ldo12-ldo13", "operation_count": 6}]
    for op, (_, address, _, register_kind, data) in enumerate(
            writer_parser.EXPECTED_OPS):
        ldo = "ldoc12" if op < 3 else "ldoc13"
        records.append({"kind": "op", "op": op, "tcs": 0,
                        "offset": 0xD34, "ldo": ldo,
                        "register_kind": register_kind, "address": address,
                        "data": data, "msgid": 0x10108})
        for name, offset, value in writer_parser.expected_phases(
                {"tcs": 0, "address": address, "data": data}):
            records.append({"kind": "phase", "op": op, "phase": name,
                            "offset": offset, "value": value,
                            "write_kind": 1})
        status = 0x10101
        records.append({"kind": "poll", "op": op, "first_status": status,
                        "final_status": status, "polls": 1,
                        "complete_seen": 1, "issued_seen": 1})
        records.append({"kind": "cleanup", "op": op, "performed": 1,
                        "disabled": 1, "wait_cleared": 1,
                        "irq_cleared": 1, "control_restored": 1})
        records.append({"kind": "summary", "op": op, "rc": 0,
                        "complete_seen": 1, "polls": 1,
                        "final_status": status, "cleanup_performed": 1,
                        "owner": 0, "rsc_generation": 0, "freshness": 0,
                        "unified_lock": 0, "cross_voter_order": 0})
    lines = []
    for seq, rec in enumerate(records, 1):
        rec.update(schema=1, domain="yudi-icc-writer-v1", session=session,
                   seq=seq, session_parse_rc=0)
        lines.append(f"[{start + seq * 0.001:.6f}]: yudi-icc-writer " +
                     json.dumps(rec, separators=(",", ":")))
    return "\n".join(lines) + "\n"


class FusionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fusion = load("writer_census_fusion",
                          SCRIPTS / "yudi_icc_writer_fusion.py")
        cls.topology = decoder.load_topology(decoder.DEFAULT_TOPOLOGY)
        cls.keyboard_addresses = decoder.load_keyboard_addresses(
            decoder.DEFAULT_KEYBOARD_SOURCE)

    def decode_census(self, text):
        return decoder.decode_log(
            text, topology=self.topology,
            keyboard_addresses=self.keyboard_addresses)

    def fuse(self, census_text, writer_text, decoded=None, selection=None,
             input_hashes=None):
        decoded = decoded if decoded is not None else self.decode_census(census_text)
        return self.fusion.fuse(
            census_text=census_text, writer_text=writer_text,
            decoded=decoded, selection_evidence=selection,
            input_hashes=input_hashes)

    @staticmethod
    def command(result, tcs=0, slot=0):
        return next(c for c in result["census"]["commands"]
                    if c["tcs"] == tcs and c["slot"] == slot)

    def valid_selection(self):
        return {
            "seq": 900, "session": SESSION, "tcs": 0, "slot": 0,
            "operation_id": 0, "phase": "selection",
            "source": "direct-phase-register", "locator": "op0/selection",
            "register": "WAIT", "offset": 0xD10, "value": 1,
            "timestamp": 200.009, "address": 0x42E00,
            "data": 1800, "msgid": 0x10108,
        }

    def test_six_ops_are_keyboard_observed_but_census_requires_selection(self):
        census_text = census_text_with_timestamps(census_rows_with_command())
        writer_text = make_writer()
        result = self.fuse(census_text, writer_text)

        keyboard = result["keyboard"]
        self.assertEqual(keyboard["session"], SESSION)
        self.assertEqual(keyboard["writer_seq"],
                         {"run": 1, "first": 1, "last": 85, "count": 85})
        self.assertEqual(len(keyboard["operations"]), 6)
        self.assertTrue(all(op["local_operation_success"] for op in keyboard["operations"]))
        expected = {"ADDR", "DATA", "ENABLE", "WAIT", "TRIGGER", "POLL", "CLEANUP"}
        for op in keyboard["operations"]:
            self.assertTrue(expected.issubset(op["phase_status"]))
            self.assertEqual(op["phase_status"]["ADDR"], "OBSERVED")
            self.assertEqual(op["phase_status"]["POLL"], "OBSERVED")
            self.assertEqual(op["phase_status"]["CLEANUP"], "OBSERVED")
            self.assertEqual(op["selection"], "UNKNOWN")
            self.assertEqual(op["owner"], "UNKNOWN")
            self.assertEqual(op["rsc_generation"], "UNKNOWN")
            self.assertEqual(op["cleanup"]["performed"], 1)
            self.assertEqual(op["summary"]["rc"], 0)

        census = result["census"]
        self.assertEqual(census["record_count"], 145)
        self.assertEqual(census["tcs_count"], 8)
        self.assertEqual(census["cmd_count"], 128)
        self.assertEqual(census["current_commands"], 0)
        self.assertEqual(census["selection_status"], "NOT_PROVIDED")
        self.assertFalse(self.command(result)["current_selection_proven"])
        self.assertEqual(self.command(result)["cleanup"], "UNKNOWN")
        self.assertEqual(self.command(result)["writer_id"], "UNKNOWN")
        self.assertEqual(result["safety"]["all_system_writers_complete"], False)
        self.assertEqual(result["safety"]["unknown_writers"], "UNKNOWN")
        self.assertEqual(result["safety"]["commit_eligible"], False)
        self.assertEqual(result["safety"]["allowed"],
                         {"send": 0, "real_ddr_commit": 0, "absolute_commit": 0})

    def test_explicit_selection_can_bind_only_when_every_field_matches(self):
        census_text = census_text_with_timestamps(census_rows_with_command())
        writer_text = make_writer()
        selection = self.valid_selection()
        result = self.fuse(census_text, writer_text, selection=[selection])
        self.assertEqual(result["census"]["current_commands"], 1)
        self.assertEqual(result["census"]["selection_status"], "EVALUATED")
        self.assertTrue(self.command(result)["current_selection_proven"])
        self.assertEqual(self.command(result)["owner"], "UNKNOWN")
        self.assertEqual(self.command(result)["rsc_generation"], "UNKNOWN")

    def test_selection_uuid_is_validated_then_case_normalized(self):
        census_text = census_text_with_timestamps(census_rows_with_command())
        writer_text = make_writer()
        upper = dict(self.valid_selection(), session=SESSION.upper())
        result = self.fuse(census_text, writer_text, selection=[upper])
        self.assertEqual(result["census"]["current_commands"], 1)
        self.assertEqual(result["census"]["selection_accepted"][0]["session"],
                         SESSION)

        for bad_session in ("not-a-uuid", "00000000-0000-0000-0000-000000000000",
                            OTHER_SESSION):
            with self.subTest(session=bad_session):
                evidence = dict(self.valid_selection(), session=bad_session)
                result = self.fuse(census_text, writer_text, selection=[evidence])
                self.assertEqual(result["census"]["current_commands"], 0)
                self.assertIn("session", result["census"]["selection_rejected"][0]
                               ["reason"])

    def test_input_hashes_cannot_override_computed_values(self):
        census_text = census_text_with_timestamps(census_rows_with_command())
        writer_text = make_writer()
        census_hash = self.fusion.sha256_text(census_text)
        writer_hash = self.fusion.sha256_text(writer_text)
        matching = self.fuse(
            census_text, writer_text,
            input_hashes={"census_sha256": census_hash,
                          "writer_sha256": writer_hash,
                          "caller_note": "offline-test"})
        self.assertEqual(matching["inputs"]["census_sha256"], census_hash)
        self.assertEqual(matching["inputs"]["caller_note"], "offline-test")
        for key, bad in (("census_sha256", "0" * 64),
                         ("writer_sha256", "f" * 64),
                         ("census_records", 144),
                         ("writer_records", 84)):
            with self.subTest(key=key):
                with self.assertRaisesRegex(ValueError, "input hash"):
                    self.fuse(census_text, writer_text,
                              input_hashes={key: bad})

    def test_bad_session_slot_address_time_op_register_and_value_never_promote(self):
        census_text = census_text_with_timestamps(census_rows_with_command())
        writer_text = make_writer()
        mutations = (
            {"session": OTHER_SESSION},
            {"tcs": 1},
            {"slot": 1},
            {"address": 0x41500},
            {"data": 2700},
            {"msgid": 0xdeadbeef},
            {"timestamp": 200.020},
            {"operation_id": 999},
            {"operation_id": "bogus"},
            {"register": "BOGUS"},
            {"value": 0},
            {"offset": 0x9999},
            {"locator": "op5/selection"},
        )
        for mutation in mutations:
            with self.subTest(mutation=mutation):
                evidence = dict(self.valid_selection(), **mutation)
                result = self.fuse(census_text, writer_text, selection=[evidence])
                self.assertEqual(result["census"]["current_commands"], 0)
                self.assertFalse(self.command(result)["current_selection_proven"])
                self.assertNotEqual(self.command(result)["evidence_level"],
                                    "DECODED_CURRENT")
                self.assertTrue(result["census"]["selection_rejected"])

    def test_writer_op0_provenance_cannot_borrow_another_tcs_or_slot(self):
        for tcs, slot in ((1, 0), (0, 1)):
            with self.subTest(tcs=tcs, slot=slot):
                rows = census_rows_with_command()
                source = next(r for r in rows if r["kind"] == "cmd" and
                              r["tcs"] == 0 and r["slot"] == 0)
                target = next(r for r in rows if r["kind"] == "cmd" and
                              r["tcs"] == tcs and r["slot"] == slot)
                target.update(msgid=source["msgid"], addr=source["addr"],
                              data=source["data"], cmd_status=source["cmd_status"])
                trec = next(r for r in rows if r["kind"] == "tcs" and
                            r["tcs"] == tcs)
                if tcs == 0:
                    trec["complete_mask"] = 3
                    trec["cmd_status_ok_mask"] = 3
                else:
                    trec["complete_mask"] = 1
                    trec["cmd_status_ok_mask"] = 1
                census_text = census_text_with_timestamps(rows)
                writer_text = make_writer()
                timestamp = 200.0 + target["seq"] * 0.001
                # Claim this is the actual op0 writer selection, whose real
                # tcs/slot is 0/0; do not present it as independent evidence.
                evidence = dict(self.valid_selection(), tcs=tcs, slot=slot,
                                source="writer-v1", seq=3,
                                timestamp=timestamp)
                result = self.fuse(census_text, writer_text,
                                   selection=[evidence])
                self.assertEqual(result["census"]["current_commands"], 0)
                self.assertFalse(self.command(result, tcs, slot)
                                 ["current_selection_proven"])

    def test_duplicate_selection_seq_and_duplicate_writer_seq_fail_closed(self):
        census_text = census_text_with_timestamps(census_rows_with_command())
        writer_text = make_writer()
        selection = self.valid_selection()
        result = self.fuse(census_text, writer_text,
                           selection=[selection, dict(selection)])
        self.assertEqual(result["census"]["current_commands"], 0)
        self.assertTrue(any("duplicate" in item["reason"] for item in
                            result["census"]["selection_rejected"]))

        lines = writer_text.splitlines()
        marker = writer_parser.MARKER
        records = []
        for line in lines:
            prefix, payload = line.split(marker, 1)
            records.append([prefix, json.loads(payload)])
        records[1][1]["seq"] = records[0][1]["seq"]
        bad_writer = "\n".join(prefix + marker + json.dumps(rec)
                               for prefix, rec in records) + "\n"
        with self.assertRaises(self.fusion.writer_parser.ParseError):
            self.fuse(census_text, bad_writer)

    def test_missing_cleanup_and_generation_do_not_create_census_facts(self):
        census_text = census_text_with_timestamps(census_rows_with_command())
        writer_text = make_writer()
        selection = self.valid_selection()
        self.assertNotIn("cleanup", selection)
        result = self.fuse(census_text, writer_text, selection=[selection])
        command = self.command(result)
        self.assertTrue(command["current_selection_proven"])
        self.assertEqual(command["cleanup"], "UNKNOWN")
        self.assertEqual(command["generation"], "UNKNOWN")
        self.assertEqual(command["rsc_generation"], "UNKNOWN")
        self.assertEqual(command["owner"], "UNKNOWN")
        self.assertEqual(result["keyboard"]["selection"], "UNKNOWN")
        self.assertEqual(result["keyboard"]["all_writers_current"], "UNKNOWN")

    def test_repeated_fusion_is_byte_stable_in_machine_model(self):
        census_text = census_text_with_timestamps(census_rows_with_command())
        writer_text = make_writer()
        first = self.fuse(census_text, writer_text)
        second = self.fuse(census_text, writer_text)
        self.assertEqual(json.dumps(first, sort_keys=True),
                         json.dumps(second, sort_keys=True))
        self.assertEqual(first["inputs"], second["inputs"])

    def test_external_decoded_json_cannot_inflate_current_or_accepted(self):
        census_text = census_text_with_timestamps(census_rows_with_command())
        writer_text = make_writer()
        decoded = self.decode_census(census_text)
        forged = copy.deepcopy(decoded)
        forged["summary"]["nonempty_commands"] += 1
        with self.assertRaises(ValueError):
            self.fuse(census_text, writer_text, decoded=forged)

        forged = copy.deepcopy(decoded)
        forged["tcs"][0]["commands"][0]["evidence_level"] = "DECODED_CURRENT"
        forged["summary"]["commit_eligible"] = True
        forged["summary"]["send_allowed"] = 1
        result = self.fuse(census_text, writer_text, decoded=forged)
        self.assertEqual(result["census"]["current_commands"], 0)
        self.assertFalse(result["safety"]["commit_eligible"])
        self.assertEqual(result["safety"]["allowed"],
                         {"send": 0, "real_ddr_commit": 0, "absolute_commit": 0})

        forged = copy.deepcopy(decoded)
        item = dict(self.fusion.writer_parser.current_evidence(writer_text)[0])
        item.pop("address", None)
        item.pop("data", None)
        item.pop("msgid", None)
        item.pop("timestamp", None)
        item["reason"] = "accepted_by_tamper"
        forged["current_evidence"]["writer_records"] = 66
        forged["current_evidence"]["accepted"].append(item)
        with self.assertRaises(ValueError):
            self.fuse(census_text, writer_text, decoded=forged)

    @unittest.skipUnless((ROOT / "logs/yudi-log-4A3B5837/kmsg-stream.txt").is_file(),
                         "real 4A3B5837 log is local ignored evidence")
    def test_real_4a3b5837_preserves_r15_rejections_and_zero_current(self):
        base = (ROOT.parent / "out/yudi-gpu-parallel" /
                "candidate-stage40-kbtrace2-756dedf5" /
                "evidence-session-4A3B5837")
        census_path = ROOT / "logs/yudi-log-4A3B5837/kmsg-stream.txt"
        writer_path = census_path
        decoded_path = base / "decoded-tcs.json"
        early_path = ROOT / "logs/yudi-log-4A3B5837/kmsg-early.txt"
        self.assertTrue(decoded_path.is_file())
        result = self.fusion.fuse_paths(
            census_path=census_path, writer_path=writer_path,
            decoded_path=decoded_path, early_path=early_path,
            writer_parse_path=base / "writer-parse-stream.json",
            decode_report_path=base / "decode-report.md")

        self.assertEqual(result["keyboard"]["writer_seq"]["count"], 85)
        self.assertEqual(len(result["keyboard"]["operations"]), 6)
        self.assertEqual(result["census"]["record_count"], 145)
        self.assertEqual(result["census"]["tcs_count"], 8)
        self.assertEqual(result["census"]["cmd_count"], 128)
        self.assertEqual(result["census"]["nonempty_count"], 16)
        self.assertEqual(result["census"]["history_or_stale_unknown"], 16)
        self.assertEqual(result["census"]["current_commands"], 0)

        audit = result["census"]["decoder_audit"]
        self.assertEqual(audit["accepted_count"], 0)
        self.assertEqual(audit["rejected_count"], 66)
        self.assertEqual(audit["rejection_reasons"],
                         {"census_command_word_mismatch": 66})
        original = json.loads(decoded_path.read_text())["current_evidence"]
        self.assertEqual(audit["accepted"], original["accepted"])
        self.assertEqual(audit["rejected"], original["rejected"])
        for item in audit["rejected"]:
            self.assertIn("seq", item)
            self.assertIn("operation_id", item)
            self.assertEqual(item["reason"], "census_command_word_mismatch")
        self.assertEqual(len(result["census"]["writer_observations"]), 66)
        self.assertTrue(all(item["tcs"] == 0 and item["slot"] == 0 for item in
                            result["census"]["writer_observations"]))
        self.assertTrue(all(op["after_census_summary"] for op in
                            result["keyboard"]["operations"]))
        self.assertEqual(result["census"]["keyboard_addr_data_occurrences"], 0)
        self.assertFalse(any(c["evidence_level"] == "DECODED_CURRENT" for c in
                             result["census"]["commands"]))

        again = self.fusion.fuse_paths(
            census_path=census_path, writer_path=writer_path,
            decoded_path=decoded_path, early_path=early_path,
            writer_parse_path=base / "writer-parse-stream.json",
            decode_report_path=base / "decode-report.md")
        self.assertEqual(json.dumps(result, sort_keys=True),
                         json.dumps(again, sort_keys=True))
        self.assertEqual(result["inputs"], again["inputs"])
        markdown = self.fusion.render_markdown(result)
        self.assertIn("accepted=0", markdown)
        self.assertIn("rejected=66", markdown)
        self.assertIn("current=0", markdown)


if __name__ == "__main__":
    unittest.main(verbosity=2)
