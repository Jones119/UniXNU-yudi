#!/usr/bin/env python3
"""Contract tests for the stage30 RSC sampler JSONL validator."""
from __future__ import annotations

import copy
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts/yudi_icc_sampler_log.py"
SPEC = importlib.util.spec_from_file_location("yudi_icc_sampler_log", SCRIPT)
assert SPEC and SPEC.loader
parser = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(parser)

SESSION = "123e4567-e89b-12d3-a456-426614174000"
OTHER_SESSION = "0f8e6a44-7d21-4f91-a563-2c8b7d9e1001"

# Values are exactly those emitted by yudi_icc_sampler_voter_config() and the
# stock FDT parse. groups are in TCS type order, not FDT cell order.
GEOMETRY = (
    {
        "voter": 0,
        "controller_base": 0x17A00000,
        "drv_window_base": 0x17A20000,
        "drv_index": 2,
        "drv_id": 2,
        "tcs_offset": 0xD00,
        "wait_mask": 3,
        "hw_config": 8 << 12,
        "hw_read_status": 0,
        "cfg_rc": 0,
        "max_tcs": 8,
        "total_tcs": 8,
        "groups": [[0, 3, 2], [1, 5, 2], [2, 0, 3], [3, 7, 0], [4, 7, 1]],
        "cells": [2, 3, 0, 2, 1, 2, 3, 0, 4, 1],
    },
    {
        "voter": 1,
        "controller_base": 0x0AF20000,
        "drv_window_base": 0x0AF20000,
        "drv_index": 0,
        "drv_id": 0,
        "tcs_offset": 0x1C00,
        "wait_mask": 1,
        "hw_config": 2,
        "hw_read_status": 0,
        "cfg_rc": 0,
        "max_tcs": 2,
        "total_tcs": 2,
        "groups": [[0, 0, 1], [1, 1, 1], [2, 0, 0], [3, 2, 0], [4, 2, 0]],
        "cells": [2, 0, 0, 1, 1, 1, 3, 0, 4, 0],
    },
)


def geometry(voter: int) -> dict:
    return copy.deepcopy(GEOMETRY[voter])


def group_for(geo: dict, tcs: int) -> tuple[int, int]:
    for group, offset, count in geo["groups"]:
        if count and offset <= tcs < offset + count:
            return group, offset
    raise AssertionError(f"no group for tcs {tcs}")


