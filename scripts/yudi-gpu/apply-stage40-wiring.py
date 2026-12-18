#!/usr/bin/env python3
"""Insert or revert the stage40 read-only census XNU wiring block.

This is a standalone insertion helper for local candidate trees. It inserts
only the stage40 block from
patches/xnu-ipados18/yudi-stage40-census-wiring.patch, immediately before the
unique `load_init_program(p);` anchor in bsd_init.c. It does not insert any
stage31/stage32 code and does not depend on preceding context such as
`yudi_aks_run`.

Operations are fail-closed: the anchor must appear exactly once, an existing
stage40 marker refuses a second apply, --check never writes, and --revert only
removes the exact block previously inserted so the file returns byte-identical.

Usage:
  python3 scripts/yudi-gpu/apply-stage40-wiring.py --file PATH/bsd_init.c
  python3 scripts/yudi-gpu/apply-stage40-wiring.py --file PATH/bsd_init.c --check
  python3 scripts/yudi-gpu/apply-stage40-wiring.py --file PATH/bsd_init.c --revert
  python3 scripts/yudi-gpu/apply-stage40-wiring.py --file PATH/bsd_init.c --revert --check
"""
from __future__ import annotations

import argparse
import os
import sys
import tempfile
from pathlib import Path

ANCHOR = "load_init_program(p);"
ANCHOR_BYTES = ANCHOR.encode("ascii")
STAGE40_MARKERS = (
    b"yudi-stage40-census",
    b"yudi_stage40_xnu_census",
)

# Exact addition block from yudi-stage40-census-wiring.patch (stage40 only;
# no stage31/stage32 entry or symbols). Ends with a blank line before the
# preserved load_init_program(p); anchor line.
STAGE40_BLOCK = (
    "\t/* Stage C wiring: opt-in stage40 read-only census entry after platform\n"
    "\t * init.  This hook performs no MMIO and does not enable stage31 or\n"
    "\t * stage32; the board archive checks boot-arg yudi-stage40-census=1 again\n"
    "\t * and fails closed unless the XNU platform provider is linked.  The\n"
    "\t * census path is read-only, refuses writes with BLOCKED and never\n"
    "\t * changes eligibility or release_ready(). */\n"
    "#if defined(__arm64__)\n"
    "\t{\n"
    "\t\tint yudi_stage40_optin = 0;\n"
    "\t\tif (PE_parse_boot_argn(\"yudi-stage40-census\", &yudi_stage40_optin,\n"
    "\t\t    sizeof(yudi_stage40_optin)) && yudi_stage40_optin == 1) {\n"
    "\t\t\textern int yudi_stage40_xnu_census(void)\n"
    "\t\t\t    __attribute__((weak_import));\n"
    "\t\t\tstatic unsigned yudi_stage40_attempted;\n"
    "\t\t\tstatic unsigned yudi_stage40_retained;\n"
    "\n"
    "\t\t\tif (yudi_stage40_attempted || yudi_stage40_retained) {\n"
    "\t\t\t\tprintf(\"yudi-stage40: one-shot already attempted=%u retained=%u\\n\",\n"
    "\t\t\t\t    yudi_stage40_attempted, yudi_stage40_retained);\n"
    "\t\t\t} else {\n"
    "\t\t\t\tyudi_stage40_attempted = 1u;\n"
    "\t\t\t\tif (!yudi_stage40_xnu_census) {\n"
    "\t\t\t\t\tyudi_stage40_retained = 1u;\n"
    "\t\t\t\t\tprintf(\"yudi-stage40: entry absent; retained=1\\n\");\n"
    "\t\t\t\t} else {\n"
    "\t\t\t\t\tint rc40 = yudi_stage40_xnu_census();\n"
    "\t\t\t\t\tif (rc40 != 0) {\n"
    "\t\t\t\t\t\tyudi_stage40_retained = 1u;\n"
    "\t\t\t\t\t\tprintf(\"yudi-stage40: census rc=%d retained=1\\n\", rc40);\n"
    "\t\t\t\t\t} else {\n"
    "\t\t\t\t\t\tprintf(\"yudi-stage40: census rc=0 read_only=1 stage31_eligible=0\\n\");\n"
    "\t\t\t\t\t}\n"
    "\t\t\t\t}\n"
    "\t\t\t}\n"
    "\t\t}\n"
    "\t}\n"
    "#endif\n"
    "\n"
)


class WiringError(Exception):
    pass


def _read(path: Path) -> bytes:
    try:
        return path.read_bytes()
    except OSError as exc:
        raise WiringError(f"cannot read {path}: {exc}") from exc


