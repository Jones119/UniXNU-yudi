#!/usr/bin/env python3
"""Strict validator for stage40 yudi-icc-census-v1 JSONL records.

Structural validation only. TCS words do not prove owner, generation, lock,
cleanup, floor provenance, DDR completion or commit eligibility.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys
from typing import Any

MARKER = "yudi-icc-census "
DOMAIN = "yudi-icc-census-v1"
SCHEMA = 1
SESSION_RE = re.compile(
    r"^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-"
    r"[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$"
)
PHASES = ("selection", "msgid_write", "addr_write", "data_write",
          "command_enable", "wait_write", "trigger", "completion", "cleanup")
STATE_UNKNOWN = 0
STATE_NOT_ATTEMPTED = 1
STATE_OBSERVED = 2
STATE_FAILED = 3
UNKNOWN_WRITERS = {0, 1, 2}
FRESHNESS = {0, 1, 2}
READ_STATUS = {0, 1, 2}
COMMON = ("kind", "schema", "domain", "session", "seq")
FIELDS = {
    "run": COMMON + ("stage", "voter", "domain_id", "geometry_source",
                     "xnu_runtime_enumerated", "session_parse_rc",
                     "display_visited", "read_only", "write_operations"),
    "writer": COMMON + ("writer", "rsc_domain", "voter", "writer_kind", "name",
                        "static_known", "runtime_observed", *PHASES,
                        "generation_current", "freshness", "retained",
                        "safe_reject"),
    "lock": COMMON + ("writer", "rsc_domain", "voter", "ownership",
                      "rsc_generation_valid", "rsc_generation",
                      "unified_lock", "cross_voter_order",
                      "all_writers_current", "unknown_writers_absent",
                      "unknown_writer_present", "floor_ready"),
    "floor": COMMON + ("floor_evidence", "floor_source_ready",
                       "floor_bound", "node_count", "runtime_nodes",
                       "stock_zero_nodes", "unresolved_nodes"),
    "geometry": COMMON + ("controller_base", "drv_window_base", "drv_id",
                          "tcs_offset", "wait_mask", "hw_config",
                          "hw_read_status", "cfg_rc", "max_tcs", "total_tcs"),
    "tcs": COMMON + ("rsc_domain", "voter", "tcs", "slot",
                     "ledger_generation", "observed_generation",
                     "rsc_generation", "rsc_generation_valid", "freshness",
                     "control", "control_status", "status", "status_status",
                     "enabled", "enabled_status", "wait_mask", "wait_status",
                     "complete_mask", "cmd_status_ok_mask", "masks_valid"),
    "cmd": COMMON + ("rsc_domain", "voter", "tcs", "slot",
                     "ledger_generation", "observed_generation",
                     "rsc_generation", "rsc_generation_valid", "freshness",
                     "msgid", "msgid_status", "addr", "addr_status", "data",
                     "data_status", "cmd_status", "cmd_status_read"),
    "summary": COMMON + ("rc", "tcs_records", "cmd_records", "read_errors",
                         "bound", "floor_bound", "unknown_writers",
                         "ownership", "rsc_generation_valid", "unified_lock",
                         "cross_voter_order", "all_writers_current",
                         "unknown_writers_absent", "floor_evidence",
                         "floor_source_ready", "commit_eligible",
                         "send_allowed", "real_ddr_commit",
                         "absolute_commit_allowed"),
}
NULLABLE = {
    "control": "control_status", "status": "status_status",
    "enabled": "enabled_status", "wait_mask": "wait_status",
    "msgid": "msgid_status", "addr": "addr_status", "data": "data_status",
    "cmd_status": "cmd_status_read",
}


class ParseError(ValueError):
    pass


def _pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for key, value in pairs:
        if key in out:
            raise ValueError(f"duplicate JSON key {key}")
        out[key] = value
    return out


def _err(msg: str, line: int | None = None) -> ParseError:
    return ParseError(f"line {line}: {msg}" if line else msg)


def records(text: str) -> list[dict[str, Any]]:
    found = []
    for number, line in enumerate(text.splitlines(), 1):
        marker = line.find(MARKER)
        if marker < 0:
            continue
        try:
            rec = json.loads(line[marker + len(MARKER):],
                             object_pairs_hook=_pairs)
        except (ValueError, json.JSONDecodeError) as exc:
            raise _err(f"invalid JSON: {exc}", number) from exc
        if not isinstance(rec, dict):
            raise _err("record must be an object", number)
        rec["_line"] = number
        found.append(rec)
    return found


def _int(rec: dict[str, Any], key: str, minimum: int = 0,
         maximum: int | None = None) -> int:
    value = rec.get(key)
    if type(value) is not int or value < minimum or (
            maximum is not None and value > maximum):
        raise _err(f"{rec.get('kind')}.{key} invalid integer {value!r}",
                   rec["_line"])
    return value


def _eq(rec: dict[str, Any], key: str, expected: Any) -> None:
    if rec.get(key) != expected or type(rec.get(key)) is not type(expected):
        raise _err(f"{rec.get('kind')}.{key} must be {expected!r}",
                   rec["_line"])


def _session(rec: dict[str, Any]) -> str:
    value = rec.get("session")
    if not isinstance(value, str) or not SESSION_RE.fullmatch(value):
        raise _err("invalid session UUID", rec["_line"])
    if int(value.replace("-", ""), 16) == 0:
        raise _err("zero session UUID", rec["_line"])
    return value.lower()


def parse_log(text: str, allow_read_errors: bool = False) -> dict[str, Any]:
    rows = records(text)
    if not rows:
        raise _err("no census records")
    session = None
    last_seq = 0
    summary = None
    counts = {kind: 0 for kind in FIELDS}
    tcs_keys: set[tuple[int, int]] = set()
    cmd_keys: set[tuple[int, int]] = set()
    cmd_per_tcs: dict[int, int] = {}
    geometry = None
    read_errors = 0

    for index, rec in enumerate(rows):
        line = rec["_line"]
        kind = rec.get("kind")
        if kind not in FIELDS:
            raise _err(f"unknown kind {kind!r}", line)
        if summary is not None:
            raise _err("record after summary; summary must be last", line)
        missing = [k for k in FIELDS[kind] if k not in rec]
        extra = set(rec) - set(FIELDS[kind]) - {"_line"}
        if missing or extra:
            raise _err(f"fields missing={missing} extra={sorted(extra)}", line)
        _eq(rec, "schema", SCHEMA)
        _eq(rec, "domain", DOMAIN)
        current_session = _session(rec)
        if session is None:
            session = current_session
        elif current_session != session:
            raise _err("cross-session record", line)
        seq = _int(rec, "seq", 1)
        if seq <= last_seq:
            raise _err(f"duplicate/backward sequence {seq} after {last_seq}", line)
        if seq != last_seq + 1:
            raise _err(f"sequence gap {seq} after {last_seq}", line)
        last_seq = seq
        counts[kind] += 1

        if kind == "run":
            _eq(rec, "stage", 40)
            _eq(rec, "voter", 0)
            _eq(rec, "domain_id", 0)
            _eq(rec, "display_visited", 0)
            _eq(rec, "read_only", 1)
            _eq(rec, "write_operations", 0)
            _int(rec, "session_parse_rc", maximum=0) if rec["session_parse_rc"] == 0 else _int(rec, "session_parse_rc", minimum=-100, maximum=-1)
        elif kind == "writer":
            _int(rec, "writer", 1, 4)
            _int(rec, "voter", 0, 1)
            _int(rec, "writer_kind", 1, 4)
            _eq(rec, "static_known", 1)
            _eq(rec, "runtime_observed", STATE_UNKNOWN)
            for phase in PHASES:
                _eq(rec, phase, STATE_NOT_ATTEMPTED)
            _eq(rec, "generation_current", 0)
            _int(rec, "freshness", 0, 2)
            _eq(rec, "retained", 0)
            _eq(rec, "safe_reject", 0)
        elif kind == "lock":
            _int(rec, "writer", 0, 4)
            _int(rec, "rsc_domain", 0, 0)
            _int(rec, "voter", 0, 0)
            for key in ("ownership", "rsc_generation_valid",
                        "unified_lock", "cross_voter_order",
                        "all_writers_current", "unknown_writers_absent",
                        "unknown_writer_present", "floor_ready"):
                _eq(rec, key, STATE_UNKNOWN)
            _eq(rec, "rsc_generation", 0)
        elif kind == "floor":
            _eq(rec, "floor_evidence", STATE_NOT_ATTEMPTED)
            _eq(rec, "floor_source_ready", 0)
            _eq(rec, "floor_bound", 0)
            for key in ("node_count", "runtime_nodes",
                        "stock_zero_nodes", "unresolved_nodes"):
                _eq(rec, key, 0)
        elif kind == "geometry":
            geometry = rec
            _eq(rec, "drv_id", 2)
            _eq(rec, "controller_base", 0x17a00000)
            _eq(rec, "drv_window_base", 0x17a20000)
            _eq(rec, "tcs_offset", 0xd00)
            _eq(rec, "wait_mask", 3)
            status = _int(rec, "hw_read_status", 0, 2)
            _int(rec, "cfg_rc", -100, 100) if rec["cfg_rc"] >= 0 else _int(rec, "cfg_rc", -100, -1)
            if status != 0:
                read_errors += 1
        elif kind in ("tcs", "cmd"):
            _eq(rec, "rsc_domain", 0)
            _eq(rec, "voter", 0)
            tcs = _int(rec, "tcs", 0, 15)
            slot = _int(rec, "slot", 0, 15)
            if kind == "tcs":
                _eq(rec, "slot", 0)
                key = (tcs, slot)
                if key in tcs_keys:
                    raise _err("duplicate TCS record", line)
                tcs_keys.add(key)
                for key_name in ("control_status", "status_status",
                                 "enabled_status", "wait_status"):
                    status = _int(rec, key_name, 0, 2)
                    read_errors += status == 2
                _int(rec, "complete_mask", 0, 0xffff)
                _int(rec, "cmd_status_ok_mask", 0, 0xffff)
                _int(rec, "masks_valid", 0, 1)
            else:
                identity = (tcs, slot)
                if identity in cmd_keys:
                    raise _err("duplicate CMD slot", line)
                cmd_keys.add(identity)
                cmd_per_tcs[tcs] = cmd_per_tcs.get(tcs, 0) + 1
                for key_name in ("msgid_status", "addr_status",
                                 "data_status", "cmd_status_read"):
                    status = _int(rec, key_name, 0, 2)
                    read_errors += status == 2
            _eq(rec, "ledger_generation", 0)
            _eq(rec, "observed_generation", 0)
            _eq(rec, "rsc_generation", 0)
            _eq(rec, "rsc_generation_valid", 0)
            _int(rec, "freshness", 0, 2)
            for value_field, status_field in NULLABLE.items():
                if value_field not in rec:
                    continue
                status = rec[status_field]
                value = rec[value_field]
                if status == 0:
                    _int(rec, value_field, 0, 0xffffffff)
                elif value is not None:
                    raise _err(f"{value_field} must be null on failed read", line)
        elif kind == "summary":
            summary = rec
            _eq(rec, "stage", 40) if "stage" in rec else None
            _int(rec, "rc", -100, 100) if rec["rc"] >= 0 else _int(rec, "rc", -100, -1)
            _int(rec, "tcs_records", 0, 16)
            _int(rec, "cmd_records", 0, 256)
            _int(rec, "read_errors", 0, 100000)
            _int(rec, "bound", 0, 1)
            _eq(rec, "floor_bound", 0)
            _int(rec, "unknown_writers", 0, 2)
            for key in ("ownership", "rsc_generation_valid", "unified_lock",
                        "cross_voter_order", "all_writers_current",
                        "unknown_writers_absent"):
                _eq(rec, key, STATE_UNKNOWN)
            _eq(rec, "floor_evidence", STATE_NOT_ATTEMPTED)
            _eq(rec, "floor_source_ready", 0)
            _eq(rec, "commit_eligible", 0)
            for key in ("send_allowed", "real_ddr_commit",
                        "absolute_commit_allowed"):
                _eq(rec, key, 0)
            if not rec["bound"]:
                _eq(rec, "rc", -80)

    if summary is None:
        raise _err("missing summary")
    if rows[-1].get("kind") != "summary":
        raise _err("summary must be last")
    if counts["run"] != 1:
        raise _err("exactly one run record required")
    if counts["writer"] != 4:
        raise _err("four known-writer records required")
    if counts["lock"] != 1 or counts["floor"] != 1:
        raise _err("one lock and one floor record required")
    if counts["geometry"] != 1 or geometry is None:
        raise _err("exactly one geometry record required")
    expected_tcs = geometry["total_tcs"]
    if summary["rc"] == 0:
        if counts["tcs"] != expected_tcs or len(tcs_keys) != expected_tcs:
            raise _err("successful run requires every configured TCS")
        if any(cmd_per_tcs.get(tcs) != 16 for tcs in range(expected_tcs)):
            raise _err("successful run requires 16 CMD records per TCS")
    if summary["tcs_records"] != counts["tcs"]:
        raise _err("summary tcs_records mismatch")
    if summary["cmd_records"] != counts["cmd"]:
        raise _err("summary cmd_records mismatch")
    if summary["read_errors"] != read_errors:
        raise _err(f"summary read_errors {summary['read_errors']} != {read_errors}")
    if read_errors and not allow_read_errors:
        raise _err(f"{read_errors} read errors; pass --allow-read-errors only for offline inspection")
    if summary["rc"] == 0 and read_errors:
        raise _err("summary rc=0 with read errors")
    if summary["bound"] and summary["rc"] == -80 and rows[0]["session_parse_rc"] == 0:
        raise _err("input error does not match successful session parse")
    return {"session": session, "sequence": last_seq, "counts": counts,
            "read_errors": read_errors, "summary": summary}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("log", type=Path)
    parser.add_argument("--allow-read-errors", action="store_true")
    args = parser.parse_args(argv)
    try:
        result = parse_log(args.log.read_text(errors="replace"),
                           args.allow_read_errors)
    except (OSError, ParseError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    print(json.dumps({"ok": True, **result}, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
