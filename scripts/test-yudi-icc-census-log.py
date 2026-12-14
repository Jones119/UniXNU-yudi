#!/usr/bin/env python3
"""Strict stage40 census parser tests and stage30 domain isolation."""
from __future__ import annotations

import copy
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts/yudi_icc_census_log.py"
SPEC = importlib.util.spec_from_file_location("yudi_icc_census_log", SCRIPT)
assert SPEC and SPEC.loader
parser = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(parser)
SAMPLER_SCRIPT = ROOT / "scripts/yudi_icc_sampler_log.py"
SPEC2 = importlib.util.spec_from_file_location("yudi_icc_sampler_log", SAMPLER_SCRIPT)
assert SPEC2 and SPEC2.loader
sampler_parser = importlib.util.module_from_spec(SPEC2)
SPEC2.loader.exec_module(sampler_parser)

SESSION = "123e4567-e89b-12d3-a456-426614174000"
OTHER = "0f8e6a44-7d21-4f91-a563-2c8b7d9e1001"
PHASES = ("selection", "msgid_write", "addr_write", "data_write",
          "command_enable", "wait_write", "trigger", "completion", "cleanup")


def valid_records() -> list[dict]:
    rows = []

    def add(record_type: str, **kw):
        r = {"kind": record_type, "schema": 1, "domain": parser.DOMAIN,
             "session": SESSION, "seq": len(rows) + 1}
        r.update(kw)
        r["kind"] = record_type
        rows.append(r)
        return r

    add("run", stage=40, voter=0, domain_id=0,
        geometry_source="stock_fdt", xnu_runtime_enumerated=0,
        session_parse_rc=0, display_visited=0, read_only=1,
        write_operations=0)
    for writer, voter, kind, name in (
            (1, 0, 1, "keyboard-ldo12-ldo13"),
            (2, 1, 2, "display-voter1"),
            (3, 0, 3, "gpu-rsc-diagnostic"),
            (4, 0, 4, "future-icc-ddr-commit")):
        kw = {p: 1 for p in PHASES}
        add("writer", writer=writer, rsc_domain=0, voter=voter, writer_kind=kind,
            name=name, static_known=1, runtime_observed=0,
            generation_current=0, freshness=0, retained=0, safe_reject=0,
            **kw)
    add("lock", writer=0, rsc_domain=0, voter=0, ownership=0,
        rsc_generation_valid=0, rsc_generation=0, unified_lock=0,
        cross_voter_order=0, all_writers_current=0,
        unknown_writers_absent=0, unknown_writer_present=0, floor_ready=0)
    add("floor", floor_evidence=1, floor_source_ready=0, floor_bound=0,
        node_count=0, runtime_nodes=0, stock_zero_nodes=0,
        unresolved_nodes=0)
    add("geometry", controller_base=0x17A00000, drv_window_base=0x17A20000,
        drv_id=2, tcs_offset=0xD00, wait_mask=3, hw_config=8 << 12,
        hw_read_status=0, cfg_attempted=1, cfg_rc=0, max_tcs=8, total_tcs=8)
    for tcs in range(8):
        add("tcs", rsc_domain=0, voter=0, tcs=tcs, slot=0,
            ledger_generation=0, observed_generation=0, rsc_generation=0,
            rsc_generation_valid=0, freshness=0,
            control=1, control_status=0, status=1, status_status=0,
            enabled=0, enabled_status=0, wait_mask=0, wait_status=0,
            complete_mask=0, cmd_status_ok_mask=0, masks_valid=1)
        for slot in range(16):
            add("cmd", rsc_domain=0, voter=0, tcs=tcs, slot=slot,
                ledger_generation=0, observed_generation=0,
                rsc_generation=0, rsc_generation_valid=0, freshness=0,
                msgid=0, msgid_status=0, addr=0, addr_status=0,
                data=0, data_status=0, cmd_status=0,
                cmd_status_read=0)
    add("summary", rc=0, tcs_records=8, cmd_records=128, read_errors=0,
        bound=1, floor_bound=0, unknown_writers=0, ownership=0,
        rsc_generation_valid=0, unified_lock=0, cross_voter_order=0,
        all_writers_current=0, unknown_writers_absent=0, floor_evidence=1,
        floor_source_ready=0, commit_eligible=0, send_allowed=0,
        real_ddr_commit=0, absolute_commit_allowed=0)
    return rows


def text(rows: list[dict]) -> str:
    return "\n".join("prefix yudi-icc-census " + json.dumps(r) for r in rows) + "\n"


