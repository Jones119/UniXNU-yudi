#!/usr/bin/env python3
"""Insert or revert the stage31 XNU wiring block on an already-modified tree.

Path selection (both are documented in patches/xnu-ipados18/series):

* Clean tree / reviewable reference: apply
  patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch with `git apply`.
  That patch carries the stage31 *and* stage32 entries and depends on the
  original hunk context.
* Local candidate tree that already carries unrelated edits (for example a
  `yudi_aks_run` block) or that must not wire stage32: use this script. It
  inserts only the stage31 block immediately before the unique
  `load_init_program(p);` anchor, does not touch or require the patch context,
  and never inserts, declares or calls a stage32 entry.

The inserted block is opt-in (`yudi-gmu31-xnu` must parse as exactly 1), makes a
single stage31 call per boot, keeps any failure retained without retry, and
performs no MMIO/HFI/CM3 register access itself.

Operations are fail-closed: the anchor must appear exactly once, any existing
stage31 marker refuses a second apply, --check never writes, and --revert only
removes the exact block previously inserted so the file returns byte-identical.
Because the block is inserted directly before the anchor, revert it before
reverting a stage40 block that was applied later (LIFO order).

Usage:
  python3 scripts/yudi-gpu/apply-stage31-wiring.py --file PATH/bsd_init.c
  python3 scripts/yudi-gpu/apply-stage31-wiring.py --file PATH/bsd_init.c --check
  python3 scripts/yudi-gpu/apply-stage31-wiring.py --file PATH/bsd_init.c --revert
  python3 scripts/yudi-gpu/apply-stage31-wiring.py --file PATH/bsd_init.c --revert --check
"""
from __future__ import annotations

import argparse
import os
import sys
import tempfile
from pathlib import Path

ANCHOR = "load_init_program(p);"
ANCHOR_BYTES = ANCHOR.encode("ascii")
STAGE31_MARKERS = (
    # Log prefix used by every line the inserted block prints.
    b"yudi-gmu31:",
    b"yudi-gmu31-xnu",
    b"yudi_gmu31_xnu_stage31",
    # Present only when the full stage31+32 patch (or any stage32 wiring) was
    # applied; the candidate path must stay stage31-only.
    b"yudi_gmu31_xnu_stage32",
)

