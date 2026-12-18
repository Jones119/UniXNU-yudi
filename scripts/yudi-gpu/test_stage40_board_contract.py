#!/usr/bin/env python3
"""Offline contract checks for the stage40 read-only census board registration.

Checks source invariants (no hardcoded board addresses, no write path, no
stage31/32 reachability from stage40 code) and dry-runs the XNU wiring patch
against a synthetic bsd_init.c fixture. Does not touch a device or real XNU.
"""
from __future__ import annotations

import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
GPU = HERE

STAGE40_PRODUCTION = [
    "yudi_stage40_platform.h",
    "yudi_stage40_platform.c",
    "yudi_stage40_mmio.h",
    "yudi_stage40_mmio.c",
    "yudi_stage40_board_archive.h",
    "yudi_stage40_board_archive.c",
    "yudi_stage40_census_adapter.h",
    "yudi_stage40_census_adapter.c",
    "yudi_stage40_platform_xnu.cpp",
    "yudi_icc_census_jsonl.h",
    "yudi_icc_census_jsonl.c",
]

FORBIDDEN_ADDRESS = re.compile(
    r"0x(?:17a00000|17a10000|17a20000|17a30000|af20000|80860000|d00)\b",
    re.IGNORECASE,
)
STAGE31_SYMBOLS = re.compile(
    r"yudi_gmu31|yudi_gmu_start|CM3_SYSRESET|HFI_CTRL_INIT|stage31|stage32",
    re.IGNORECASE,
)


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def check_sources() -> None:
    for name in STAGE40_PRODUCTION:
        path = GPU / name
        assert path.is_file(), f"missing stage40 source {name}"
        text = path.read_text(encoding="utf-8")
        code = strip_comments(text)
        assert not FORBIDDEN_ADDRESS.search(text), (
            f"hardcoded board address in {name}: "
            f"{FORBIDDEN_ADDRESS.search(text).group(0)}"
        )
        if name in ("yudi_stage40_platform.c", "yudi_stage40_mmio.c",
                    "yudi_stage40_board_archive.c",
                    "yudi_stage40_census_adapter.c",
                    "yudi_stage40_platform_xnu.cpp"):
            assert not STAGE31_SYMBOLS.search(code), (
                f"stage31/32 reference in stage40 {name}"
            )
        if name == "yudi_stage40_board_archive.c":
            assert "write32" not in code, (
                "board archive must not call or define write32"
            )
        if name == "yudi_stage40_platform_xnu.cpp":
            assert "kIOMapReadOnly" in code
            assert "->write" not in code and "kIOMapWrite" not in code
            assert "write32" not in code
            assert "yudi_stage40_census_adapter_run" in code
            assert "YUDI_STAGE40_BOARD_BOOT_ARG" in code
        if name == "yudi_stage40_census_adapter.c":
            assert "ops.write32 = NULL" in code
            assert "->write32" not in code
            assert "yudi_stage40_mmio_write32(" not in code
            assert "yudi_icc_census_core_run" in code
            assert "yudi_icc_census_jsonl_geometry" in code
            assert "yudi_icc_census_jsonl_tcs" in code
            assert "yudi_icc_census_jsonl_cmd" in code
            assert "yudi_icc_census_jsonl_summary" in code
            assert "YUDI_ICC_CENSUS_CORE_PROFILE_TCS" in code
        if name == "yudi_icc_census_jsonl.c":
            assert "yudi-icc-census " in code
            assert "YUDI_ICC_CENSUS_DOMAIN" in code
        if name == "yudi_stage40_mmio.h":
            match = re.search(
                r"typedef struct \{[^}]*\} YudiStage40ReadOps;", code, re.S
            )
            assert match is not None
            assert "write" not in match.group(0).lower(), (
                "census read ops struct must not expose a write member"
            )
    header = (GPU / "yudi_stage40_board_archive.h").read_text(encoding="utf-8")
    assert 'yudi-stage40-census' in header
    mmio_header = (GPU / "yudi_stage40_mmio.h").read_text(encoding="utf-8")
    assert "YUDI_STAGE40_ERR_WRITE_BLOCKED" in mmio_header
    platform_header = (GPU / "yudi_stage40_platform.h").read_text(encoding="utf-8")
    assert "yudi_stage40_platform_fdt_extract" in platform_header

    builder = (ROOT / "scripts/build-yudi-gpu-clock-probe.py").read_text(
        encoding="utf-8"
    )
    for src in ("yudi_stage40_platform.c", "yudi_stage40_mmio.c",
                "yudi_stage40_board_archive.c", "yudi_stage40_census_adapter.c",
                "yudi_stage40_platform_xnu.cpp",
                "yudi_icc_census_jsonl.c", "yudi_icc_census_core.c",
                "yudi_rpmh_platform.c"):
        assert f"yudi-gpu/{src}" in builder, f"builder missing {src}"
    for hdr in ("yudi_stage40_platform.h", "yudi_stage40_mmio.h",
                "yudi_stage40_board_archive.h",
                "yudi_stage40_census_adapter.h",
                "yudi_icc_census_jsonl.h", "yudi_icc_census_core.h",
                "yudi_rpmh_platform.h"):
        assert f"'{hdr}'" in builder, f"builder header pin missing {hdr}"
    assert "stage40_board_read_only_census" not in builder
    assert "'stage40_board_candidate'" in builder
    assert "S0-core-backed" in builder
    assert "'stage40_board_mmio_binding_read_only': True" in builder
    assert "'stage40_board_census_executable': False" in builder
    assert "S0 frozen core linked" in builder

    # XNU glue contract: selection helper name, fail-closed truncation, and
    # host stubs kept separate from real XNU.
    xnu = (GPU / "yudi_stage40_platform_xnu.cpp").read_text(encoding="utf-8")
    assert "select_rsc" not in xnu
    assert "read_rsc_geometry" in xnu
    assert "bool *overflow" in xnu
    assert "*overflow = true;" in xnu
    assert "if (overflow) return false;" in xnu
    assert "if (*count >= kMaxRscCandidates)" in xnu
    assert "kMaxRscCandidates" in xnu and "kMaxTreeNodes" in xnu
    assert "read_arm_io_window" in xnu
    assert "read_le64" in xnu
    dts = (ROOT / "dts/yudi.dts").read_text(encoding="utf-8")
    for needle in ('unixnu,adt-name = "rsc-apps"',
                   'unixnu,adt-name = "cmd-db"',
                   'compatible = "qcom,rpmh-rsc"',
                   'compatible = "qcom,cmd-db"',
                   "qcom,drv-id", "qcom,tcs-offset", "qcom,tcs-config"):
        assert needle in dts, f"dts/yudi.dts missing {needle}"
    stub_root = GPU / "test-xnu-stubs/include"
    for header in ("IOKit/IODeviceMemory.h", "IOKit/IODeviceTreeSupport.h",
                   "IOKit/IOLib.h", "libkern/c++/OSData.h",
                   "libkern/c++/OSIterator.h", "pexpert/pexpert.h"):
        stub = stub_root / header
        assert stub.is_file(), f"missing XNU compile stub {header}"
        assert "NOT real XNU" in stub.read_text(encoding="utf-8")
    docs = (ROOT / "docs/gpu-stage40-board-registration.md").read_text(
        encoding="utf-8"
    )
    assert "select_rsc" not in docs
    assert "read_rsc_geometry" in docs

    script = GPU / "apply-stage40-wiring.py"
    assert script.is_file(), "missing stage40 wiring insertion script"
    script_text = script.read_text(encoding="utf-8")
    assert "load_init_program(p);" in script_text
    assert "yudi_stage40_xnu_census" in script_text
    assert "yudi-gmu31-xnu" not in script_text
    assert "yudi_gmu31_xnu_stage31" not in script_text
    assert "yudi_gmu31_xnu_stage32" not in script_text
    assert "test-stage40-wiring-script.py" in docs
    assert "apply-stage40-wiring.py" in docs


