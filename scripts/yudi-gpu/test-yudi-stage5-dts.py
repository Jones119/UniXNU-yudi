#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Structural checks for the stage5 GPU/GMU ADT nodes in dts/yudi.dts.

The pinned sm8475.dtsi and dtc are not available in this sandbox, so this is a
text-level check, not a device-tree compile: dtc is reported NOT_RUN. Every
value is cross-checked against scripts/data/yudi-gpu-hardware-profile.json,
which records this tablet's decoded stock FDT (not an XNU runtime measurement).
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DTS = ROOT / "dts/yudi.dts"
PROFILE = ROOT / "scripts/data/yudi-gpu-hardware-profile.json"

NODE_RE = re.compile(r"([A-Za-z0-9_,.+:-]+)@([0-9a-fA-F]+)\s*\{([^}]*)\}")
ADT_RE = re.compile(r'unixnu,adt-name\s*=\s*"([^"]+)"')
REG_RE = re.compile(r"reg\s*=\s*<([^>]*)>")
STRINGS_RE = re.compile(
    r"([A-Za-z0-9_,.-]+)\s*=\s*((?:\s*,?\s*\"[^\"]*\")+)\s*;")
INTERRUPTS_RE = re.compile(r"interrupts\s*=\s*(<[^;]*>)\s*;")
CELL_RE = re.compile(r"<([^>]*)>")

EXPECTED_ADT_NAMES = {
    "rsc-apps",
    "cmd-db",
    "gpu",
    "gpu-rscc",
    "gmu",
    "gmu-pdc",
    "gmu-ao",
}

CLOCK_ORDER = ["gmu_clk", "cxo_clk", "axi_clk", "memnoc_clk",
               "ahb_clk", "hub_clk", "apb_pclk"]
POWER_ORDER = ["vddcx", "vdd"]


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    raise SystemExit(1)


def numbers(text: str) -> list[int]:
    return [int(token, 0) for token in text.replace(",", " ").split()]


def node_windows(body: str) -> tuple[int, int]:
    match = REG_RE.search(body)
    if not match:
        fail(f"node without reg: {body.strip()[:40]}")
    cells = numbers(match.group(1))
    if len(cells) != 4:
        fail(f"reg must use #address-cells=2/#size-cells=2: {match.group(1)}")
    base = (cells[0] << 32) | cells[1]
    size = (cells[2] << 32) | cells[3]
    return base, size


def node_interrupts(body: str) -> list[int]:
    """Returns the SPI numbers in order, rejecting a non-SPI cell 0."""
    match = INTERRUPTS_RE.search(body)
    if not match:
        return []
    spis = []
    for cell in CELL_RE.findall(match.group(1)):
        cells = numbers(cell)
        if len(cells) == 4:
            if cells[0] != 0 or cells[3] != 0:
                fail(f"interrupt type/flags cells are not SPI: {cell}")
            spis.append(cells[1])
        elif len(cells) == 3:
            if cells[0] != 0:
                fail(f"interrupt type is not SPI: {cell}")
            spis.append(cells[1])
        elif len(cells) == 1:
            spis.append(cells[0])
        else:
            fail(f"unsupported interrupt cell count: {cell}")
    return spis


def node_strings(body: str, property_name: str) -> list[str]:
    for name, value in STRINGS_RE.findall(body):
        if name == property_name:
            return re.findall(r'"([^"]*)"', value)
    return []


def main() -> int:
    text = DTS.read_text(encoding="utf-8")
    profile = json.loads(PROFILE.read_text(encoding="utf-8"))
    proprietary = (ROOT / "proprietary-files.txt").read_text(encoding="utf-8")

    if text.count("{") != text.count("}"):
        fail("unbalanced braces in dts/yudi.dts")

    nodes = {}
    for name, unit, body in NODE_RE.findall(text):
        adt = ADT_RE.search(body)
        if not adt:
            continue
        adt_name = adt.group(1)
        if adt_name in nodes:
            fail(f"duplicate unixnu,adt-name {adt_name}")
        nodes[adt_name] = (name, int(unit, 16), body)

    if set(nodes) != EXPECTED_ADT_NAMES:
        fail(f"unexpected ADT name set: {sorted(nodes)} "
             f"(want {sorted(EXPECTED_ADT_NAMES)})")

    for adt_name in ("gpu", "gpu-rscc", "gmu", "gmu-pdc", "gmu-ao"):
        if text.count(f'unixnu,adt-name = "{adt_name}"') != 1:
            fail(f"{adt_name} must appear exactly once")

    gpu = profile["gpu"]
    gmu = profile["gmu"]
    expected = {
        "gpu": ((int(gpu["windows"]["kgsl_3d0_reg_memory"]["base"], 16),
                 gpu["windows"]["kgsl_3d0_reg_memory"]["size"]),
                [gpu["interrupts"]["kgsl_3d0_irq"]]),
        "gpu-rscc": ((int(gpu["windows"]["rscc"]["base"], 16),
                      gpu["windows"]["rscc"]["size"]), []),
        "gmu": ((int(gmu["windows"]["gmu"]["base"], 16),
                 gmu["windows"]["gmu"]["size"]),
                [gmu["interrupts"]["hfi"], gmu["interrupts"]["gmu"]]),
        "gmu-pdc": ((int(gmu["windows"]["gmu_pdc"]["base"], 16),
                     gmu["windows"]["gmu_pdc"]["size"]), []),
        "gmu-ao": ((int(gmu["windows"]["gmu_ao_blk_dec0"]["base"], 16),
                    gmu["windows"]["gmu_ao_blk_dec0"]["size"]), []),
    }

    for adt_name, (window, spis) in expected.items():
        name, unit, body = nodes[adt_name]
        if unit != window[0]:
            fail(f"{adt_name} unit address 0x{unit:x} != 0x{window[0]:x}")
        base, size = node_windows(body)
        if (base, size) != window:
            fail(f"{adt_name} reg 0x{base:x}+0x{size:x} != "
                 f"0x{window[0]:x}+0x{window[1]:x}")
        got = node_interrupts(body)
        if got != spis:
            fail(f"{adt_name} interrupts {got} != {spis}")
        names = node_strings(body, "interrupt-names")
        if names and len(names) != len(spis):
            fail(f"{adt_name} interrupt-names {names} do not cover {spis}")

    gmu_body = nodes["gmu"][2]
    firmware = node_strings(gmu_body, "firmware-name")
    if firmware != ["gmu_gen70000.bin"]:
        fail(f"gmu firmware-name {firmware}")
    if "gmu_gen70000.bin" not in proprietary:
        fail("firmware name is not pinned in proprietary-files.txt")

    clocks = node_strings(gmu_body, "unixnu,clock-names")
    if clocks != CLOCK_ORDER:
        fail(f"clock names {clocks} != {CLOCK_ORDER}")
    if set(clocks) != set(gmu["clocks"]):
        fail("clock names differ from the decoded FDT profile")
    power = node_strings(gmu_body, "unixnu,power-domain-names")
    if power != POWER_ORDER:
        fail(f"power names {power} != {POWER_ORDER}")
    if set(power) != set(gmu["regulators"]):
        fail("power names differ from the decoded FDT profile")

    if re.search(r"\bditing\b", text, re.IGNORECASE):
        fail("diting-derived value leaked into dts/yudi.dts")

    print("stage5 DTS structural check: PASS "
          "(5 descriptor nodes, values match the decoded stock FDT profile)")
    print("NOT_RUN: dtc compile against sm8475.dtsi (dtc/include tree "
          "unavailable in this sandbox)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
