#!/usr/bin/env python3
"""Insert or revert the stage32 (HFI INIT + matching ACK) XNU wiring block.

This is a standalone helper for local candidate trees and is the stage32
counterpart of apply-stage31-wiring.py. It inserts only the stage32 block
immediately before the unique `load_init_program(p);` anchor in bsd_init.c and
never inserts the stage31 or stage40 blocks.

Path selection (documented in patches/xnu-ipados18/series):

* Clean tree / reviewable reference: apply
  patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch with `git apply`.
  That patch carries the stage31 *and* stage32 entries.
* Local candidate tree: apply stage31 first with apply-stage31-wiring.py, then
  this script. It requires the exact stage31 block to sit immediately before
  the same anchor, refuses a tree that already carries stage32 wiring (for
  example the patch), and refuses to run next to any other stage32 insertion.

The inserted block is opt-in (`yudi-gmu31-xnu` must parse as exactly 1), makes
a single stage32 call per boot and keeps any failure retained without retry.
It performs no MMIO, no HFI ring access and no SMMU/CP/ZAP step of its own: it
calls the board archive, which itself refuses stage32 with ERR_ORDER (-6) until
stage31 returned 0 in the same boot, requires the same session and stage31
digest, and requires the yudi_gmu31_hfi_prep() queue/firmware check to pass.

Operations are fail-closed: the anchor must appear exactly once, an existing
stage32 marker refuses a second apply, --check never writes, and --revert only
removes the exact block previously inserted so the file returns byte-identical.
Because the block is inserted directly before the anchor, apply stage40, then
stage31, then stage32, and revert in the opposite order (LIFO).

Usage:
  python3 scripts/yudi-gpu/apply-stage32-wiring.py --file PATH/bsd_init.c
  python3 scripts/yudi-gpu/apply-stage32-wiring.py --file PATH/bsd_init.c --check
  python3 scripts/yudi-gpu/apply-stage32-wiring.py --file PATH/bsd_init.c --revert
  python3 scripts/yudi-gpu/apply-stage32-wiring.py --file PATH/bsd_init.c --revert --check
"""
from __future__ import annotations

import argparse
import importlib.util
import os
import sys
import tempfile
from pathlib import Path

ANCHOR = "load_init_program(p);"
ANCHOR_BYTES = ANCHOR.encode("ascii")
STAGE32_MARKERS = (
    b"yudi_gmu32_optin",
    b"yudi-gmu31: stage32",
    b"yudi_gmu31_xnu_stage32",
)