def build_fixture(directory: Path) -> Path:
    path = directory / "bsd/kern/bsd_init.c"
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = [f"/* filler {i} */\n" for i in range(1285)]
    lines += [
        '\tbsd_init_kprintf("bsd_do_post - done");\n',
        "\n",
        "\tload_init_program(p);\n",
        "\tlock_trace = 1;\n",
        "}\n",
    ]
    path.write_text("".join(lines), encoding="utf-8")
    return path


def check_patch() -> None:
    stage31 = ROOT / "patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch"
    stage40 = ROOT / "patches/xnu-ipados18/yudi-stage40-census-wiring.patch"
    text = stage40.read_text(encoding="utf-8")
    assert 'PE_parse_boot_argn("yudi-stage40-census"' in text
    assert "yudi_stage40_xnu_census" in text
    assert "weak_import" in text
    assert "yudi_gmu31_xnu_stage31" not in text
    assert "yudi_gmu31_xnu_stage32" not in text
    assert "CM3_SYSRESET" not in text and "HFI_CTRL_INIT" not in text
    series = (ROOT / "patches/xnu-ipados18/series").read_text(encoding="utf-8")
    lines = [l.strip() for l in series.splitlines()
             if l.strip() and not l.strip().startswith("#")]
    assert lines == [stage31.name, stage40.name], lines

    git = shutil.which("git")
    assert git is not None, "git not available for patch dry-run"
    with tempfile.TemporaryDirectory(prefix="yudi-stage40-patch-") as tmp:
        fixture = build_fixture(Path(tmp))
        subprocess.run([git, "-C", tmp, "init", "-q"], check=True)
        subprocess.run(
            [git, "-C", tmp, "apply", "--check", str(stage31)],
            check=True, capture_output=True, text=True,
        )
        subprocess.run(
            [git, "-C", tmp, "apply", str(stage31)],
            check=True, capture_output=True, text=True,
        )
        subprocess.run(
            [git, "-C", tmp, "apply", "--check", str(stage40)],
            check=True, capture_output=True, text=True,
        )
        subprocess.run(
            [git, "-C", tmp, "apply", str(stage40)],
            check=True, capture_output=True, text=True,
        )
        applied = fixture.read_text(encoding="utf-8")
        assert applied.index("yudi-gmu31-xnu") < applied.index("yudi-stage40-census")
        assert applied.count("yudi_stage40_xnu_census") >= 3
    print("stage40 board contract + XNU patch dry-run: PASS")


if __name__ == "__main__":
    check_sources()
    check_patch()
    sys.exit(0)
