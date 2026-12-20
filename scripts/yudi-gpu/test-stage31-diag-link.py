#!/usr/bin/env python3
"""Minimal link case for the stage31 diagnostic module.

The clock archive is force-loaded into the kernel, so every object of
libYudiGpuClockProbe.a reaches the final link. yudi_gmu31_platform_xnu.cpp calls
yudi_gmu31_diag_build()/yudi_gmu31_diag_emit_once(); if yudi_gmu31_diag.c is not
in the production source list the kernel link fails with undefined symbols.

This test proves both halves:

  1. scripts/build-yudi-gpu-clock-probe.py lists yudi_gmu31_diag.c, hashes
     yudi_gmu31_diag.h and requires the new exports in its symbol gate;
  2. the real glue and the GMU31 modules link together with
     test_yudi_gmu31_diag_link.cpp once yudi_gmu31_diag.o is in the set, and the
     same link fails on yudi_gmu31_diag_build/emit_once without it.

Host-only: the link uses the synthetic IOKit stub, no kernel and no device.
Exit codes: 0 pass, 1 fail, 77 no C/C++ compiler available (NOT_RUN).
"""
from __future__ import annotations

import argparse
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BUILD_SCRIPT = ROOT / "scripts/build-yudi-gpu-clock-probe.py"

REQUIRED_SOURCES = ("'scripts/yudi-gpu/yudi_gmu31_diag.c'",
                    "'scripts/yudi-gpu/yudi_gmu31_cx_read.c'",
                    "'scripts/yudi-gpu/yudi_gmu31_cx_read_xnu.cpp'",
                    "'scripts/yudi-gpu/yudi_gmu31_cx_enable.c'",
                    "'scripts/yudi-gpu/yudi_gmu31_cx_enable_xnu.cpp'",
                    "'scripts/yudi-gpu/yudi_gmu31_clock_ready.c'",
                    "'scripts/yudi-gpu/yudi_gmu31_clock_ready_xnu.cpp'",
                    "'scripts/yudi-gpu/yudi_gmu31_clk_read_ext.c'",
                    "'scripts/yudi-gpu/yudi_gmu31_clk_read_ext_xnu.cpp'",
                    "'scripts/yudi-gpu/yudi_gmu31_clock_write.c'",
                    "'scripts/yudi-gpu/yudi_gmu31_clock_write_xnu.cpp'")
REQUIRED_SYMBOLS = (
    "'_yudi_gmu31_xnu_platform_diag'",
    "'_yudi_gmu31_diag_build'",
    "'_yudi_gmu31_diag_format'",
    "'_yudi_gmu31_diag_emit_once'",
    "'_yudi_gmu31_cx_read_once'",
    "'_yudi_gmu31_cx_read_format'",
    "'_yudi_gmu31_cx_read_boot'",
    "'_yudi_gmu31_cx_enable_once'",
    "'_yudi_gmu31_cx_enable_format'",
    "'_yudi_gmu31_cx_enable_boot'",
    "'_yudi_gmu31_clock_ready_probe_once'",
    "'_yudi_gmu31_clock_ready_format'",
    "'_yudi_gmu31_clock_ready_boot'",
    "'_yudi_gmu31_clk_read_ext_probe_once'",
    "'_yudi_gmu31_clk_read_ext_format'",
    "'_yudi_gmu31_clk_read_ext_boot'",
    "'_yudi_gmu31_clock_write_once'",
    "'_yudi_gmu31_clock_write_format'",
    "'_yudi_gmu31_clock_write_boot'",
)
REQUIRED_HEADER = ("'yudi_gmu31_diag.h': sha256(",
                   "'yudi_gmu31_clock_ready.h': sha256(",
                   "'yudi_gmu31_clk_read_ext.h': sha256(",
                   "'yudi_gmu31_clock_write.h': sha256(")

C_SOURCES = ("yudi_gmu31_diag", "yudi_gmu31_platform", "yudi_gmu31_stage5",
             "yudi_gmu31_ready", "yudi_gmu_platform", "yudi_gmu31_cx_read",
             "yudi_gmu31_cx_enable", "yudi_gmu31_clock_ready",
             "yudi_gmu31_clk_read_ext", "yudi_gmu31_clock_write")
GLUE_SOURCES = ("yudi_gmu31_platform_xnu.cpp", "yudi_gmu31_cx_read_xnu.cpp",
                "yudi_gmu31_cx_enable_xnu.cpp",
                "yudi_gmu31_clock_ready_xnu.cpp",
                "yudi_gmu31_clk_read_ext_xnu.cpp",
                "yudi_gmu31_clock_write_xnu.cpp")
LINK_SOURCE = "test_yudi_gmu31_diag_link.cpp"
DIAG_OBJECT = "yudi_gmu31_diag.o"


def split_command(value):
    return shlex.split(value)


def command_exists(argv):
    if not argv:
        return False
    if not shutil.which(argv[0]):
        return False
    if argv[:3] == ["python3", "-m", "ziglang"]:
        probe = subprocess.run(argv[:3] + ["version"], capture_output=True)
        return probe.returncode == 0
    return True


