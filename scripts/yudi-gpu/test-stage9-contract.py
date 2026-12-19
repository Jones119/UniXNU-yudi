#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline contract checks for the stage 9 Metal/presentation skeleton.

These checks never compile or run C: they verify the invariants the C modules
must keep, plus the builder, runner and documentation wiring. Real compilation
and every hardware step stay separate (the runner and the docs report them).
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

MODULES = {
    "yudi_stage9_authority.h": "yudi_stage9_authority.c",
    "yudi_iogpu_abi.h": "yudi_iogpu_abi.c",
    "yudi_turnip_abi.h": "yudi_turnip_abi.c",
    "yudi_gop_present.h": "yudi_gop_present.c",
}
NEW_SOURCES = [
    "yudi_stage9_authority.c",
    "yudi_iogpu_abi.c",
    "yudi_turnip_abi.c",
    "yudi_gop_present.c",
]
TEST_SOURCES = [
    "test_yudi_stage9_authority.c",
    "test_yudi_iogpu_abi.c",
    "test_yudi_turnip_abi.c",
    "test_yudi_gop_present.c",
]
ENTRY_SYMBOLS = [
    "yudi_stage9_gate_authorize",
    "yudi_iogpu_device_open",
    "yudi_iogpu_user_client_open",
    "yudi_iogpu_submit",
    "yudi_turnip_handshake",
    "yudi_gop_present_open",
    "yudi_gop_present_submit",
]
BOARD_ADDRESS = re.compile(
    r"0x(?:03d00000|03d68000|03da0000|17a00000|80860000)\b", re.IGNORECASE
)


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def check_balance(name: str, code: str) -> None:
    for opening, closing in (("{", "}"), ("(", ")"), ("[", "]")):
        depth = 0
        for char in code:
            if char == opening:
                depth += 1
            elif char == closing:
                depth -= 1
                assert depth >= 0, f"{name}: unbalanced {closing}"
        assert depth == 0, f"{name}: unbalanced {opening}"


