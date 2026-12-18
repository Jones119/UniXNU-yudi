#!/usr/bin/env python3
"""Host E2E test for stage40 board adapter -> S0 core -> JSONL emitter.

Compiles the C harness with fake read32-only MMIO windows and validates every
emitted profile with the existing strict yudi_icc_census_log.py schema parser.
Explicitly host/fake-MMIO only: no real MMIO, XNU, device or firmware path.
"""
from __future__ import annotations

import importlib.util
import os
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
CC_CMD = shlex.split(os.environ.get("CC", "cc"))

SOURCES = [
    "yudi_stage40_census_adapter.c",
    "yudi_icc_census_jsonl.c",
    "yudi_icc_census_core.c",
    "yudi_rpmh_platform.c",
    "yudi_icc_census.c",
    "yudi_icc_sampler.c",
    "yudi_icc.c",
    "yudi_cmd_db.c",
    "yudi_cx_power.c",
    "yudi_session_id.c",
    "yudi_stage40_platform.c",
    "yudi_stage40_mmio.c",
    "test_yudi_stage40_census_adapter.c",
]

SESSION = "22743c62-496d-4957-84f7-9f51a1d5b200"


def load_schema():
    path = ROOT / "scripts/yudi_icc_census_log.py"
    spec = importlib.util.spec_from_file_location("yudi_census_log", path)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def compile_harness(work: Path) -> Path:
    out = work / "test_stage40_census_adapter"
    base = CC_CMD + [
        "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-DYUDI_STAGE40_CENSUS_ADAPTER_HOST_TEST",
        "-I", str(HERE), "-I", str(ROOT / "scripts"),
    ]
    san = ["-fsanitize=undefined", "-fno-sanitize-recover=all",
           "-fno-omit-frame-pointer"]
    src_args = [str(HERE / name) for name in SOURCES]
    cmd = base + san + src_args + ["-o", str(out)]
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        # Retry without sanitizer only if the compiler rejected the flags.
        plain = base + src_args + ["-o", str(out)]
        result2 = subprocess.run(plain, capture_output=True, text=True)
        if result2.returncode != 0:
            raise SystemExit(
                "FAIL: compile stage40 census adapter harness\n"
                + result2.stderr + "\n" + result.stderr
            )
        print("NOT_RUN: UBSan (compiler rejected sanitizer flags)")
    else:
        print("SANITIZER: UBSan enabled")
    return out


def run_profile(binary: Path, profile: str) -> tuple[str, str]:
    proc = subprocess.run([str(binary), profile], capture_output=True,
                          text=True, check=False)
    if proc.returncode != 0:
        raise SystemExit(
            f"FAIL: harness profile {profile} rc={proc.returncode}\n"
            f"{proc.stderr}\n{proc.stdout[-1000:]}"
        )
    if "HARNESS_RC=0" not in proc.stderr:
        raise SystemExit(f"FAIL: missing HARNESS_RC for {profile}")
    return proc.stdout, proc.stderr


def main() -> int:
    schema = load_schema()
    with tempfile.TemporaryDirectory(prefix="yudi-stage40-adapter-") as tmp:
        binary = compile_harness(Path(tmp))

        success_out, _ = run_profile(binary, "success")
        result = schema.parse_log(success_out, allow_read_errors=False)
        assert result["success"] is True, result
        assert result["sequence"] == 145, result
        assert result["counts"] == {
            "run": 1, "writer": 4, "lock": 1, "floor": 1,
            "geometry": 1, "tcs": 8, "cmd": 128, "summary": 1,
        }, result["counts"]
        assert result["session"] == SESSION

        for profile, total in (("total7", 7), ("total6", 6)):
            out, _ = run_profile(binary, profile)
            result = schema.parse_log(out, allow_read_errors=False)
            assert result["success"] is False, result
            assert result["profile"] == "geometry", result
            assert result["sequence"] == 9, result
            assert result["counts"]["geometry"] == 1
            assert result["counts"]["summary"] == 1
            assert result["counts"]["tcs"] == 0
            assert result["summary"]["rc"] == -81, result
            assert f'"total_tcs":{total}' in out

        reverse_out, _ = run_profile(binary, "reverse")
        result = schema.parse_log(reverse_out, allow_read_errors=False)
        assert result["success"] is False, result
        assert result["profile"] == "pre-geometry", result
        assert result["sequence"] == 8, result
        assert result["counts"]["geometry"] == 0
        assert result["counts"]["summary"] == 1
        assert result["summary"]["rc"] == -81, result
        assert '"kind":"tcs"' not in reverse_out
        assert '"kind":"cmd"' not in reverse_out

        hw_out, _ = run_profile(binary, "readfail_hw")
        result = schema.parse_log(hw_out, allow_read_errors=True)
        assert result["success"] is False, result
        assert result["profile"] == "hw-config", result
        assert result["sequence"] == 9, result
        assert result["counts"]["geometry"] == 1
        assert result["counts"]["summary"] == 1
        assert result["summary"]["rc"] == -82, result
        assert result["read_errors"] == 1, result

        mid_out, _ = run_profile(binary, "readfail_mid")
        result = schema.parse_log(mid_out, allow_read_errors=True)
        assert result["success"] is False, result
        assert result["profile"] == "collection", result
        assert result["sequence"] == 27, result
        assert result["counts"]["geometry"] == 1
        assert result["counts"]["tcs"] == 2
        assert result["counts"]["cmd"] == 16
        assert result["counts"]["summary"] == 1
        assert result["summary"]["rc"] == -82, result
        assert result["read_errors"] == 4, result

        write_out, _ = run_profile(binary, "write")
        result = schema.parse_log(write_out, allow_read_errors=False)
        assert result["success"] is True and result["sequence"] == 145

        for profile, expected_records in (
            ("sinkfail_geometry", 7),
            ("sinkfail_tcs", 8),
            ("sinkfail_cmd", 9),
            ("sinkfail_summary", 144),
        ):
            out, _ = run_profile(binary, profile)
            assert '"kind":"summary"' not in out, profile
            recs = schema.records(out)
            assert len(recs) == expected_records, (profile, len(recs))
            try:
                schema.parse_log(out, allow_read_errors=True)
            except schema.ParseError:
                pass
            else:
                raise AssertionError(
                    f"{profile}: schema accepted log without summary")

        bad_out, _ = run_profile(binary, "badsession")
        result = schema.parse_log(bad_out, allow_read_errors=False)
        assert result["success"] is False, result
        assert result["profile"] == "unbound-early", result
        assert result["sequence"] == 8, result
        assert result["summary"]["rc"] == -80, result
        assert result["counts"]["geometry"] == 0
        assert result["counts"]["summary"] == 1

    print("PASS: stage40 census adapter E2E fake-MMIO + JSONL schema "
          "(success/total7/total6/reverse/readfail/write/sinkfail/badsession)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