def _write_atomic(path: Path, data: bytes) -> None:
    temporary: Path | None = None
    try:
        mode = path.stat().st_mode
        with tempfile.NamedTemporaryFile(
            dir=str(path.parent), prefix=f".{path.name}.", suffix=".tmp",
            delete=False,
        ) as handle:
            temporary = Path(handle.name)
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.chmod(temporary, mode)
        os.replace(temporary, path)
    except OSError as exc:
        if temporary is not None:
            try:
                temporary.unlink(missing_ok=True)
            except OSError:
                pass
        raise WiringError(f"cannot write {path}: {exc}") from exc


def _newline_for(data: bytes) -> bytes:
    return b"\r\n" if b"\r\n" in data else b"\n"


def _encoded_block(data: bytes) -> bytes:
    newline = _newline_for(data).decode("ascii")
    return STAGE40_BLOCK.replace("\n", newline).encode("utf-8")


def _anchor_offsets(data: bytes) -> list[int]:
    offsets = []
    position = 0
    for line in data.splitlines(keepends=True):
        if line.rstrip(b"\r\n").strip() == ANCHOR_BYTES:
            offsets.append(position)
        position += len(line)
    return offsets


def _existing_markers(data: bytes) -> list[str]:
    return [marker.decode("ascii") for marker in STAGE40_MARKERS
            if marker in data]


def apply_block(path: Path, check: bool) -> int:
    data = _read(path)
    markers = _existing_markers(data)
    if markers:
        raise WiringError(
            "existing stage40 marker(s) present: " + ", ".join(markers)
            + "; refusing duplicate apply"
        )
    anchors = _anchor_offsets(data)
    if len(anchors) != 1:
        raise WiringError(
            f"anchor {ANCHOR!r} must appear exactly once, found {len(anchors)}"
        )
    block = _encoded_block(data)
    anchor_offset = anchors[0]
    updated = data[:anchor_offset] + block + data[anchor_offset:]
    if check:
        print(f"apply check: OK (would insert stage40 block at byte {anchor_offset})")
        return 0
    _write_atomic(path, updated)
    print(f"apply: inserted stage40 block at byte {anchor_offset}")
    return 0


def _locate_exact_block(data: bytes) -> tuple[int, int, bytes] | None:
    matches = []
    for newline in (b"\n", b"\r\n"):
        block = STAGE40_BLOCK.replace("\n", newline.decode("ascii")).encode("utf-8")
        start = 0
        while True:
            index = data.find(block, start)
            if index < 0:
                break
            matches.append((index, index + len(block), block))
            start = index + 1
    if not matches:
        return None
    if len(matches) > 1:
        raise WiringError(
            f"stage40 block appears {len(matches)} times; refusing ambiguous revert"
        )
    return matches[0]


def revert_block(path: Path, check: bool) -> int:
    data = _read(path)
    located = _locate_exact_block(data)
    if located is None:
        markers = _existing_markers(data)
        if markers:
            raise WiringError(
                "stage40 marker present but inserted block is incomplete or "
                "unrecognized; refusing revert: " + ", ".join(markers)
            )
        raise WiringError("stage40 block is not applied; nothing to revert")
    start, end, block = located
    # Any marker outside the exact block means a partial/duplicate edit.
    remaining = data[:start] + data[end:]
    if any(marker in remaining for marker in STAGE40_MARKERS):
        raise WiringError(
            "stage40 marker(s) remain outside the inserted block; "
            "block is incomplete or duplicated"
        )
    anchors = _anchor_offsets(remaining)
    if len(anchors) != 1:
        raise WiringError(
            f"anchor {ANCHOR!r} must appear exactly once after revert, "
            f"found {len(anchors)}"
        )
    if anchors[0] != start:
        raise WiringError(
            "revert rejected: stage40 block is not immediately before the "
            "unique load_init_program(p) anchor"
        )
    if check:
        print(f"revert check: OK (would remove stage40 block at byte {start})")
        return 0
    _write_atomic(path, remaining)
    print(f"revert: removed stage40 block at byte {start}")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--file", required=True, type=Path,
                        help="path to bsd/kern/bsd_init.c")
    parser.add_argument("--check", action="store_true",
                        help="validate only; do not modify the file")
    parser.add_argument("--revert", action="store_true",
                        help="remove the stage40 block inserted by this script")
    args = parser.parse_args(argv)
    try:
        if args.revert:
            return revert_block(args.file, args.check)
        return apply_block(args.file, args.check)
    except WiringError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