# Exact addition block inserted before the anchor. Stage31 only: no stage32
# entry declaration, no stage32 call. Ends with a blank line before the
# preserved load_init_program(p); anchor line.
STAGE31_BLOCK = (
    "\t/* Stage 6 candidate wiring: opt-in stage31 entry after platform init.\n"
    "\t * Only the stage31 board-archive entry is called; stage32 stays unwired\n"
    "\t * and unreachable.  This hook performs no MMIO, no HFI ring access and\n"
    "\t * no CM3 reset write of its own: it hands control to the board archive,\n"
    "\t * which drives the S0 gate exactly once (a single CM3 release attempt,\n"
    "\t * then the FW_INIT_RESULT wait inside that same call).  Every nonzero\n"
    "\t * result is retained for the boot and never retried; release_ready()\n"
    "\t * stays 0 in production, so stage31_release_eligible remains 0. */\n"
    "#if defined(__arm64__)\n"
    "\t{\n"
    "\t\tint yudi_gmu31_optin = 0;\n"
    "\t\tif (PE_parse_boot_argn(\"yudi-gmu31-xnu\", &yudi_gmu31_optin,\n"
    "\t\t    sizeof(yudi_gmu31_optin)) && yudi_gmu31_optin == 1) {\n"
    "\t\t\textern int yudi_gmu31_xnu_stage31(void)\n"
    "\t\t\t    __attribute__((weak_import));\n"
    "\t\t\tstatic unsigned yudi_gmu31_attempted;\n"
    "\t\t\tstatic unsigned yudi_gmu31_retained;\n"
    "\n"
    "\t\t\tif (yudi_gmu31_attempted || yudi_gmu31_retained) {\n"
    "\t\t\t\tprintf(\"yudi-gmu31: one-shot already attempted=%u retained=%u\\n\",\n"
    "\t\t\t\t    yudi_gmu31_attempted, yudi_gmu31_retained);\n"
    "\t\t\t} else {\n"
    "\t\t\t\tyudi_gmu31_attempted = 1u;\n"
    "\t\t\t\tif (!yudi_gmu31_xnu_stage31) {\n"
    "\t\t\t\t\tyudi_gmu31_retained = 1u;\n"
    "\t\t\t\t\tprintf(\"yudi-gmu31: stage31 entry absent; retained=1 stage32=unwired\\n\");\n"
    "\t\t\t\t} else {\n"
    "\t\t\t\t\tint rc31 = yudi_gmu31_xnu_stage31();\n"
    "\t\t\t\t\tif (rc31 != 0) {\n"
    "\t\t\t\t\t\tyudi_gmu31_retained = 1u;\n"
    "\t\t\t\t\t\tprintf(\"yudi-gmu31: stage31 rc=%d retained=1 stage32=unwired\\n\", rc31);\n"
    "\t\t\t\t\t} else {\n"
    "\t\t\t\t\t\tprintf(\"yudi-gmu31: stage31 rc=0 stage32=unwired stage31_release_eligible=0\\n\");\n"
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
    return STAGE31_BLOCK.replace("\n", newline).encode("utf-8")


def _anchor_offsets(data: bytes) -> list[int]:
    offsets = []
    position = 0
    for line in data.splitlines(keepends=True):
        if line.rstrip(b"\r\n").strip() == ANCHOR_BYTES:
            offsets.append(position)
        position += len(line)
    return offsets


def _existing_markers(data: bytes) -> list[str]:
    return [marker.decode("ascii") for marker in STAGE31_MARKERS
            if marker in data]


def apply_block(path: Path, check: bool) -> int:
    data = _read(path)
    markers = _existing_markers(data)
    if markers:
        raise WiringError(
            "existing stage31 marker(s) present: " + ", ".join(markers)
            + "; refusing duplicate apply (stage32 wiring is not part of this "
              "candidate path)"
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
        print(f"apply check: OK (would insert stage31 block at byte {anchor_offset})")
        return 0
    _write_atomic(path, updated)
    print(f"apply: inserted stage31 block at byte {anchor_offset}")
    return 0


def _locate_exact_block(data: bytes) -> tuple[int, int, bytes] | None:
    matches = []
    for newline in (b"\n", b"\r\n"):
        block = STAGE31_BLOCK.replace("\n", newline.decode("ascii")).encode("utf-8")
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
            f"stage31 block appears {len(matches)} times; refusing ambiguous revert"
        )
    return matches[0]


def revert_block(path: Path, check: bool) -> int:
    data = _read(path)
    located = _locate_exact_block(data)
    if located is None:
        markers = _existing_markers(data)
        if markers:
            raise WiringError(
                "stage31 marker present but inserted block is incomplete or "
                "unrecognized; refusing revert: " + ", ".join(markers)
            )
        raise WiringError("stage31 block is not applied; nothing to revert")
    start, end, block = located
    # Any marker outside the exact block means a partial/duplicate edit.
    remaining = data[:start] + data[end:]
    if any(marker in remaining for marker in STAGE31_MARKERS):
        raise WiringError(
            "stage31 marker(s) remain outside the inserted block; "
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
            "revert rejected: stage31 block is not immediately before the "
            "unique load_init_program(p) anchor (revert later blocks first)"
        )
    if check:
        print(f"revert check: OK (would remove stage31 block at byte {start})")
        return 0
    _write_atomic(path, remaining)
    print(f"revert: removed stage31 block at byte {start}")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--file", required=True, type=Path,
                        help="path to bsd/kern/bsd_init.c")
    parser.add_argument("--check", action="store_true",
                        help="validate only; do not modify the file")
    parser.add_argument("--revert", action="store_true",
                        help="remove the stage31 block inserted by this script")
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
