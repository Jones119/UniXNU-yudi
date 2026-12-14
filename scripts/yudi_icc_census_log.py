#!/usr/bin/env python3
"""Strict validator for stage40 yudi-icc-census-v1 JSONL records.

This validates evidence shape and internal consistency, never hardware owner,
lock, generation, cleanup, floor or DDR completion. Failed profiles are
returned as valid failure logs (result["success"]=False), never as success.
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
STATE_UNKNOWN, STATE_NOT_ATTEMPTED = 0, 1
READ_OK, READ_NOT_READ, READ_ERROR = 0, 1, 2
STOCK = {"controller_base": 0x17A00000, "drv_window_base": 0x17A20000,
         "drv_id": 2, "tcs_offset": 0xD00, "wait_mask": 3,
         "max_tcs": 8, "total_tcs": 8}
WRITERS = {
    1: (0, 1, "keyboard-ldo12-ldo13"),
    2: (1, 2, "display-voter1"),
    3: (0, 3, "gpu-rsc-diagnostic"),
    4: (0, 4, "future-icc-ddr-commit"),
}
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
                          "hw_read_status", "cfg_attempted", "cfg_rc",
                          "max_tcs", "total_tcs"),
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
    "cmd_status": "cmd_status_read", "hw_config": "hw_read_status",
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


def records_with_lines(text: str) -> tuple[list[dict[str, Any]], list[int]]:
    if not isinstance(text, str):
        raise ParseError("log text must be str")
    found, lines = [], []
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
        # Keep source line numbers out of the wire records. They are returned
        # separately so they can never be mistaken for accepted JSON fields.
        found.append(rec)
        lines.append(number)
    return found, lines


def records(text: str) -> list[dict[str, Any]]:
    return records_with_lines(text)[0]


def _int(rec: dict[str, Any], key: str, line: int, minimum: int = 0,
         maximum: int | None = None) -> int:
    value = rec.get(key)
    if type(value) is not int or not minimum <= value:
        raise _err(f"{rec.get('kind')}.{key} invalid integer {value!r}", line)
    if maximum is not None and value > maximum:
        raise _err(f"{rec.get('kind')}.{key} out of range {value!r}", line)
    return value


def _rc(rec: dict[str, Any], key: str, line: int, nonzero: bool = False) -> int:
    value = _int(rec, key, line, -1000, 0)
    if nonzero and value == 0:
        raise _err(f"{key} must be nonzero", line)
    return value


def _status(rec: dict[str, Any], key: str, line: int) -> int:
    return _int(rec, key, line, READ_OK, READ_ERROR)


def _non_ok_read(rec: dict[str, Any], key: str, line: int) -> bool:
    return _status(rec, key, line) != READ_OK


def _eq(rec: dict[str, Any], key: str, expected: Any, line: int) -> None:
    if type(expected) is int:
        _int(rec, key, line, expected, expected)
    elif rec.get(key) != expected or type(rec.get(key)) is not type(expected):
        raise _err(f"{rec.get('kind')}.{key} must be {expected!r}", line)


def _zero_session(value: Any) -> bool:
    return isinstance(value, str) and bool(SESSION_RE.fullmatch(value)) and \
        int(value.replace("-", ""), 16) == 0


def _session(value: Any, line: int, allow_zero: bool) -> str:
    if not isinstance(value, str) or not SESSION_RE.fullmatch(value):
        raise _err("invalid session UUID", line)
    zero = int(value.replace("-", ""), 16) == 0
    if zero and not allow_zero:
        raise _err("zero session UUID outside unbound early failure", line)
    if not zero and allow_zero:
        # The caller decides whether the profile is unbound. A nonzero session
        # remains valid here and is cross-checked against bound below.
        pass
    return value.lower()


def _read_value(rec: dict[str, Any], value_key: str, status_key: str,
                line: int, maximum: int = 0xFFFFFFFF) -> int | None:
    status = _int(rec, status_key, line, READ_OK, READ_ERROR)
    value = rec.get(value_key)
    if status == READ_OK:
        return _int(rec, value_key, line, 0, maximum)
    if value is not None:
        raise _err(f"{value_key} must be null when read status != OK", line)
    return None


def parse_log(text: str, allow_read_errors: bool = False) -> dict[str, Any]:
    rows, lines = records_with_lines(text)
    if not rows:
        raise _err("no census records")
    session = None
    last_seq = 0
    summary = None
    counts = {kind: 0 for kind in FIELDS}
    by_kind: dict[str, list[dict[str, Any]]] = {k: [] for k in FIELDS}
    tcs_keys: set[int] = set()
    cmd_keys: set[tuple[int, int]] = set()
    cmds_by_tcs: dict[int, list[dict[str, Any]]] = {}
    read_errors = 0

    # First pass: exact wire schema, common sequence and fixed semantics.
    for index, rec in enumerate(rows):
        line = lines[index]
        kind = rec.get("kind")
        if not isinstance(kind, str) or kind not in FIELDS:
            raise _err(f"unknown kind {kind!r}", line)
        if summary is not None:
            raise _err("record after summary; summary must be last", line)
        missing = [k for k in FIELDS[kind] if k not in rec]
        extra = set(rec) - set(FIELDS[kind])
        if missing or extra:
            raise _err(f"fields missing={missing} extra={sorted(extra)}", line)
        _eq(rec, "schema", SCHEMA, line)
        _eq(rec, "domain", DOMAIN, line)
        seq = _int(rec, "seq", line, 1, 0xFFFFFFFF)
        if seq <= last_seq:
            raise _err(f"duplicate/backward sequence {seq} after {last_seq}", line)
        if seq != last_seq + 1:
            raise _err(f"sequence gap {seq} after {last_seq}", line)
        last_seq = seq
        counts[kind] += 1
        by_kind[kind].append(rec)

        if kind == "run":
            for key, value in (("stage", 40), ("voter", 0), ("domain_id", 0),
                               ("geometry_source", "stock_fdt"),
                               ("xnu_runtime_enumerated", 0),
                               ("display_visited", 0), ("read_only", 1),
                               ("write_operations", 0)):
                _eq(rec, key, value, line)
            _int(rec, "session_parse_rc", line, -2, 0)
        elif kind == "writer":
            wid = _int(rec, "writer", line, 1, 4)
            voter, writer_kind, name = WRITERS[wid]
            _eq(rec, "rsc_domain", 0, line)
            _eq(rec, "voter", voter, line)
            _eq(rec, "writer_kind", writer_kind, line)
            if rec.get("name") != name or type(rec.get("name")) is not str:
                raise _err(f"writer {wid} name mismatch", line)
            _eq(rec, "static_known", 1, line)
            _eq(rec, "runtime_observed", STATE_UNKNOWN, line)
            for phase in PHASES:
                _eq(rec, phase, STATE_NOT_ATTEMPTED, line)
            _eq(rec, "generation_current", 0, line)
            _eq(rec, "freshness", STATE_UNKNOWN, line)
            _eq(rec, "retained", 0, line)
            _eq(rec, "safe_reject", 0, line)
        elif kind == "lock":
            _eq(rec, "writer", 0, line)
            _eq(rec, "rsc_domain", 0, line)
            _eq(rec, "voter", 0, line)
            for key in ("ownership", "rsc_generation_valid",
                        "unified_lock", "cross_voter_order",
                        "all_writers_current", "unknown_writers_absent",
                        "unknown_writer_present", "floor_ready"):
                _eq(rec, key, STATE_UNKNOWN, line)
            _eq(rec, "rsc_generation", 0, line)
        elif kind == "floor":
            _eq(rec, "floor_evidence", STATE_NOT_ATTEMPTED, line)
            for key in ("floor_source_ready", "floor_bound", "node_count",
                        "runtime_nodes", "stock_zero_nodes", "unresolved_nodes"):
                _eq(rec, key, 0, line)
        elif kind == "geometry":
            for key, value in STOCK.items():
                if key != "max_tcs" and key != "total_tcs":
                    _eq(rec, key, value, line)
            _read_value(rec, "hw_config", "hw_read_status", line)
            attempted = _int(rec, "cfg_attempted", line, 0, 1)
            cfg_rc = _rc(rec, "cfg_rc", line)
            hw_status = _status(rec, "hw_read_status", line)
            if not attempted and cfg_rc == 0:
                raise _err("skipped config cannot claim cfg_rc=0", line)
            if attempted and hw_status != READ_OK:
                raise _err("config attempted after failed HW_CONFIG read", line)
            # HW_CONFIG exposes max_tcs in six bits. Values above the stage's
            # supported 16 are valid raw evidence only for a -81 failure.
            max_tcs = _int(rec, "max_tcs", line, 0, 63)
            total_tcs = _int(rec, "total_tcs", line, 0, 16)
            if attempted and cfg_rc == 0 and max_tcs < total_tcs:
                raise _err("successful config parse requires max_tcs>=total_tcs",
                           line)
            if hw_status != READ_OK:
                read_errors += 1
        elif kind in ("tcs", "cmd"):
            _eq(rec, "rsc_domain", 0, line)
            _eq(rec, "voter", 0, line)
            tcs = _int(rec, "tcs", line, 0, 15)
            slot = _int(rec, "slot", line, 0, 15)
            if kind == "tcs":
                _eq(rec, "slot", 0, line)
                if tcs in tcs_keys:
                    raise _err("duplicate TCS", line)
                tcs_keys.add(tcs)
                for status_key in ("control_status", "status_status",
                                   "enabled_status", "wait_status"):
                    read_errors += _non_ok_read(rec, status_key, line)
                _int(rec, "complete_mask", line, 0, 0xFFFF)
                _int(rec, "cmd_status_ok_mask", line, 0, 0xFFFF)
                _int(rec, "masks_valid", line, 0, 1)
            else:
                identity = (tcs, slot)
                if tcs not in tcs_keys:
                    raise _err("CMD record without its TCS", line)
                if identity in cmd_keys:
                    raise _err("duplicate CMD slot", line)
                cmd_keys.add(identity)
                cmds_by_tcs.setdefault(tcs, []).append(rec)
                for status_key in ("msgid_status", "addr_status",
                                   "data_status", "cmd_status_read"):
                    read_errors += _non_ok_read(rec, status_key, line)
            for key in ("ledger_generation", "observed_generation",
                        "rsc_generation", "rsc_generation_valid", "freshness"):
                _eq(rec, key, 0, line)
            for value_key, status_key in NULLABLE.items():
                if (value_key, status_key) in (("hw_config", "hw_read_status"),):
                    continue
                if value_key in rec:
                    _read_value(rec, value_key, status_key, line)
        else:  # summary
            summary = rec
            _rc(rec, "rc", line)
            _int(rec, "tcs_records", line, 0, 16)
            _int(rec, "cmd_records", line, 0, 256)
            _int(rec, "read_errors", line, 0, 100000)
            _int(rec, "bound", line, 0, 1)
            _eq(rec, "floor_bound", 0, line)
            _eq(rec, "unknown_writers", STATE_UNKNOWN, line)
            for key in ("ownership", "rsc_generation_valid", "unified_lock",
                        "cross_voter_order", "all_writers_current",
                        "unknown_writers_absent"):
                _eq(rec, key, STATE_UNKNOWN, line)
            _eq(rec, "floor_evidence", STATE_NOT_ATTEMPTED, line)
            for key in ("floor_source_ready", "commit_eligible",
                        "send_allowed", "real_ddr_commit",
                        "absolute_commit_allowed"):
                _eq(rec, key, 0, line)

    if summary is None or rows[-1].get("kind") != "summary":
        raise _err("exactly one final summary required")
    if counts["run"] != 1 or counts["writer"] != 4 or \
            counts["lock"] != 1 or counts["floor"] != 1:
        raise _err("run, four writers, one lock and one floor required")
    if len({r["writer"] for r in by_kind["writer"]}) != 4:
        raise _err("writer IDs must be exactly 1..4")
    if counts["geometry"] > 1:
        raise _err("at most one geometry record")

    run = by_kind["run"][0]
    zero_session = _zero_session(run["session"])
    session_rc = run["session_parse_rc"]
    unbound = session_rc != 0
    if unbound:
        if not zero_session:
            raise _err("unbound early failure requires explicit zero UUID")
        if counts["geometry"] or counts["tcs"] or counts["cmd"]:
            raise _err("unbound profile cannot contain hardware records")
    else:
        _session(run["session"], lines[0], allow_zero=False)
    for index, rec in enumerate(rows):
        current = _session(rec["session"], lines[index], allow_zero=unbound)
        if index == 0:
            session = current
        elif current != session:
            raise _err("cross-session record", lines[index])
    expected_bound = 0 if unbound else 1
    if summary["bound"] != expected_bound:
        raise _err("bound/session_parse_rc mismatch", lines[-1])
    if unbound and summary["rc"] != -80:
        raise _err("unbound session failure rc must be -80", lines[-1])

    geometry = by_kind["geometry"][0] if by_kind["geometry"] else None
    hw_failed = geometry is not None and \
        geometry["hw_read_status"] != READ_OK
    cfg_failed = geometry is not None and geometry["cfg_attempted"] == 1 and \
        geometry["cfg_rc"] != 0
    unsupported_geometry = geometry is not None and not hw_failed and \
        not cfg_failed and geometry["cfg_attempted"] == 1 and \
        (geometry["total_tcs"] != 8 or not 1 <= geometry["max_tcs"] <= 16)
    collection_started = counts["tcs"] != 0 or counts["cmd"] != 0
    if geometry is None:
        if summary["rc"] == 0:
            raise _err("pre-geometry failure requires nonzero rc", lines[-1])
        if collection_started:
            raise _err("records without geometry", lines[-1])
    elif hw_failed:
        if collection_started:
            raise _err("HW_CONFIG failure cannot have TCS/CMD records", lines[-1])
        if geometry["cfg_attempted"] != 0 or geometry["cfg_rc"] != -82 or \
                summary["rc"] != -82:
            raise _err("invalid HW_CONFIG failure profile", lines[-1])
        if last_seq != 9:
            raise _err("HW_CONFIG failure must have nine records", lines[-1])
    elif cfg_failed:
        if collection_started:
            raise _err("config failure cannot have TCS/CMD records", lines[-1])
        if summary["rc"] not in (-80, -81) or \
                geometry["cfg_rc"] not in (-1, -80, -81):
            raise _err("invalid config failure profile", lines[-1])
        if last_seq != 9:
            raise _err("config failure must have nine records", lines[-1])
    elif geometry["cfg_attempted"] != 1 or geometry["cfg_rc"] != 0:
        raise _err("geometry was neither attempted nor successfully parsed",
                   lines[-1])
    elif unsupported_geometry:
        if collection_started or summary["rc"] != -81:
            raise _err("unsupported geometry is a pre-collection -81 failure",
                       lines[-1])
        if last_seq != 9:
            raise _err("geometry rejection must have nine records", lines[-1])

    # Record order is part of the wire contract: fixed prefix, at most one
    # geometry, then whole TCS+CMD groups, with the summary last.
    if [r["kind"] for r in rows[:7]] != \
            ["run", "writer", "writer", "writer", "writer", "lock", "floor"]:
        raise _err("invalid mandatory record prefix order", lines[0])
    geometry_index = rows.index(geometry) if geometry is not None else 7
    if geometry is not None and geometry_index != 7:
        raise _err("geometry must follow the mandatory prefix", lines[7])
    if any(r["kind"] in ("run", "writer", "lock", "floor", "geometry")
           for r in rows[8:]):
        raise _err("duplicate/out-of-order prefix record", lines[-1])
    # TCS groups are emitted in order. Slots may be absent after a failure;
    # success additionally requires the exact sixteen-slot set below.
    expected_tcs = 0
    current_tcs = None
    for index, rec in enumerate(rows[8:-1], 8):
        if rec["kind"] == "tcs":
            if rec["tcs"] != expected_tcs:
                raise _err("unexpected TCS order", lines[index])
            if geometry is None or rec["tcs"] >= geometry["total_tcs"]:
                raise _err("TCS exceeds configured geometry", lines[index])
            current_tcs = rec["tcs"]
            expected_tcs += 1
        elif rec["kind"] == "cmd":
            if current_tcs is None or rec["tcs"] != current_tcs:
                raise _err("CMD outside its TCS group", lines[index])
        else:
            raise _err("unexpected record after geometry", lines[index])

    if summary["tcs_records"] != counts["tcs"]:
        raise _err("summary tcs_records mismatch", lines[-1])
    if summary["cmd_records"] != counts["cmd"]:
        raise _err("summary cmd_records mismatch", lines[-1])
    if summary["read_errors"] != read_errors:
        raise _err("summary read_errors mismatch", lines[-1])
    if read_errors and not allow_read_errors:
        raise _err(f"{read_errors} non-OK/incomplete reads; use "
                   "--allow-read-errors for failure inspection")
    if summary["rc"] == 0 and (read_errors or unbound or hw_failed or
                               cfg_failed or unsupported_geometry):
        raise _err("success rc with failures/unbound evidence", lines[-1])
    if summary["rc"] == 0 and not collection_started:
        raise _err("successful summary without collection records", lines[-1])
    if summary["rc"] != 0 and summary["tcs_records"] == 0 and \
            summary["cmd_records"] == 0 and not collection_started and \
            geometry is not None and not hw_failed and not cfg_failed and \
            not unsupported_geometry and summary["rc"] != -82:
        raise _err("geometry failure must preserve its real config rc",
                   lines[-1])
    if read_errors and summary["rc"] != -82:
        raise _err("non-OK read evidence requires summary rc=-82", lines[-1])
    if summary["rc"] == -82 and read_errors == 0 and geometry is not None and \
            not hw_failed and not collection_started:
        raise _err("read failure rc requires non-OK read evidence", lines[-1])

    success = summary["rc"] == 0
    if success:
        if unbound or geometry is None or hw_failed or cfg_failed:
            raise _err("success requires bound HW_CONFIG geometry", lines[-1])
        for key in ("controller_base", "drv_window_base", "drv_id",
                    "tcs_offset", "wait_mask"):
            _eq(geometry, key, STOCK[key], lines[-1])
        if geometry["total_tcs"] != 8 or \
                not 8 <= geometry["max_tcs"] <= 16 or \
                geometry["max_tcs"] < geometry["total_tcs"]:
            raise _err("stage40 success requires total=8 and valid max>=8",
                       lines[-1])
        if counts["tcs"] != 8 or len(tcs_keys) != 8 or set(tcs_keys) != set(range(8)):
            raise _err("success requires eight distinct TCS records", lines[-1])
        if counts["cmd"] != 128 or len(cmd_keys) != 128:
            raise _err("success requires 128 distinct CMD records", lines[-1])
        for tcs in range(8):
            cmds = cmds_by_tcs.get(tcs, [])
            if len(cmds) != 16 or {c["slot"] for c in cmds} != set(range(16)):
                raise _err(f"TCS{tcs} requires 16 distinct CMD slots", lines[-1])

    # Recompute both masks from the actual sixteen CMD_STATUS records. Valid
    # masks require all four TCS status reads and every CMD status read to be
    # OK; partial/failed groups must carry zero invalid masks.
    for tcs_rec in by_kind["tcs"]:
        cmds = cmds_by_tcs.get(tcs_rec["tcs"], [])
        all_status_ok = len(cmds) == 16 and all(
            c["cmd_status_read"] == READ_OK for c in cmds)
        tcs_status_ok = all(tcs_rec[k] == READ_OK for k in
                            ("control_status", "status_status",
                             "enabled_status", "wait_status"))
        complete = ok = 0
        for cmd in cmds:
            if cmd["cmd_status_read"] == READ_OK:
                if cmd["cmd_status"] & (1 << 16):
                    complete |= 1 << cmd["slot"]
                if cmd["cmd_status"] & 1:
                    ok |= 1 << cmd["slot"]
        if not tcs_rec["masks_valid"]:
            if tcs_rec["complete_mask"] or tcs_rec["cmd_status_ok_mask"]:
                raise _err("invalid masks must be zero when masks_valid=0",
                           lines[-1])
        elif not all_status_ok or not tcs_status_ok:
            raise _err("masks_valid=1 with incomplete/failed reads", lines[-1])
        elif tcs_rec["complete_mask"] != complete or \
                tcs_rec["cmd_status_ok_mask"] != ok:
            raise _err("TCS masks do not match CMD_STATUS records", lines[-1])

    if success:
        for tcs_rec in by_kind["tcs"]:
            if not tcs_rec["masks_valid"]:
                raise _err("success requires valid masks", lines[-1])
        if last_seq != 145:
            raise _err("successful stock run must have 145 records", lines[-1])
    else:
        # Failure logs may be truncated at any actual TCS/CMD boundary, but
        # their fixed prefix and final summary cannot disappear.
        expected_min = 8 + (1 if geometry is not None else 0)
        if last_seq < expected_min:
            raise _err("truncated mandatory prefix/summary", lines[-1])
        if geometry is not None and not (hw_failed or cfg_failed) and \
                summary["rc"] not in (-82, -80, -81):
            raise _err("unsupported collection failure rc", lines[-1])

    return {"session": session, "sequence": last_seq, "counts": counts,
            "read_errors": read_errors, "success": success,
            "profile": ("unbound-early" if unbound else
                        "pre-geometry" if geometry is None else
                        "hw-config" if hw_failed else
                        "geometry" if cfg_failed or unsupported_geometry
                        else "collection"),
            "summary": summary}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("log", type=Path)
    parser.add_argument("--allow-read-errors", action="store_true")
    args = parser.parse_args(argv)
    try:
        result = parse_log(args.log.read_text(errors="replace"),
                           args.allow_read_errors)
    except (OSError, ParseError, TypeError, KeyError, ValueError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    print(json.dumps({"ok": True, **result}, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