def check_modules() -> None:
    for header, source in MODULES.items():
        for name in (header, source):
            path = HERE / name
            assert path.is_file(), f"missing {name}"
            text = path.read_text(encoding="utf-8")
            code = strip_comments(text)
            check_balance(name, code)
        text = (HERE / source).read_text(encoding="utf-8")
        code = strip_comments(text)
        assert not BOARD_ADDRESS.search(text), (
            f"board address embedded in {source}"
        )
        for banned in ("#include <IOKit", "#include <mach", "#include <Metal",
                       "#include <vulkan", "#include <stdio", "#include <stdlib",
                       "Diting", "gpupresent", "NGP_", "memcpy(", "memset("):
            assert banned not in text, f"{source} must not reference {banned}"
        includes = re.findall(r"^#include\s+[<\"]([^>\"]+)[>\"]", text,
                              flags=re.M)
        allowed_headers = {"stdint.h", header, "yudi_stage9_authority.h"}
        for include in includes:
            assert include in allowed_headers, (
                f"{source} includes unexpected header {include}"
            )

    authority = strip_comments(
        (HERE / "yudi_stage9_authority.c").read_text(encoding="utf-8")
    )
    assert "gate->armed = 0u;" in authority, "init must leave the gate read-only"
    assert "write_enable != 1u" in authority
    assert "token != YUDI_STAGE9_AUTH_TOKEN" in authority
    assert "if (gate->granted) return YUDI_STAGE9_ERR_STATE;" in authority
    assert "YUDI_STAGE9_ERR_DOMAIN" in authority
    assert "gate->domains = auth->domains;" in authority
    assert "if (gate->magic == YUDI_STAGE9_GATE_MAGIC) return;" in authority
    assert authority.count("gate->armed = 1u;") == 1, (
        "only authorize may arm the gate"
    )

    iogpu = strip_comments(
        (HERE / "yudi_iogpu_abi.c").read_text(encoding="utf-8")
    )
    for code_name in ("YUDI_IOGPU_ERR_AUTH", "YUDI_IOGPU_ERR_ABI",
                      "YUDI_IOGPU_ERR_UNAVAILABLE", "YUDI_IOGPU_ERR_OPEN",
                      "YUDI_IOGPU_ERR_START", "YUDI_IOGPU_ERR_FENCE",
                      "YUDI_IOGPU_ERR_RETAINED"):
        assert code_name in iogpu, f"IOGPU module missing fixed code {code_name}"
    open_body = iogpu.split("yudi_iogpu_device_open", 1)[1]
    assert open_body.index("yudi_stage9_gate_domain") < open_body.index(
        "provider_available("
    ), "IOGPU provider availability before the authority check"
    client_body = iogpu.split("yudi_iogpu_user_client_open", 1)[1]
    assert client_body.index("yudi_stage9_gate_domain") < client_body.index(
        "backend->user_client_open("
    ), "IOGPU client open before the authority check"
    submit_body = iogpu.split("yudi_iogpu_submit", 1)[1]
    assert submit_body.index("yudi_stage9_gate_domain") < submit_body.index(
        "backend->submit("
    ), "IOGPU submit before the authority check"
    assert "if (status != 0) {" in client_body, (
        "client start failure must be handled before publishing a handle"
    )
    assert "YUDI_STAGE9_DOMAIN_METAL" in iogpu
    assert "YUDI_IOGPU_SUBMIT_UNTRACKED" in iogpu, (
        "fence mismatch must leave an explicit untracked submission state"
    )
    assert "device->submit_target" in iogpu, (
        "submission diagnostics must record the requested fence target"
    )
    iogpu_header = (HERE / "yudi_iogpu_abi.h").read_text(encoding="utf-8")
    assert "not a retryable error" in iogpu_header
    assert "Lifetime:" in iogpu_header, "backend lifetime must be documented"

    turnip = strip_comments(
        (HERE / "yudi_turnip_abi.c").read_text(encoding="utf-8")
    )
    handshake_body = turnip.split("yudi_turnip_handshake", 1)[1]
    assert handshake_body.index("yudi_stage9_gate_domain") < handshake_body.index(
        "driver_probe("
    ), "Turnip probe before the authority check"
    for code_name in ("YUDI_TURNIP_ERR_VERSION", "YUDI_TURNIP_ERR_CHIP",
                      "YUDI_TURNIP_ERR_PROFILE", "YUDI_TURNIP_ERR_NOT_RUN",
                      "YUDI_TURNIP_ERR_DRIVER"):
        assert code_name in turnip, f"Turnip module missing fixed code {code_name}"
    assert "handshake->verified = 0u;" in turnip
    assert "handshake->gmem_verified = 0u;" in turnip
    turnip_header = (HERE / "yudi_turnip_abi.h").read_text(encoding="utf-8")
    assert "not a retryable" in turnip_header, (
        "NOT_RUN must be documented as terminal, not retryable"
    )
    assert "Lifetime:" in turnip_header, "backend lifetime must be documented"

    gop = strip_comments(
        (HERE / "yudi_gop_present.c").read_text(encoding="utf-8")
    )
    submit_body = gop.split("yudi_gop_present_submit", 1)[1]
    assert submit_body.index("yudi_stage9_gate_domain") < submit_body.index(
        "backend->copy("
    ), "GOP copy before the authority check"
    complete_body = gop.split("yudi_gop_present_complete", 1)[1]
    assert complete_body.index("yudi_stage9_gate_domain") < complete_body.index(
        "backend->complete("
    ), "GOP completion before the authority check"
    for code_name in ("YUDI_GOP_ERR_MODE", "YUDI_GOP_ERR_FRAME",
                      "YUDI_GOP_ERR_OVERLAP", "YUDI_GOP_ERR_NO_BACKEND",
                      "YUDI_GOP_ERR_STALE", "YUDI_GOP_ERR_FENCE",
                      "YUDI_GOP_ERR_RETAINED"):
        assert code_name in gop, f"GOP module missing fixed code {code_name}"
    assert "YUDI_STAGE9_DOMAIN_PRESENT" in gop
    assert "presenter->write_count" in gop
    assert "gop_ranges_overlap" in gop
    gop_header = (HERE / "yudi_gop_present.h").read_text(encoding="utf-8")
    assert "A nonzero status is terminal" in gop_header
    assert "Lifetime:" in gop_header, "backend lifetime must be documented"
    authority_header = (HERE / "yudi_stage9_authority.h").read_text(
        encoding="utf-8")
    assert "Lifetime:" in authority_header, "gate lifetime must be documented"