def make_records(rounds: int = 2, include_display: bool = False) -> list[dict]:
    """Generate real-shaped apps/display records with loops for all slots."""
    assert rounds in (1, 2)
    records: list[dict] = []
    voters = 2 if include_display else 1

    def add(kind: str, **fields) -> dict:
        record = {
            "kind": kind,
            "schema": 1,
            "domain": "yudi-icc-sampler-v1",
            "session": SESSION,
        }
        record.update(fields)
        records.append(record)
        return record

    add(
        "run",
        stage=30,
        rounds=rounds,
        interval_us=100000,
        include_display=int(include_display),
        geometry_source="stock_fdt",
        xnu_runtime_enumerated=0,
        owner="unknown",
        generation="unknown",
        lock_unified=0,
        commit_eligible=0,
        send_allowed=0,
    )
    geometries = [geometry(voter) for voter in range(voters)]
    for geo in geometries:
        add("geometry", **geo)

    sequence = 0
    for round_index in range(rounds):
        for geo in geometries:
            voter = geo["voter"]
            sequence += 1
            drv_seq = sequence
            add(
                "drv",
                seq=drv_seq,
                round=round_index,
                voter=voter,
                start_ns=1000 + round_index,
                end_ns=2000 + round_index,
                irq_enable=0x10 + voter,
                irq_enable_status=0,
                irq_status=0x20 + voter,
                irq_status_status=0,
            )
            for tcs in range(geo["total_tcs"]):
                sequence += 1
                tcs_seq = sequence
                group, group_offset = group_for(geo, tcs)
                add(
                    "tcs",
                    seq=tcs_seq,
                    drv_seq=drv_seq,
                    round=round_index,
                    voter=voter,
                    tcs=tcs,
                    group=group,
                    group_offset=group_offset,
                    start_ns=3000 + tcs,
                    end_ns=4000 + tcs,
                    control=0x100 + tcs,
                    control_status=0,
                    status=0x200 + tcs,
                    status_status=0,
                    enabled=1,
                    enabled_status=0,
                    wait_mask=geo["wait_mask"],
                    wait_status=0,
                    complete_mask=0xFFFF,
                    cmd_status_ok_mask=0xFFFF,
                    freshness=0 if round_index == 0 else 1,
                )
                for slot in range(16):
                    add(
                        "cmd",
                        seq=tcs_seq,
                        drv_seq=drv_seq,
                        round=round_index,
                        voter=voter,
                        tcs=tcs,
                        slot=slot,
                        msgid=0x30000 + tcs * 16 + slot,
                        msgid_status=0,
                        addr=0x40000 + tcs * 16 + slot,
                        addr_status=0,
                        # The plan's mutation test relies on this being zero.
                        data=0,
                        data_status=0,
                        cmd_status=1 << 16,
                        cmd_status_read=0,
                    )

    add(
        "summary",
        rc=0,
        rounds_completed=rounds,
        drv_records=rounds * voters,
        tcs_records=sum(rounds * g["total_tcs"] for g in geometries),
        cmd_records=sum(rounds * g["total_tcs"] * 16 for g in geometries),
        read_errors=0,
        sequence=sequence,
        owner="unknown",
        generation="unknown",
        lock_unified=0,
        freshness_scope="read_stable_only",
        commit_eligible=0,
        send_allowed=0,
    )
    return records


def render(records: list[dict], prefix: str = "kernel: ") -> str:
    return "\n".join(
        prefix + parser.MARKER + json.dumps(record, separators=(",", ":"))
        for record in records
    ) + "\n"


def kind(records: list[dict], name: str) -> list[dict]:
    return [record for record in records if record["kind"] == name]


def select(records: list[dict], name: str, **criteria) -> dict:
    matches = [
        record for record in records
        if record["kind"] == name
        and all(record.get(key) == value for key, value in criteria.items())
    ]
    assert len(matches) == 1, (name, criteria, len(matches))
    return matches[0]