# Exact addition block inserted before the anchor. Stage32 only: no stage31
# entry declaration or call, no stage40 code.
STAGE32_BLOCK = (
    "\t/* Stage 7 candidate wiring: opt-in stage32 HFI INIT + ACK entry.\n"
    "\t * Entered only when yudi-gmu31-xnu=1 and the board archive already\n"
    "\t * completed stage31 with rc=0 in this boot: the archive returns\n"
    "\t * ERR_ORDER(-6) before stage31, requires the same session and stage31\n"
    "\t * digest, and validates the HFI queue/firmware snapshot before HFI\n"
    "\t * INIT.  Every failure is retained and never retried.  This hook does\n"
    "\t * no MMIO, no HFI ring access and no SMMU/CP/ZAP step. */\n"
    "#if defined(__arm64__)\n"
    "\t{\n"
    "\t\tint yudi_gmu32_optin = 0;\n"
    "\t\tif (PE_parse_boot_argn(\"yudi-gmu31-xnu\", &yudi_gmu32_optin,\n"
    "\t\t    sizeof(yudi_gmu32_optin)) && yudi_gmu32_optin == 1) {\n"
    "\t\t\textern int yudi_gmu31_xnu_stage32(void)\n"
    "\t\t\t    __attribute__((weak_import));\n"
    "\t\t\tstatic unsigned yudi_gmu32_attempted;\n"
    "\t\t\tstatic unsigned yudi_gmu32_retained;\n"
    "\n"
    "\t\t\tif (yudi_gmu32_attempted || yudi_gmu32_retained) {\n"
    "\t\t\t\tprintf(\"yudi-gmu31: stage32 one-shot already attempted=%u retained=%u\\n\",\n"
    "\t\t\t\t    yudi_gmu32_attempted, yudi_gmu32_retained);\n"
    "\t\t\t} else {\n"
    "\t\t\t\tyudi_gmu32_attempted = 1u;\n"
    "\t\t\t\tif (!yudi_gmu31_xnu_stage32) {\n"
    "\t\t\t\t\tyudi_gmu32_retained = 1u;\n"
    "\t\t\t\t\tprintf(\"yudi-gmu31: stage32 entry absent; retained=1\\n\");\n"
    "\t\t\t\t} else {\n"
    "\t\t\t\t\tint rc32 = yudi_gmu31_xnu_stage32();\n"
    "\t\t\t\t\tif (rc32 != 0) {\n"
    "\t\t\t\t\t\tyudi_gmu32_retained = 1u;\n"
    "\t\t\t\t\t\tprintf(\"yudi-gmu31: stage32 rc=%d retained=1 stage31_required=1\\n\", rc32);\n"
    "\t\t\t\t\t} else {\n"
    "\t\t\t\t\t\tprintf(\"yudi-gmu31: stage32 rc=0 hfi_init=1 ack_matched=1 smmu_cp_zap=0 stage31_release_eligible=0\\n\");\n"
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
    return STAGE32_BLOCK.replace("\n", newline).encode("utf-8")


def _anchor_offsets(data: bytes) -> list[int]:
    offsets = []
    position = 0
    for line in data.splitlines(keepends=True):
        if line.rstrip(b"\r\n").strip() == ANCHOR_BYTES:
            offsets.append(position)
        position += len(line)
    return offsets


def _existing_markers(data: bytes) -> list[str]:
    return [marker.decode("ascii") for marker in STAGE32_MARKERS
            if marker in data]


def _stage31_block_span(data: bytes) -> tuple[int, int] | None:
    """Locate exactly one *inserted* stage31 block in data.

    A comment that merely names the stage31 entry must not satisfy the
    prerequisite, so this compares the exact block text emitted by
    apply-stage31-wiring.py rather than a substring marker.
    """
    stage31_path = Path(__file__).with_name("apply-stage31-wiring.py")
    try:
        spec = importlib.util.spec_from_file_location(
            "_yudi_apply_stage31_wiring", stage31_path)
        if spec is None or spec.loader is None:
            raise WiringError(f"cannot load {stage31_path}")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
    except (OSError, AttributeError) as exc:
        raise WiringError(f"cannot load {stage31_path}: {exc}") from exc
    matches: list[tuple[int, int]] = []
    for newline in (b"\n", b"\r\n"):
        block = module.STAGE31_BLOCK.replace(
            "\n", newline.decode("ascii")).encode("utf-8")
        start = 0
        while True:
            index = data.find(block, start)
            if index < 0:
                break
            matches.append((index, index + len(block)))
            start = index + 1
    if len(matches) != 1:
        return None
    return matches[0]


def apply_block(path: Path, check: bool) -> int:
    data = _read(path)
    markers = _existing_markers(data)
    if markers:
        raise WiringError(
            "existing stage32 marker(s) present: " + ", ".join(markers)
            + "; refusing duplicate apply (the stage31/32 patch and this "
              "script are mutually exclusive)"
        )
    anchors = _anchor_offsets(data)
    if len(anchors) != 1:
        raise WiringError(
            f"anchor {ANCHOR!r} must appear exactly once, found {len(anchors)}"
        )
    stage31 = _stage31_block_span(data)
    if stage31 is None or stage31[1] != anchors[0]:
        raise WiringError(
            "stage31 block is not applied immediately before the unique "
            "load_init_program(p) anchor; apply stage40 first, then stage31, "
            "then this script (a comment that only names the stage31 entry "
            "does not count)"
        )
    block = _encoded_block(data)
    anchor_offset = anchors[0]
    updated = data[:anchor_offset] + block + data[anchor_offset:]
    if check:
        print(f"apply check: OK (would insert stage32 block at byte {anchor_offset})")
        return 0
    _write_atomic(path, updated)
    print(f"apply: inserted stage32 block at byte {anchor_offset}")
    return 0


def _locate_exact_block(data: bytes) -> tuple[int, int, bytes] | None:
    matches = []
    for newline in (b"\n", b"\r\n"):
        block = STAGE32_BLOCK.replace("\n", newline.decode("ascii")).encode("utf-8")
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
            f"stage32 block appears {len(matches)} times; refusing ambiguous revert"
        )
    return matches[0]


def revert_block(path: Path, check: bool) -> int:
    data = _read(path)
    located = _locate_exact_block(data)
    if located is None:
        markers = _existing_markers(data)
        if markers:
            raise WiringError(
                "stage32 marker present but inserted block is incomplete or "
                "unrecognized; refusing revert: " + ", ".join(markers)
            )
        raise WiringError("stage32 block is not applied; nothing to revert")
    start, end, block = located
    remaining = data[:start] + data[end:]
    if any(marker in remaining for marker in STAGE32_MARKERS):
        raise WiringError(
            "stage32 marker(s) remain outside the inserted block; "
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
            "revert rejected: stage32 block is not immediately before the "
            "unique load_init_program(p) anchor (revert later blocks first)"
        )
    if check:
        print(f"revert check: OK (would remove stage32 block at byte {start})")
        return 0
    _write_atomic(path, remaining)
    print(f"revert: removed stage32 block at byte {start}")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--file", required=True, type=Path,
                        help="path to bsd/kern/bsd_init.c")
    parser.add_argument("--check", action="store_true",
                        help="validate only; do not modify the file")
    parser.add_argument("--revert", action="store_true",
                        help="remove the stage32 block inserted by this script")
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