def check_build_script():
    text = BUILD_SCRIPT.read_text(encoding="utf-8")
    missing = [item for item in REQUIRED_SOURCES + REQUIRED_SYMBOLS +
               REQUIRED_HEADER if item not in text]
    if missing:
        print("FAIL: clock archive build script does not list: "
              + ", ".join(missing), file=sys.stderr)
        return 1
    print("PASS: clock archive build lists yudi_gmu31_diag.c, "
          "yudi_gmu31_cx_read.c/-xnu.cpp, yudi_gmu31_cx_enable.c/-xnu.cpp, "
          "yudi_gmu31_clock_ready.c/-xnu.cpp, "
          "yudi_gmu31_clk_read_ext.c/-xnu.cpp, "
          "yudi_gmu31_clock_write.c/-xnu.cpp, their header hashes and exports")
    return 0


def compile_objects(cc, cxx, work):
    include = ["-I", str(HERE / "test-xnu-stubs/include"), "-I", str(HERE),
               "-I", str(ROOT / "scripts")]
    for name in C_SOURCES:
        command = cc + ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", str(HERE), "-I", str(ROOT / "scripts"),
                        "-c", str(HERE / f"{name}.c"),
                        "-o", str(work / f"{name}.o")]
        done = subprocess.run(command, capture_output=True, text=True)
        if done.returncode != 0:
            print(f"FAIL: compile {name}.c\n{done.stderr}", file=sys.stderr)
            return None
    for name in (*GLUE_SOURCES, LINK_SOURCE):
        command = cxx + ["-std=c++14", "-O2", "-Wall", "-Wextra", "-Werror"] + \
            include + ["-c", str(HERE / name),
                       "-o", str(work / f"{Path(name).stem}.o")]
        done = subprocess.run(command, capture_output=True, text=True)
        if done.returncode != 0:
            print(f"FAIL: compile {name}\n{done.stderr}", file=sys.stderr)
            return None
    return {name: work / f"{name}.o" for name in C_SOURCES}


def link(cxx, objects, output):
    command = cxx + ["-std=c++14", "-O2"] + [str(path) for path in objects] + \
        ["-o", str(output)]
    return subprocess.run(command, capture_output=True, text=True)


def run_link_cases(cc, cxx, work):
    objects = compile_objects(cc, cxx, work)
    if objects is None:
        return 1
    link_inputs = [work / "test_yudi_gmu31_diag_link.o",
                   work / "yudi_gmu31_platform_xnu.o",
                   work / "yudi_gmu31_cx_read_xnu.o",
                   work / "yudi_gmu31_cx_enable_xnu.o",
                   work / "yudi_gmu31_clock_ready_xnu.o",
                   work / "yudi_gmu31_clk_read_ext_xnu.o",
                   work / "yudi_gmu31_clock_write_xnu.o",
                   *(objects[name] for name in C_SOURCES)]

    with_diag = link(cxx, link_inputs, work / "diag-link")
    if with_diag.returncode != 0:
        print("FAIL: glue + yudi_gmu31_diag.o link is not closed:\n"
              + with_diag.stderr, file=sys.stderr)
        return 1
    run = subprocess.run([str(work / "diag-link")], capture_output=True, text=True)
    if run.returncode != 0:
        print(f"FAIL: linked minimal case returned {run.returncode}", file=sys.stderr)
        return 1
    print("PASS: glue + yudi_gmu31_diag.o links and runs (no unresolved yudi symbol)")

    without_diag = [path for path in link_inputs if path.name != DIAG_OBJECT]
    missing = link(cxx, without_diag, work / "diag-link-missing")
    if missing.returncode == 0:
        print("FAIL: link without yudi_gmu31_diag.o still succeeded, so the case "
              "proves nothing", file=sys.stderr)
        return 1
    report = missing.stderr + missing.stdout
    needles = ("yudi_gmu31_diag_build", "yudi_gmu31_diag_emit_once")
    if not any(needle in report for needle in needles):
        print("FAIL: link without yudi_gmu31_diag.o failed for another reason:\n"
              + report, file=sys.stderr)
        return 1
    print("PASS: link without yudi_gmu31_diag.o fails on "
          "yudi_gmu31_diag_build/yudi_gmu31_diag_emit_once")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--keep", action="store_true",
                        help="keep the temporary object directory")
    args = parser.parse_args(argv)

    status = check_build_script()
    if status != 0:
        return status

    cc = split_command(os.environ.get("CC", "python3 -m ziglang cc"))
    cxx = split_command(os.environ.get("CXX", "python3 -m ziglang c++"))
    if not command_exists(cc) or not command_exists(cxx):
        print("NOT_RUN: minimal link case (no C/C++ compiler: "
              f"{cc[0]}/{cxx[0]})", file=sys.stderr)
        return 77

    work = Path(tempfile.mkdtemp(prefix="yudi-stage31-link-"))
    try:
        status = run_link_cases(cc, cxx, work)
    finally:
        if not args.keep:
            shutil.rmtree(work, ignore_errors=True)
    if status == 0:
        print("PASS: stage31 diagnostic minimal link case (with/without "
              "yudi_gmu31_diag.o)")
    return status


if __name__ == "__main__":
    sys.exit(main())