class SamplerLogTests(unittest.TestCase):
    def setUp(self):
        self.records = make_records()
        self.log_text = render(self.records)

    def parse_records(self, records: list[dict], **kwargs):
        return parser.parse_log(render(records), **kwargs)

    def test_two_identical_rounds_are_stable_only(self):
        report = parser.parse_log(self.log_text)
        # Eight real apps TCS events per round, not two: the plan snippet's
        # tcs_records==2 belongs to a two-TCS display-shaped fixture.
        self.assertEqual(report["summary"]["tcs_records"], 16)
        self.assertEqual(report["summary"]["cmd_records"], 256)
        self.assertEqual(report["summary"]["drv_records"], 2)
        self.assertEqual(len(report["rounds"]), 2)
        tcs0 = report["rounds"][0]["voters"][0]["tcs"][0]
        tcs1 = report["rounds"][1]["voters"][0]["tcs"][0]
        self.assertEqual(tcs0["freshness"], 0)
        self.assertEqual(tcs1["freshness"], 1)
        self.assertTrue(report["complete"])
        self.assertFalse(report["capabilities"]["commit_eligible"])
        self.assertFalse(report["capabilities"]["send_allowed"])
        self.assertFalse(report["capabilities"]["absolute_commit_allowed"])
        self.assertFalse(report["capabilities"]["real_ddr_commit"])
        self.assertEqual(report["capabilities"]["freshness_scope"],
                         "read_stable_only")
        self.assertEqual(report["source"]["format"],
                         "yudi-icc-sampler-v1-jsonl")
        self.assertIn("structure", report["provenance"]["authenticity"])
        self.assertIn("not authenticated",
                      report["provenance"]["authenticity"])
        self.assertEqual(report["provenance"]["owner"], "unverified")
        self.assertEqual(report["provenance"]["generation"], "unverified")
        self.assertEqual(report["provenance"]["freshness"], "unverified")

    def test_sequence_allocation_and_command_reuse_match_real_c_core(self):
        report = parser.parse_log(self.log_text)
        first = report["rounds"][0]["voters"][0]
        second = report["rounds"][1]["voters"][0]
        self.assertEqual(first["drv"]["seq"], 1)
        self.assertNotIn("drv_seq", first["drv"])
        self.assertEqual([t["seq"] for t in first["tcs"]],
                         list(range(2, 10)))
        self.assertTrue(all(t["drv_seq"] == 1 for t in first["tcs"]))
        self.assertEqual(second["drv"]["seq"], 10)
        self.assertEqual([t["seq"] for t in second["tcs"]],
                         list(range(11, 19)))
        self.assertTrue(all(t["drv_seq"] == 10 for t in second["tcs"]))
        for tcs in first["tcs"]:
            self.assertEqual(len(tcs["commands"]), 16)
            self.assertTrue(all(c["seq"] == tcs["seq"] for c in tcs["commands"]))
            self.assertTrue(all(c["drv_seq"] == tcs["drv_seq"]
                                for c in tcs["commands"]))
        self.assertEqual(report["summary"]["sequence"], 18)

    def test_apps_groups_and_zero_count_cursor_are_validated(self):
        report = parser.parse_log(self.log_text)
        geo = report["geometry"][0]
        self.assertEqual(geo["groups"], GEOMETRY[0]["groups"])
        by_tcs = report["rounds"][0]["voters"][0]["tcs"]
        self.assertEqual([(t["tcs"], t["group"], t["group_offset"])
                          for t in by_tcs], [
            (0, 2, 0), (1, 2, 0), (2, 2, 0),
            (3, 0, 3), (4, 0, 3),
            (5, 1, 5), (6, 1, 5),
            (7, 4, 7),
        ])

    def test_apps_hardware_config_extra_fields_do_not_invalidate_geometry(self):
        records = copy.deepcopy(self.records)
        geo = select(records, "geometry", voter=0)
        geo["hw_config"] = 0x800C8104  # route28d session22743C62 actual value
        report = self.parse_records(records)
        validated = report["geometry"][0]
        self.assertEqual(validated["hw_config"], 0x800C8104)
        self.assertEqual(validated["max_tcs"], 8)
        self.assertEqual((0x800C8104 >> 27) & 0x1F, 16)
        self.assertEqual((0x800C8104 >> 12) & 0x3F, 8)

    def test_display_geometry_with_two_tcs_and_independent_voter_seq(self):
        records = make_records(rounds=1, include_display=True)
        report = self.parse_records(records)
        self.assertEqual(report["summary"]["tcs_records"], 10)
        self.assertEqual(report["summary"]["cmd_records"], 160)
        self.assertEqual([g["voter"] for g in report["geometry"]], [0, 1])
        display = report["geometry"][1]
        self.assertEqual(display["total_tcs"], 2)
        self.assertEqual(display["hw_config"], 2)
        self.assertEqual(display["groups"],
                         [[0, 0, 1], [1, 1, 1], [2, 0, 0],
                          [3, 2, 0], [4, 2, 0]])
        voters = report["rounds"][0]["voters"]
        self.assertEqual(len(voters[0]["tcs"]), 8)
        self.assertEqual(len(voters[1]["tcs"]), 2)
        self.assertEqual(voters[1]["drv"]["seq"], 10)
        self.assertEqual([t["seq"] for t in voters[1]["tcs"]], [11, 12])
        self.assertEqual([(t["group"], t["group_offset"])
                          for t in voters[1]["tcs"]], [(0, 0), (1, 1)])
        self.assertEqual(report["summary"]["sequence"], 12)

    def test_missing_command_is_rejected(self):
        lines = self.log_text.splitlines()
        del lines[next(i for i, line in enumerate(lines)
                       if '"kind":"cmd"' in line and '"slot":15' in line)]
        with self.assertRaises(parser.ParseError):
            parser.parse_log("\n".join(lines))

    def test_missing_drv_or_tcs_is_rejected(self):
        for name, criteria in (
            ("drv", {"round": 0, "voter": 0}),
            ("tcs", {"round": 0, "voter": 0, "tcs": 0}),
        ):
            with self.subTest(name=name):
                records = copy.deepcopy(self.records)
                target = select(records, name, **criteria)
                records.remove(target)
                with self.assertRaises(parser.ParseError):
                    self.parse_records(records)

    def test_duplicate_slot_and_bad_command_order_are_rejected(self):
        records = copy.deepcopy(self.records)
        commands = [r for r in records if r["kind"] == "cmd"
                    and r["round"] == 0 and r["tcs"] == 0]
        commands[15]["slot"] = 0
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

        records = copy.deepcopy(self.records)
        indices = [i for i, record in enumerate(records)
                   if record["kind"] == "cmd"
                   and record["round"] == 0 and record["tcs"] == 0]
        records[indices[0]], records[indices[1]] = (
            records[indices[1]], records[indices[0]])
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

    def test_command_cannot_allocate_its_own_seq(self):
        records = copy.deepcopy(self.records)
        command = select(records, "cmd", round=0, tcs=0, slot=0)
        command["seq"] += 1
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

        records = copy.deepcopy(self.records)
        command = select(records, "cmd", round=0, tcs=0, slot=0)
        command["drv_seq"] += 1
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

    def test_duplicate_or_cross_session_sequence_is_rejected(self):
        duplicate = self.log_text.replace('"seq":3', '"seq":2', 1)
        with self.assertRaises(parser.ParseError):
            parser.parse_log(duplicate)
        mixed = self.log_text.replace(SESSION, OTHER_SESSION, 1)
        with self.assertRaises(parser.ParseError):
            parser.parse_log(mixed)

    def test_sequence_cannot_have_a_gap_or_start_at_zero(self):
        records = copy.deepcopy(self.records)
        second_drv = select(records, "drv", round=1, voter=0)
        second_drv["seq"] = 11
        for record in records:
            if record["kind"] == "tcs" and record["round"] == 1:
                record["seq"] += 1
            elif record["kind"] == "cmd" and record["round"] == 1:
                record["seq"] += 1
        select(records, "summary")["sequence"] = 19
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

        records = copy.deepcopy(self.records)
        first_drv = select(records, "drv", round=0, voter=0)
        first_drv["seq"] = 0
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

    def test_zero_from_failed_drv_or_tcs_read_is_not_an_observation(self):
        for name in ("drv", "tcs"):
            with self.subTest(name=name):
                records = copy.deepcopy(self.records)
                target = select(records, name, round=0, voter=0,
                                **({"tcs": 0} if name == "tcs" else {}))
                if name == "drv":
                    target["irq_enable"] = 0
                    target["irq_enable_status"] = 2
                else:
                    target["control"] = 0
                    target["control_status"] = 2
                    target["freshness"] = 3
                    select(records, "tcs", round=1, tcs=0)["freshness"] = 3
                summary = select(records, "summary")
                summary["read_errors"] = 1
                summary["rc"] = -64
                report = self.parse_records(records, allow_read_errors=True)
                if name == "drv":
                    normalized = report["rounds"][0]["voters"][0]["drv"]
                    self.assertIsNone(normalized["irq_enable"])
                    self.assertEqual(normalized["irq_enable_status"], 2)
                else:
                    normalized = report["rounds"][0]["voters"][0]["tcs"][0]
                    self.assertIsNone(normalized["control"])
                    self.assertEqual(normalized["control_status"], 2)

    def test_zero_or_malformed_or_inconsistent_uuid_is_rejected(self):
        zero = "00000000-0000-0000-0000-000000000000"
        for session in (zero, "not-a-uuid", SESSION + "x"):
            with self.subTest(session=session):
                text = self.log_text.replace(SESSION, session, 1)
                with self.assertRaises(parser.ParseError):
                    parser.parse_log(text)

    def test_backwards_sequence_and_wrong_drv_association_are_rejected(self):
        records = copy.deepcopy(self.records)
        select(records, "tcs", round=0, tcs=1)["seq"] = 1
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

        records = copy.deepcopy(self.records)
        select(records, "tcs", round=0, tcs=1)["drv_seq"] = 2
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

    def test_changed_value_requires_changed_freshness(self):
        lines = self.log_text.splitlines()
        index = next(i for i, line in enumerate(lines)
                     if '"kind":"cmd"' in line and '"round":1' in line
                     and '"tcs":0' in line and '"slot":0' in line)
        self.assertIn('"data":0', lines[index])
        lines[index] = lines[index].replace('"data":0', '"data":1', 1)
        with self.assertRaises(parser.ParseError):
            parser.parse_log("\n".join(lines))

    def test_changed_value_with_changed_freshness_is_accepted(self):
        records = copy.deepcopy(self.records)
        command = select(records, "cmd", round=1, tcs=0, slot=0)
        command["data"] = 1
        select(records, "tcs", round=1, tcs=0)["freshness"] = 2
        report = self.parse_records(records)
        tcs = report["rounds"][1]["voters"][0]["tcs"][0]
        self.assertEqual(tcs["freshness"], 2)
        self.assertTrue(report["complete"])

    def test_every_raw_snapshot_field_participates_in_freshness(self):
        locations = (
            ("tcs", "control"), ("tcs", "status"),
            ("tcs", "enabled"), ("tcs", "wait_mask"),
            ("cmd", "msgid"), ("cmd", "addr"), ("cmd", "data"),
        )
        for name, field in locations:
            with self.subTest(field=field):
                records = copy.deepcopy(self.records)
                target = select(
                    records, name, round=1, tcs=0,
                    **({"slot": 0} if name == "cmd" else {}))
                target[field] = 0xDEADBEEF
                with self.assertRaises(parser.ParseError):
                    self.parse_records(records)

    def test_complete_masks_are_recomputed(self):
        for field in ("complete_mask", "cmd_status_ok_mask"):
            with self.subTest(field=field):
                records = copy.deepcopy(self.records)
                select(records, "tcs", round=0, tcs=0)[field] = 0
                with self.assertRaises(parser.ParseError):
                    self.parse_records(records)

    def test_numeric_fields_require_bounded_json_integers(self):
        cases = (
            ("run", {"kind": "run"}, "interval_us", 100000.0),
            ("geometry", {"voter": 1}, "hw_config", 2.0),
            ("drv", {"round": 0, "voter": 0}, "irq_enable", "0"),
            ("drv", {"round": 0, "voter": 0}, "start_ns", -1),
            ("tcs", {"round": 0, "voter": 1, "tcs": 1}, "group", True),
            ("tcs", {"round": 0, "voter": 0, "tcs": 0}, "group_offset", 0.0),
            ("cmd", {"round": 0, "voter": 0, "tcs": 0, "slot": 0},
             "round", False),
            ("cmd", {"round": 0, "voter": 0, "tcs": 0, "slot": 0},
             "addr", 1 << 32),
        )
        for name, criteria, field, value in cases:
            with self.subTest(name=name, field=field, value=value):
                records = make_records(rounds=1, include_display=True)
                target = select(records, name, **criteria)
                target[field] = value
                with self.assertRaises(parser.ParseError):
                    self.parse_records(records)

    def test_invalid_read_status_is_rejected(self):
        records = copy.deepcopy(self.records)
        select(records, "cmd", round=0, tcs=0, slot=0)["data_status"] = 1
        with self.assertRaises(parser.ParseError):
            self.parse_records(records, allow_read_errors=True)

    def test_read_error_is_not_a_zero_observation(self):
        records = copy.deepcopy(self.records)
        command = select(records, "cmd", round=0, tcs=0, slot=0)
        command["data_status"] = 2
        select(records, "tcs", round=0, tcs=0)["freshness"] = 3
        # Round 1 cannot use the incomplete round-0 snapshot as its baseline.
        select(records, "tcs", round=1, tcs=0)["freshness"] = 3
        summary = select(records, "summary")
        summary["read_errors"] = 1
        summary["rc"] = -64
        report = self.parse_records(records, allow_read_errors=True)
        self.assertEqual(report["summary"]["read_errors"], 1)
        self.assertFalse(report["complete"])
        normalized = report["rounds"][0]["voters"][0]["tcs"][0]["commands"][0]
        self.assertIsNone(normalized["data"])
        self.assertEqual(normalized["data_status"], 2)
        # A successful zero remains an observation, unlike a failed zero.
        successful = report["rounds"][0]["voters"][0]["tcs"][0]["commands"][1]
        self.assertEqual(successful["data"], 0)

        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

    def test_incomplete_previous_round_cannot_be_stable_baseline(self):
        records = copy.deepcopy(self.records)
        failed = select(records, "cmd", round=0, tcs=0, slot=0)
        failed["data_status"] = 2
        select(records, "tcs", round=0, tcs=0)["freshness"] = 3
        select(records, "tcs", round=1, tcs=0)["freshness"] = 3
        summary = select(records, "summary")
        summary["read_errors"] = 1
        summary["rc"] = -64
        report = self.parse_records(records, allow_read_errors=True)
        second = report["rounds"][1]["voters"][0]["tcs"][0]
        self.assertEqual(second["freshness"], 3)
        self.assertFalse(report["complete"])

    def test_allow_read_errors_does_not_permit_forged_summary(self):
        valid_error = copy.deepcopy(self.records)
        failed = select(valid_error, "cmd", round=0, tcs=0, slot=0)
        failed["data_status"] = 2
        select(valid_error, "tcs", round=0, tcs=0)["freshness"] = 3
        select(valid_error, "tcs", round=1, tcs=0)["freshness"] = 3
        error_summary = select(valid_error, "summary")
        error_summary["read_errors"] = 1
        error_summary["rc"] = -64

        for field in ("drv_records", "tcs_records", "cmd_records"):
            with self.subTest(field=field):
                records = copy.deepcopy(valid_error)
                select(records, "summary")[field] += 1
                with self.assertRaises(parser.ParseError):
                    self.parse_records(records, allow_read_errors=True)

        records = copy.deepcopy(valid_error)
        select(records, "summary")["rc"] = 0
        with self.assertRaises(parser.ParseError):
            self.parse_records(records, allow_read_errors=True)

        records = copy.deepcopy(valid_error)
        select(records, "summary")["read_errors"] = 0
        with self.assertRaises(parser.ParseError):
            self.parse_records(records, allow_read_errors=True)

        records = copy.deepcopy(self.records)
        select(records, "summary")["rc"] = -64
        with self.assertRaises(parser.ParseError):
            self.parse_records(records, allow_read_errors=True)

    def test_summary_rounds_and_sequence_are_checked(self):
        for field, bad_value in (
            ("rounds_completed", 1),
            ("sequence", 17),
            ("sequence", 19),
        ):
            with self.subTest(field=field, value=bad_value):
                records = copy.deepcopy(self.records)
                select(records, "summary")[field] = bad_value
                with self.assertRaises(parser.ParseError):
                    self.parse_records(records)

    def test_run_stage_rounds_interval_source_and_caps_are_fixed(self):
        mutations = (
            ("stage", 29), ("rounds", 3), ("interval_us", 99999),
            ("geometry_source", "runtime"), ("xnu_runtime_enumerated", 1),
            ("lock_unified", 1), ("commit_eligible", 1),
            ("send_allowed", 1), ("include_display", 1),
        )
        for field, value in mutations:
            with self.subTest(field=field):
                records = copy.deepcopy(self.records)
                select(records, "run")[field] = value
                with self.assertRaises(parser.ParseError):
                    self.parse_records(records)

    def test_summary_capabilities_and_scope_cannot_be_overridden(self):
        for field, value in (
            ("lock_unified", 1), ("commit_eligible", 1),
            ("send_allowed", 1), ("freshness_scope", "global"),
        ):
            with self.subTest(field=field):
                records = copy.deepcopy(self.records)
                select(records, "summary")[field] = value
                with self.assertRaises(parser.ParseError):
                    self.parse_records(records)

    def test_geometry_constants_are_exact(self):
        fields = (
            "controller_base", "drv_window_base", "drv_index", "drv_id",
            "tcs_offset", "wait_mask", "max_tcs", "total_tcs",
            "groups", "cells",
        )
        for voter in (0, 1):
            # Start from a display-enabled log so both geometries are expected.
            base = make_records(rounds=1, include_display=True)
            for field in fields:
                with self.subTest(voter=voter, field=field):
                    records = copy.deepcopy(base)
                    geo = select(records, "geometry", voter=voter)
                    old = geo[field]
                    if field == "groups":
                        geo[field] = copy.deepcopy(old)
                        geo[field][0][1] += 1
                    elif field == "cells":
                        geo[field] = copy.deepcopy(old)
                        geo[field][0] = (old[0] + 1) % 5
                    else:
                        geo[field] = old + 1
                    with self.assertRaises(parser.ParseError):
                        self.parse_records(records)

    def test_hw_config_max_tcs_bits_and_decoded_field_must_agree(self):
        records = copy.deepcopy(self.records)
        geo = select(records, "geometry", voter=0)
        geo["hw_config"] ^= 1 << 12  # Change decoded apps max_tcs from 8 to 9.
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

        records = copy.deepcopy(self.records)
        geo = select(records, "geometry", voter=0)
        geo["hw_config"] = 0x800C8104
        geo["max_tcs"] = 7
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

    def test_summary_must_be_last_marked_record(self):
        records = copy.deepcopy(self.records)
        summary = select(records, "summary")
        records.remove(summary)
        first_tcs = next(i for i, record in enumerate(records)
                         if record["kind"] == "tcs")
        records.insert(first_tcs, summary)
        with self.assertRaisesRegex(parser.ParseError, "last"):
            self.parse_records(records)

    def test_duplicate_and_missing_geometry_are_rejected(self):
        records = copy.deepcopy(self.records)
        duplicate = copy.deepcopy(select(records, "geometry", voter=0))
        summary_index = next(i for i, r in enumerate(records)
                             if r["kind"] == "summary")
        records.insert(summary_index, duplicate)
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

        records = copy.deepcopy(self.records)
        records.remove(select(records, "geometry", voter=0))
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

    def test_truncated_input_without_summary_is_rejected(self):
        records = [r for r in self.records if r["kind"] != "summary"]
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

    def test_exactly_one_run_and_summary_are_required(self):
        for name in ("run", "summary"):
            with self.subTest(name=name):
                records = copy.deepcopy(self.records)
                target = select(records, name)
                if name == "run":
                    records.remove(target)
                else:
                    records.append(copy.deepcopy(target))
                with self.assertRaises(parser.ParseError):
                    self.parse_records(records)

    def test_unknown_schema_domain_kind_and_malformed_json_are_rejected(self):
        for field, value in (("schema", 2),
                            ("domain", "other-sampler")):
            with self.subTest(field=field):
                records = copy.deepcopy(self.records)
                select(records, "run")[field] = value
                with self.assertRaises(parser.ParseError):
                    self.parse_records(records)

        for bad_kind in ("bogus", []):
            records = copy.deepcopy(self.records)
            select(records, "run")["kind"] = bad_kind
            with self.assertRaises(parser.ParseError):
                self.parse_records(records)

        malformed = "unrelated\nprefix " + parser.MARKER + "{not-json}\n"
        with self.assertRaisesRegex(parser.ParseError, "line 2"):
            parser.parse_log(malformed)

        duplicate_key = self.log_text.replace(
            '"schema":1', '"schema":1,"schema":1', 1)
        with self.assertRaisesRegex(parser.ParseError, "duplicate JSON key"):
            parser.parse_log(duplicate_key)

    def test_records_yield_only_json_fields_and_reject_internal_spoofing(self):
        scanned = list(parser.records(self.log_text))
        self.assertEqual(len(scanned), len(self.records))
        self.assertNotIn("_line", scanned[0])
        self.assertEqual(scanned[0], self.records[0])

        records = copy.deepcopy(self.records)
        select(records, "run")["_line"] = 2
        with self.assertRaises(parser.ParseError):
            self.parse_records(records)

    def test_unrelated_lines_are_ignored_and_output_is_deterministic(self):
        text = "boot log\nanother line\n" + self.log_text + "tail\n"
        first = parser.parse_log(text)
        second = parser.parse_log(text)
        self.assertEqual(json.dumps(first, sort_keys=True),
                         json.dumps(second, sort_keys=True))

    def test_cli_output_and_allow_read_errors(self):
        with self.subTest(mode="output"):
            with tempfile.TemporaryDirectory() as tmp:
                log = Path(tmp) / "stage30.jsonl"
                output = Path(tmp) / "report.json"
                log.write_text(self.log_text)
                env = dict(os.environ)
                env["PYTHONDONTWRITEBYTECODE"] = "1"
                completed = subprocess.run(
                    [sys.executable, str(SCRIPT), str(log),
                     "--output", str(output)],
                    cwd=ROOT, env=env, capture_output=True, text=True,
                    check=False)
                self.assertEqual(completed.returncode, 0, completed.stderr)
                self.assertEqual(completed.stdout, "")
                raw = output.read_bytes()
                report = json.loads(raw)
                self.assertTrue(report["complete"])
                self.assertTrue(raw.endswith(b"\n"))
                self.assertEqual(raw, (json.dumps(
                    report, indent=2, sort_keys=True) + "\n").encode())

        with self.subTest(mode="allow-read-errors"):
            records = copy.deepcopy(self.records)
            command = select(records, "cmd", round=0, tcs=0, slot=0)
            command["data_status"] = 2
            select(records, "tcs", round=0, tcs=0)["freshness"] = 3
            select(records, "tcs", round=1, tcs=0)["freshness"] = 3
            summary = select(records, "summary")
            summary["read_errors"] = 1
            summary["rc"] = -64
            with tempfile.TemporaryDirectory() as tmp:
                log = Path(tmp) / "read-error.jsonl"
                output = Path(tmp) / "report.json"
                log.write_text(render(records))
                env = dict(os.environ)
                env["PYTHONDONTWRITEBYTECODE"] = "1"
                completed = subprocess.run(
                    [sys.executable, str(SCRIPT), str(log),
                     "--allow-read-errors", "--output", str(output)],
                    cwd=ROOT, env=env, capture_output=True, text=True,
                    check=False)
                self.assertEqual(completed.returncode, 0, completed.stderr)
                self.assertFalse(json.loads(output.read_text())["complete"])


if __name__ == "__main__":
    unittest.main()