def check_definitions() -> None:
    expected = {
        "yudi_stage9_authority.h": [
            "yudi_stage9_gate_init", "yudi_stage9_gate_authorize",
            "yudi_stage9_gate_domain", "yudi_stage9_gate_armed",
            "yudi_stage9_gate_revoke",
        ],
        "yudi_iogpu_abi.h": [
            "yudi_iogpu_expected_abi", "yudi_iogpu_provider_abi_check",
            "yudi_iogpu_user_client_abi_check", "yudi_iogpu_mapping_check",
            "yudi_iogpu_queue_check", "yudi_iogpu_device_open",
            "yudi_iogpu_user_client_open", "yudi_iogpu_queue_register",
            "yudi_iogpu_submit", "yudi_iogpu_submit_complete",
            "yudi_iogpu_submit_abort", "yudi_iogpu_submit_reset",
            "yudi_iogpu_user_client_close", "yudi_iogpu_device_close",
            "yudi_iogpu_device_ready", "yudi_iogpu_submit_state",
        ],
        "yudi_turnip_abi.h": [
            "yudi_turnip_profile_defaults", "yudi_turnip_version_check",
            "yudi_turnip_handshake", "yudi_turnip_state",
        ],
        "yudi_gop_present.h": [
            "yudi_gop_mode_check", "yudi_gop_frame_check",
            "yudi_gop_present_open", "yudi_gop_present_enable",
            "yudi_gop_present_disable", "yudi_gop_present_submit",
            "yudi_gop_present_complete", "yudi_gop_present_abort",
            "yudi_gop_present_close", "yudi_gop_present_ready",
            "yudi_gop_present_write_count",
        ],
    }
    for header, names in expected.items():
        header_text = (HERE / header).read_text(encoding="utf-8")
        source_text = (HERE / MODULES[header]).read_text(encoding="utf-8")
        for name in names:
            assert name in header_text, f"{header}: missing declaration {name}"
            assert f"{name}(" in source_text, (
                f"{MODULES[header]}: missing definition {name}"
            )


def check_no_call_site() -> None:
    """Scan the code-bearing device trees, not documentation prose.

    The allowed set is the stage 9 modules, their tests, this checker, the
    runner/mutation scripts and the archive builder. `patches/` is checked
    separately below.
    """
    allowed = set(MODULES) | set(MODULES.values()) | set(TEST_SOURCES)
    allowed |= {
        "run-stage9-tests.sh", "test-stage9-contract.py",
        "mutate-yudi-stage9-contract.py", "build-yudi-gpu-clock-probe.py",
    }
    for base in ("scripts", "package", "dts"):
        for path in sorted((ROOT / base).rglob("*")):
            if not path.is_file() or path.suffix not in (".c", ".h", ".cpp",
                                                         ".py", ".sh", ".hpp"):
                continue
            if path.name in allowed:
                continue
            text = path.read_text(encoding="utf-8", errors="ignore")
            for symbol in ENTRY_SYMBOLS:
                assert symbol not in text, (
                    f"{path.relative_to(ROOT)} references {symbol}: no "
                    "production call site is allowed in this round"
                )


def check_eligibility_isolation() -> None:
    for name in list(MODULES.values()) + list(MODULES):
        text = (HERE / name).read_text(encoding="utf-8")
        for banned in ("yudi_irs_", "yudi_il_", "release_ready",
                       "eligible", "yudi_gmu31"):
            assert banned not in text, f"{name} must not touch {banned}"
    builder = (ROOT / "scripts/build-yudi-gpu-clock-probe.py").read_text(
        encoding="utf-8"
    )
    for key in ("release_ready_production", "stage31_release_eligible",
                "stage8_eligibility", "stage40_board_stage31_stage32_enabled"):
        assert key in builder, f"builder lost existing key {key}"