class CensusParserTests(unittest.TestCase):
    def assertInvalid(self, rows: list[dict], fragment: str = "", **kw):
        with self.assertRaises(parser.ParseError) as ctx:
            parser.parse_log(text(rows), **kw)
        if fragment:
            self.assertIn(fragment, str(ctx.exception))

    def test_valid_complete_shape_and_cli(self):
        rows = valid_records()
        result = parser.parse_log(text(rows))
        self.assertEqual(result["counts"]["tcs"], 8)
        self.assertEqual(result["counts"]["cmd"], 128)
        self.assertEqual(result["sequence"], 145)
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "census.log"
            path.write_text(text(rows))
            proc = subprocess.run([sys.executable, str(SCRIPT), str(path)],
                                  capture_output=True, text=True)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertTrue(json.loads(proc.stdout)["ok"])

    def test_missing_extra_and_unknown_enum(self):
        for kind, key in (("run", "session"), ("writer", "trigger"),
                          ("lock", "unified_lock"), ("floor", "floor_evidence"),
                          ("tcs", "control_status"), ("cmd", "addr")):
            rows = valid_records()
            next(r for r in rows if r["kind"] == kind).pop(key)
            self.assertInvalid(rows, "missing")
        rows = valid_records()
        rows[0]["unexpected"] = 1
        self.assertInvalid(rows, "unexpected")
        rows = valid_records()
        rows[1]["selection"] = 99
        self.assertInvalid(rows)
        rows = valid_records()
        rows[-1]["unknown_writers"] = 3
        self.assertInvalid(rows)

    def test_sequence_session_and_summary_order(self):
        rows = valid_records()
        rows[40]["seq"] = rows[39]["seq"]
        self.assertInvalid(rows, "sequence")
        rows = valid_records()
        rows[40]["seq"] += 1
        self.assertInvalid(rows, "gap")
        rows = valid_records()
        rows[1]["session"] = OTHER
        self.assertInvalid(rows, "session")
        rows = valid_records()
        rows[-1]["session"] = "00000000-0000-0000-0000-000000000000"
        self.assertInvalid(rows, "session")
        rows = valid_records()
        rows.pop()
        self.assertInvalid(rows, "summary")
        rows = valid_records()
        rows.append(copy.deepcopy(rows[-1]))
        self.assertInvalid(rows, "after summary")
        rows = valid_records()
        rows[-2], rows[-1] = rows[-1], rows[-2]
        self.assertInvalid(rows)

    def test_truncation_bad_counts_and_read_errors(self):
        rows = valid_records()
        self.assertInvalid(rows[:80], "summary")
        rows = valid_records()
        rows[-1]["tcs_records"] = 7
        self.assertInvalid(rows, "tcs_records")
        rows = valid_records()
        rows[-1]["cmd_records"] = 127
        self.assertInvalid(rows, "cmd_records")
        rows = valid_records()
        removed = next(i for i, r in enumerate(rows)
                        if r["kind"] == "cmd" and r["tcs"] == 3 and r["slot"] == 7)
        rows.pop(removed)
        for i, r in enumerate(rows):
            r["seq"] = i + 1
        rows[-1]["cmd_records"] = 127
        self.assertInvalid(rows, "128 distinct CMD")
        rows = valid_records()
        rows[8]["control_status"] = 2
        rows[8]["control"] = None
        rows[8]["masks_valid"] = 0
        rows[8]["complete_mask"] = 0
        rows[8]["cmd_status_ok_mask"] = 0
        rows[-1]["read_errors"] = 1
        rows[-1]["rc"] = -82
        self.assertInvalid(rows, "non-OK")
        result = parser.parse_log(text(rows), allow_read_errors=True)
        self.assertEqual(result["read_errors"], 1)
        rows[-1]["read_errors"] = 0
        self.assertInvalid(rows, "read_errors")
        rows = valid_records()
        rows[8]["control_status"] = 2
        rows[8]["control"] = 0
        rows[-1]["read_errors"] = 1
        rows[-1]["rc"] = -82
        self.assertInvalid(rows, "null")

    def test_unknown_not_attempted_and_permissions(self):
        rows = valid_records()
        rows[1]["trigger"] = 0
        self.assertInvalid(rows)
        rows = valid_records()
        rows[1]["trigger"] = 2
        self.assertInvalid(rows)
        rows = valid_records()
        rows[1]["trigger"] = 1
        parser.parse_log(text(rows))
        for field in ("send_allowed", "real_ddr_commit",
                      "absolute_commit_allowed", "commit_eligible",
                      "floor_source_ready", "floor_bound"):
            rows = valid_records()
            rows[-1][field] = 1
            self.assertInvalid(rows)
        rows = valid_records()
        rows[-1]["bound"] = 0
        rows[-1]["rc"] = 0
        self.assertInvalid(rows, "rc")

    def test_geometry_success_stock_and_failure_profiles(self):
        for key, value in (("total_tcs", 0), ("total_tcs", 7),
                          ("max_tcs", 7), ("max_tcs", None),
                          ("max_tcs", True), ("total_tcs", "8")):
            rows = valid_records()
            rows[7][key] = value
            if key == "total_tcs" and value == 7:
                for rec in [r for r in rows if r["kind"] in ("tcs", "cmd") and
                            r["tcs"] == 7]:
                    rows.remove(rec)
                rows[-1].update(tcs_records=7, cmd_records=112)
                for i, rec in enumerate(rows, 1):
                    rec["seq"] = i
            self.assertInvalid(rows)
        rows = valid_records()
        rows[7]["max_tcs"] = 12
        parser.parse_log(text(rows))

        rows = valid_records()
        rows[7]["total_tcs"] = 7
        for rec in [r for r in rows if r["kind"] in ("tcs", "cmd")]:
            rows.remove(rec)
        rows[-1].update(rc=-81, tcs_records=0, cmd_records=0)
        for i, rec in enumerate(rows, 1):
            rec["seq"] = i
        result = parser.parse_log(text(rows))
        self.assertEqual(result["profile"], "geometry")
        self.assertFalse(result["success"])

        rows = valid_records()
        rows[7].update(cfg_attempted=0, cfg_rc=-82, hw_config=None,
                       hw_read_status=2, max_tcs=0, total_tcs=0)
        for rec in [r for r in rows if r["kind"] in ("tcs", "cmd")]:
            rows.remove(rec)
        rows[0]["session_parse_rc"] = 0
        rows[-1].update(rc=-82, tcs_records=0, cmd_records=0, read_errors=1)
        for i, rec in enumerate(rows, 1):
            rec["seq"] = i
        result = parser.parse_log(text(rows), allow_read_errors=True)
        self.assertEqual(result["profile"], "hw-config")
        self.assertFalse(result["success"])

        rows = valid_records()
        rows.pop(7)
        for rec in [r for r in rows if r["kind"] in ("tcs", "cmd")]:
            rows.remove(rec)
        rows[-1].update(rc=-82, tcs_records=0, cmd_records=0)
        for i, rec in enumerate(rows, 1):
            rec["seq"] = i
        result = parser.parse_log(text(rows))
        self.assertEqual(result["profile"], "pre-geometry")
        self.assertFalse(result["success"])

        rows = copy.deepcopy(rows)
        rows[0]["session_parse_rc"] = -2
        rows[0]["session"] = "00000000-0000-0000-0000-000000000000"
        for rec in rows[1:-1]:
            rec["session"] = rows[0]["session"]
        rows[-1].update(session=rows[0]["session"], rc=-80, bound=0)
        result = parser.parse_log(text(rows))
        self.assertEqual(result["profile"], "unbound-early")
        self.assertFalse(result["success"])
        rows[-1]["bound"] = 1
        self.assertInvalid(rows, "bound")

    def test_fixed_identity_masks_and_malformed_types(self):
        for index, voter, kind, name in (
                (1, 0, 1, "keyboard-ldo12-ldo13"),
                (2, 1, 2, "display-voter1"),
                (3, 0, 3, "gpu-rsc-diagnostic"),
                (4, 0, 4, "future-icc-ddr-commit")):
            rows = valid_records()
            writer = next(r for r in rows if r["kind"] == "writer" and
                          r["writer"] == index)
            self.assertEqual((writer["voter"], writer["writer_kind"],
                              writer["name"]), (voter, kind, name))
        for field, value in (("xnu_runtime_enumerated", 1),
                             ("geometry_source", "runtime_mmio"),
                             ("unknown_writers", 1)):
            rows = valid_records()
            target = rows[0] if field != "unknown_writers" else rows[-1]
            target[field] = value
            self.assertInvalid(rows)
        rows = valid_records()
        rows[2]["voter"] = 0
        self.assertInvalid(rows)
        rows = valid_records()
        for rec in [r for r in rows if r["kind"] == "writer"]:
            rec["writer"] = 1
        self.assertInvalid(rows)
        rows = valid_records()
        rows[8]["masks_valid"] = 0
        rows[8]["complete_mask"] = 1
        self.assertInvalid(rows, "masks")
        rows = valid_records()
        rows[8]["complete_mask"] = 0xffff
        self.assertInvalid(rows, "mask")
        for mutation in (
                lambda r: r[-1].update(rc="0"),
                lambda r: r[-1].update(rc=True),
                lambda r: r[-1].update(rc=[]),
                lambda r: r[-1].update(rc=None),
                lambda r: r[7].update(max_tcs=0x100000000),
                lambda r: r[7].update(max_tcs=64),
                lambda r: r[0].update(session_parse_rc="0"),
                lambda r: r[0].update(_line=1)):
            rows = valid_records()
            mutation(rows)
            self.assertInvalid(rows)

    def test_stage30_real_log_is_not_census(self):
        sample = ROOT / "logs/yudi-log-1992AA1E/kmsg.txt"
        self.assertTrue(sample.is_file())
        with self.assertRaises(parser.ParseError):
            parser.parse_log(sample.read_text(errors="replace"),
                             allow_read_errors=True)

    def test_census_is_not_stage30_sampler_success(self):
        with self.assertRaises(sampler_parser.ParseError):
            sampler_parser.parse_log(text(valid_records()),
                                     allow_read_errors=True)


if __name__ == "__main__":
    unittest.main()
