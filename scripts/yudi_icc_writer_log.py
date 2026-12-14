#!/usr/bin/env python3
"""Strict offline validator for yudi-icc-writer-v1 keyboard phase records.

This validates observed writes and bounded summaries only. COMPLETE status and
cleanup never imply global RSC/DDR completion, ownership, generation or locks.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys
from typing import Any

MARKER = "yudi-icc-writer "
DOMAIN = "yudi-icc-writer-v1"
SCHEMA = 1
SESSION_RE = re.compile(
    r"^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-"
    r"[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$")
ZERO_SESSION = "00000000-0000-0000-0000-000000000000"
PHASES = ("wait", "msgid", "addr", "data", "enable", "trigger",
          "disable", "wait_clear", "irq_clear", "control_restore")
CLEANUP_PHASES = ("disable", "wait_clear", "irq_clear", "control_restore")
COMMON = ("kind", "schema", "domain", "session", "seq", "session_parse_rc")
FIELDS = {
    "run": COMMON + ("enabled", "writer", "operation_count"),
    "op": COMMON + ("op", "tcs", "offset", "ldo", "register_kind",
                    "address", "data", "msgid"),
    "phase": COMMON + ("op", "phase", "offset", "value", "write_kind"),
    "poll": COMMON + ("op", "first_status", "final_status", "polls",
                      "complete_seen", "issued_seen"),
    "cleanup": COMMON + ("op", "performed", "disabled", "wait_cleared",
                         "irq_cleared", "control_restored"),
    "summary": COMMON + ("op", "rc", "complete_seen", "polls",
                         "final_status", "cleanup_performed", "owner",
                         "rsc_generation", "freshness", "unified_lock",
                         "cross_voter_order"),
}
EXPECTED_OPS = (
    (0, 0x42E00, "ldoc12", "voltage", 1800),
    (1, 0x42E08, "ldoc12", "mode", 4),
    (2, 0x42E04, "ldoc12", "enable", 1),
    (3, 0x41500, "ldoc13", "voltage", 2700),
    (4, 0x41508, "ldoc13", "mode", 4),
    (5, 0x41504, "ldoc13", "enable", 1),
)
UNKNOWN = 0


class ParseError(ValueError):
    pass


def _int(rec: dict, key: str, line: int, lo: int, hi: int) -> int:
    value = rec.get(key)
    if type(value) is not int or not lo <= value <= hi:
        raise ParseError(f"line {line}: {rec.get('kind')}.{key} invalid {value!r}")
    return value


def _eq(rec: dict, key: str, expected: Any, line: int) -> None:
    if type(expected) is int:
        _int(rec, key, line, expected, expected)
    elif rec.get(key) != expected or type(rec.get(key)) is not type(expected):
        raise ParseError(f"line {line}: {key} must be {expected!r}")


def records(text: str) -> list[tuple[dict[str, Any], int]]:
    found = []
    for number, line in enumerate(text.splitlines(), 1):
        marker = line.find(MARKER)
        if marker < 0:
            continue
        payload = line[marker + len(MARKER):]
        if not payload.lstrip().startswith("{"):
            continue
        try:
            rec = json.loads(payload)
        except (ValueError, json.JSONDecodeError) as exc:
            raise ParseError(f"line {number}: invalid JSON: {exc}") from exc
        if not isinstance(rec, dict):
            raise ParseError(f"line {number}: record must be object")
        found.append((rec, number))
    return found


def parse_log(text: str, expect_six: bool = True) -> dict[str, Any]:
    rows = records(text)
    if not rows:
        raise ParseError("no writer-v1 records")
    session = None
    session_rc = None
    last_seq = 0
    summaries = {}
    ops = {}
    phases = {}
    cleanups = {}
    polls = {}
    run_seen = False
    closed_ops = set()
    for rec, line in rows:
        kind = rec.get("kind")
        if kind != "summary" and rec.get("op") in closed_ops:
            raise ParseError(f"line {line}: record after op summary")
        if kind not in FIELDS:
            raise ParseError(f"line {line}: unknown kind {kind!r}")
        missing = [k for k in FIELDS[kind] if k not in rec]
        extra = set(rec) - set(FIELDS[kind])
        if missing or extra:
            raise ParseError(f"line {line}: missing={missing} extra={sorted(extra)}")
        _eq(rec, "schema", SCHEMA, line)
        _eq(rec, "domain", DOMAIN, line)
        seq = _int(rec, "seq", line, 1, 0xFFFFFFFF)
        if seq != last_seq + 1:
            raise ParseError(f"line {line}: sequence gap/duplicate/rollback {seq}")
        last_seq = seq
        rc = _int(rec, "session_parse_rc", line, -2, 0)
        if session_rc is None:
            session_rc = rc
            if kind != "run":
                raise ParseError("first record must be run")
        elif rc != session_rc:
            raise ParseError(f"line {line}: session_parse_rc changed")
        value = rec["session"]
        if not isinstance(value, str) or not SESSION_RE.fullmatch(value):
            raise ParseError(f"line {line}: invalid session UUID")
        if session is None:
            session = value.lower()
            if session_rc != 0 and session != ZERO_SESSION:
                raise ParseError("unbound session requires explicit zero UUID")
            if session_rc == 0 and session == ZERO_SESSION:
                raise ParseError("zero UUID with successful session parse")
        elif value.lower() != session:
            raise ParseError(f"line {line}: cross-session record")

        if kind == "run":
            if run_seen:
                raise ParseError(f"line {line}: duplicate run")
            run_seen = True
            _eq(rec, "enabled", 1, line)
            _eq(rec, "writer", "keyboard-ldo12-ldo13", line)
            _eq(rec, "operation_count", 6, line)
            if session_rc != 0:
                _eq(rec, "enabled", 1, line)
        elif kind == "op":
            op = _int(rec, "op", line, 0, 5)
            if op in ops:
                raise ParseError(f"duplicate op {op}")
            tcs = _int(rec, "tcs", line, 0, 2)
            offset = _int(rec, "offset", line, 0, 0xFFFF)
            address = _int(rec, "address", line, 0, 0xFFFFFFFF)
            data = _int(rec, "data", line, 0, 0xFFFFFFFF)
            msgid = _int(rec, "msgid", line, 0, 0xFFFFFFFF)
            expected = EXPECTED_OPS[op]
            if (address, data) != (expected[1], expected[4]):
                raise ParseError(f"op{op}: unexpected address/data")
            if rec["ldo"] != expected[2] or rec["register_kind"] != expected[3]:
                raise ParseError(f"op{op}: LDO/register mismatch")
            if offset != 0xD00 + tcs * 0x2A0 + 0x34 or msgid != 0x10108:
                raise ParseError(f"op{op}: offset/msgid mismatch")
            ops[op] = rec
            phases[op] = []
        elif kind == "phase":
            op = _int(rec, "op", line, 0, 5)
            phase = rec["phase"]
            if phase not in PHASES:
                raise ParseError(f"illegal phase {phase!r}")
            _int(rec, "offset", line, 0, 0xFFFF)
            _int(rec, "value", line, 0, 0xFFFFFFFF)
            _int(rec, "write_kind", line, 0, 1)
            phases.setdefault(op, []).append(rec)
        elif kind == "poll":
            op = _int(rec, "op", line, 0, 5)
            _int(rec, "first_status", line, 0, 0xFFFFFFFF)
            _int(rec, "final_status", line, 0, 0xFFFFFFFF)
            _int(rec, "polls", line, 1, 5000)
            _int(rec, "complete_seen", line, 0, 1)
            _int(rec, "issued_seen", line, 0, 1)
            if op in polls:
                raise ParseError(f"duplicate poll op{op}")
            polls[op] = rec
        elif kind == "cleanup":
            op = _int(rec, "op", line, 0, 5)
            for key in ("performed", "disabled", "wait_cleared",
                        "irq_cleared", "control_restored"):
                _int(rec, key, line, 0, 1)
            if rec["performed"] and not all(rec[k] for k in
                                            ("disabled", "wait_cleared",
                                             "irq_cleared", "control_restored")):
                raise ParseError(f"op{op}: incomplete successful cleanup flags")
            if not rec["performed"] and any(rec[k] for k in
                                            ("disabled", "wait_cleared",
                                             "irq_cleared", "control_restored")):
                raise ParseError(f"op{op}: timeout cannot claim cleanup")
            cleanups[op] = rec
        else:
            op = _int(rec, "op", line, 0, 5)
            closed_ops.add(op)
            rc = _int(rec, "rc", line, -1, 0)
            _int(rec, "complete_seen", line, 0, 1)
            _int(rec, "polls", line, 1, 5000)
            _int(rec, "final_status", line, 0, 0xFFFFFFFF)
            _int(rec, "cleanup_performed", line, 0, 1)
            for key in ("owner", "rsc_generation", "freshness",
                        "unified_lock", "cross_voter_order"):
                _eq(rec, key, UNKNOWN, line)
            if op in summaries:
                raise ParseError(f"duplicate summary op{op}")
            if (rc == 0) != bool(rec["complete_seen"]):
                raise ParseError(f"op{op}: rc/complete mismatch")
            if rc == 0 and not rec["cleanup_performed"]:
                raise ParseError(f"op{op}: success requires actual cleanup")
            if rc != 0 and rec["cleanup_performed"]:
                raise ParseError(f"op{op}: timeout summary claims cleanup")
            summaries[op] = rec

    if not run_seen:
        raise ParseError("run required")
    if session_rc != 0:
        if any(rec["kind"] != "run" for rec, _ in rows):
            raise ParseError("unbound session cannot contain RPMh operations")
        if last_seq != 1:
            raise ParseError("unbound session must contain only run seq=1")
        return {
            "session": session, "session_parse_rc": session_rc,
            "sequence": last_seq, "operations": 0, "successes": 0,
            "timeouts": 0, "complete_is_global_completion": False,
            "cleanup_proves_unified_lock": False, "owner": "UNKNOWN",
            "rsc_generation": "UNKNOWN", "freshness": "UNKNOWN",
            "unified_lock": "UNKNOWN", "cross_voter_order": "UNKNOWN",
            "records": len(rows),
        }
    if not ops:
        raise ParseError("operations required")
    if expect_six and set(ops) != set(range(6)):
        raise ParseError(f"expected six operations, got {sorted(ops)}")
    for op, rec in ops.items():
        if rec["seq"] >= summaries[op]["seq"]:
            raise ParseError(f"op{op}: summary must follow op")
        expected = ["wait", "msgid", "addr", "data", "enable", "trigger"]
        if summaries[op]["rc"] == 0:
            expected += ["disable", "wait_clear", "irq_clear",
                         "control_restore"]
        actual = [p["phase"] for p in phases.get(op, [])]
        if actual != expected:
            raise ParseError(f"op{op}: phase order {actual}")
        if op not in polls or op not in cleanups or op not in summaries:
            raise ParseError(f"op{op}: missing poll/cleanup/summary")
        summary = summaries[op]
        if summary["rc"] == 0:
            if not polls[op]["complete_seen"] or not summary["complete_seen"]:
                raise ParseError(f"op{op}: success lacks complete bit")
        elif polls[op]["complete_seen"] or summary["complete_seen"]:
            raise ParseError(f"op{op}: timeout with complete bit")

    return {
        "session": session, "session_parse_rc": session_rc,
        "sequence": last_seq, "operations": len(ops),
        "successes": sum(r["rc"] == 0 for r in summaries.values()),
        "timeouts": sum(r["rc"] != 0 for r in summaries.values()),
        "complete_is_global_completion": False,
        "cleanup_proves_unified_lock": False,
        "owner": "UNKNOWN", "rsc_generation": "UNKNOWN",
        "freshness": "UNKNOWN", "unified_lock": "UNKNOWN",
        "cross_voter_order": "UNKNOWN",
        "records": len(rows),
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("log", type=Path)
    parser.add_argument("--allow-partial", action="store_true")
    args = parser.parse_args(argv)
    try:
        result = parse_log(args.log.read_text(errors="replace"),
                           expect_six=not args.allow_partial)
    except (OSError, ParseError, KeyError, TypeError, ValueError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    print(json.dumps({"ok": True, **result}, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