def check_builder() -> None:
    builder = (ROOT / "scripts/build-yudi-gpu-clock-probe.py").read_text(
        encoding="utf-8"
    )
    for source in NEW_SOURCES:
        assert f"yudi-gpu/{source}" in builder, f"builder missing {source}"
    for header in MODULES:
        assert f"'{header}'" in builder, f"builder header pin missing {header}"
    for symbol in ("_yudi_stage9_gate_authorize", "_yudi_iogpu_device_open",
                   "_yudi_turnip_version_check", "_yudi_gop_present_open"):
        assert symbol in builder, f"builder production symbol gate missing {symbol}"
    for key in ("stage9_contract_objects", "stage9_write_authorized_default",
                "stage9_write_call_sites", "stage9_provider_published",
                "stage9_turnip_started", "stage9_present_enabled",
                "stage9_eligibility"):
        assert key in builder, f"builder missing stage9 report key {key}"
    assert "STAGE9_PUBLIC_SYMBOLS" in builder, (
        "builder lacks an exact stage9 export allowlist"
    )
    assert "stage9_exported" in builder and "stage9 export mismatch" in builder, (
        "builder must reject unexpected stage9 exports"
    )


def check_runner() -> None:
    runner = HERE / "run-stage9-tests.sh"
    assert runner.is_file(), "missing run-stage9-tests.sh"
    text = runner.read_text(encoding="utf-8")
    assert "exit 77" in text and "NOT_RUN" in text
    assert 'cd "$HERE"' in text, "runner must cd into its own directory"
    assert "OUT_BASE=" in text and 'case "$OUT_BASE"' in text
    assert "CC=${CC-cc}" in text
    assert "read -r -a CC_CMD" in text, (
        "runner must support a multi-word CC such as python3 -m ziglang cc"
    )
    assert "flag presence is not proof of instrumentation" in text
    for test in TEST_SOURCES:
        assert test in text, f"runner does not build {test}"
    mutation = HERE / "mutate-yudi-stage9-contract.py"
    assert mutation.is_file(), "missing mutate-yudi-stage9-contract.py"
    mutation_text = mutation.read_text(encoding="utf-8")
    assert "return 77" in mutation_text and "NOT_RUN" in mutation_text, (
        "mutation must report NOT_RUN instead of a traceback"
    )
    assert "cwd=work" in mutation_text, (
        "mutation must build inside the mutant directory"
    )
    assert "os.path.join(work" in mutation_text, (
        "mutation must pass absolute source paths"
    )
    assert "COMPILE_FAIL" in mutation_text and "compile_fail" in mutation_text, (
        "mutation must count compile failures separately from behavior kills"
    )
    assert "behavior-killed" in mutation_text
    host = (HERE / "run-host-tests.sh").read_text(encoding="utf-8")
    assert "run-stage9-tests.sh" in host, (
        "run-host-tests.sh must call the stage9 suite"
    )
    assert "mutate-yudi-stage9-contract.py" in host, (
        "run-host-tests.sh must run the stage9 mutations"
    )


def check_patches() -> None:
    for path in sorted((ROOT / "patches").rglob("*")):
        if not path.is_file():
            continue
        text = path.read_text(encoding="utf-8", errors="ignore")
        for symbol in ENTRY_SYMBOLS + ["yudi_stage9", "yudi_iogpu",
                                       "yudi_turnip", "yudi_gop_present"]:
            assert symbol not in text, (
                f"{path.relative_to(ROOT)} references {symbol}: stage 9 must "
                "not change the XNU patch series"
            )


def check_docs() -> None:
    doc = (ROOT / "docs/gpu-stage9-metal-present.md").read_text(
        encoding="utf-8"
    )
    for needle in ("离线可证", "需真机", "需授权", "NOT_RUN", "release_ready",
                   "eligibility", "三个", "yudi_iogpu", "yudi_turnip",
                   "yudi_gop_present", "run-stage9-tests.sh", "DitingMetal",
                   "8451e9de", "21h461-iogpu-abi.md", "SweetFramebuffer",
                   "build-gop-legacy-display.py", "UNTRACKED", "compile_fail",
                   "终态", "scripts/package/dts"):
        assert needle in doc, f"docs/gpu-stage9-metal-present.md missing {needle}"


def main() -> int:
    check_modules()
    check_definitions()
    check_no_call_site()
    check_eligibility_isolation()
    check_builder()
    check_runner()
    check_patches()
    check_docs()
    print("stage9 offline contract checks: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
