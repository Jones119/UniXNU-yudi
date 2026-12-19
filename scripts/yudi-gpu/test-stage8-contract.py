#!/usr/bin/env python3
"""Offline contract checks for the stage 8 SMMU/CP/ZAP skeleton.

These checks never compile or run C: they verify the invariants the C modules
must keep (default-off authorization, fixed error codes, gate-before-write
ordering, no hardware constants, no production call site) plus the builder,
runner and documentation wiring. Real compilation and hardware stay NOT_RUN
where no toolchain or device exists.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

MODULES = {
    "yudi_stage8_authority.h": "yudi_stage8_authority.c",
    "yudi_smmu_streams.h": "yudi_smmu_streams.c",
    "yudi_cp_microcode.h": "yudi_cp_microcode.c",
}
NEW_SOURCES = [
    "yudi_stage8_authority.c",
    "yudi_smmu_streams.c",
    "yudi_cp_microcode.c",
]
TEST_SOURCES = [
    "test_yudi_stage8_authority.c",
    "test_yudi_smmu_streams.c",
    "test_yudi_zap_fw.c",
    "test_yudi_cp_microcode.c",
]
BOARD_ADDRESS = re.compile(
    r"0x(?:03da0000|03d90000|8b91a000)\b", re.IGNORECASE
)
ENTRY_SYMBOLS = [
    "yudi_smmu_domain_program",
    "yudi_smmu_domain_attach",
    "yudi_cp_microcode_upload",
    "yudi_zap_fw_load",
    "yudi_stage8_gate_authorize",
]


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
            code = strip_comments(path.read_text(encoding="utf-8"))
            check_balance(name, code)
        text = (HERE / source).read_text(encoding="utf-8")
        code = strip_comments(text)
        assert not BOARD_ADDRESS.search(text), (
            f"board address embedded in {source}"
        )
        for banned in ("#include <IOKit", "#include <mach", "CM3_SYSRESET",
                       "HFI_CTRL", "0x62000"):
            assert banned not in text, f"{source} must not reference {banned}"

    authority = strip_comments(
        (HERE / "yudi_stage8_authority.c").read_text(encoding="utf-8")
    )
    assert "gate->armed = 0u;" in authority, "init must leave the gate read-only"
    assert "write_enable != 1u" in authority
    assert "token != YUDI_STAGE8_AUTH_TOKEN" in authority
    assert "if (gate->granted) return YUDI_STAGE8_ERR_STATE;" in authority
    assert "YUDI_STAGE8_ERR_DOMAIN" in authority
    assert "gate->domains = auth->domains;" in authority
    # init must not re-stamp an armed or revoked object.
    assert "if (gate->magic == YUDI_STAGE8_GATE_MAGIC) return;" in authority
    authority_header = (HERE / "yudi_stage8_authority.h").read_text(
        encoding="utf-8"
    )
    assert "refusals" not in authority_header, "unused gate field must be gone"

    smmu = strip_comments(
        (HERE / "yudi_smmu_streams.c").read_text(encoding="utf-8")
    )
    for code_name in ("YUDI_SMMU_ERR_GEOMETRY", "YUDI_SMMU_ERR_ROUTE",
                      "YUDI_SMMU_ERR_CAPACITY", "YUDI_SMMU_ERR_AUTHORITY",
                      "YUDI_SMMU_ERR_FAULT", "YUDI_SMMU_ERR_NO_FAULT",
                      "YUDI_SMMU_ERR_UNSUPPORTED", "YUDI_SMMU_ERR_RETAINED"):
        assert code_name in smmu, f"SMMU module missing fixed code {code_name}"
    # Every write entry checks the gate before the first register write.
    for function in ("yudi_smmu_domain_program", "yudi_smmu_domain_attach",
                     "yudi_smmu_domain_detach", "yudi_smmu_domain_tables"):
        body = smmu.split(function, 1)[1]
        gate = body.index("yudi_stage8_gate_domain")
        first_write = min(
            index for index in (
                body.find("smmu_write("),
                body.find("io->alloc_table("),
            ) if index >= 0
        )
        assert gate < first_write, (
            f"{function}: register/table write before the authority check"
        )

    cp = strip_comments(
        (HERE / "yudi_cp_microcode.c").read_text(encoding="utf-8")
    )
    upload = cp.split("yudi_cp_microcode_upload", 1)[1]
    assert upload.index("yudi_stage8_gate_domain") < upload.index("ops->upload(")
    assert "YUDI_CP_ERR_AUTHORITY" in cp
    assert "YUDI_CP_ERR_FENCE" in cp and "YUDI_CP_ERR_FAULT" in cp
    assert "idle_only" in cp
    # verify -> upload binding: IOVA, length and digest are re-checked.
    assert "mc->verified_iova" in upload and "mc->verified_payload" in upload
    assert "mc->digest" in upload
    assert "if (!queue->scratch_value) return YUDI_CP_ERR_INPUT;" in cp
    assert "plan->regions = 5u;" in cp

    zap_text = (HERE / "yudi_zap.c").read_text(encoding="utf-8")
    check_balance("yudi_zap.c", strip_comments(zap_text))
    check_balance("yudi_zap.h",
                  strip_comments((HERE / "yudi_zap.h").read_text(
                      encoding="utf-8")))
    zap = strip_comments(zap_text)
    load = zap.split("yudi_zap_fw_load", 1)[1]
    assert load.index("yudi_stage8_gate_domain") < load.index(
        "ops->copy_segment("
    )
    # verify -> load binding: the copied bytes are re-hashed against the stored
    # digest before the first copy.
    assert load.index("ops->verify_digest(") < load.index("ops->copy_segment(")
    assert "fw->digest" in load
    assert "YUDI_ZAP_SCM_NOT_RUN" in zap
    assert "YUDI_ZAP_FW_NOT_RUN" in zap
    assert "yudi_zap_fw_run_state" in zap


def check_definitions() -> None:
    for header, source in MODULES.items():
        declarations = re.findall(
            r"^(?:int|void|unsigned|uint32_t)\s+(yudi_\w+)\(",
            (HERE / header).read_text(encoding="utf-8"),
            flags=re.M,
        )
        body = (HERE / source).read_text(encoding="utf-8")
        for name in declarations:
            assert f"{name}(" in body, f"{header}: {name} has no definition"
    zap_header = (HERE / "yudi_zap.h").read_text(encoding="utf-8")
    zap_body = (HERE / "yudi_zap.c").read_text(encoding="utf-8")
    for name in ("yudi_zap_scm_state", "yudi_zap_fw_run_state",
                 "yudi_zap_fw_plan", "yudi_zap_fw_init", "yudi_zap_fw_verify",
                 "yudi_zap_fw_load", "yudi_zap_fw_release",
                 "yudi_zap_fw_generation"):
        assert name in zap_header and f"{name}(" in zap_body, name


def check_no_call_site() -> None:
    allowed = {path.name for path in HERE.glob("*.c") if path.name in (
        "yudi_stage8_authority.c", "yudi_smmu_streams.c",
        "yudi_cp_microcode.c", "yudi_zap.c",
    )}
    allowed |= set(TEST_SOURCES)
    allowed |= {"yudi_stage8_authority.h", "yudi_smmu_streams.h",
                "yudi_cp_microcode.h", "yudi_zap.h",
                "run-stage8-tests.sh", "test-stage8-contract.py",
                "build-yudi-gpu-clock-probe.py"}
    for path in sorted((ROOT / "scripts").rglob("*")):
        if not path.is_file() or path.suffix not in (".c", ".h", ".cpp", ".py",
                                                     ".sh", ".hpp"):
            continue
        if path.name in allowed:
            continue
        text = path.read_text(encoding="utf-8", errors="ignore")
        for symbol in ENTRY_SYMBOLS:
            assert symbol not in text, (
                f"{path.relative_to(ROOT)} references {symbol}: no production "
                "call site is allowed in this round"
            )


def check_builder() -> None:
    builder = (ROOT / "scripts/build-yudi-gpu-clock-probe.py").read_text(
        encoding="utf-8"
    )
    for source in NEW_SOURCES:
        assert f"yudi-gpu/{source}" in builder, f"builder missing {source}"
    for header in ("yudi_stage8_authority.h", "yudi_smmu_streams.h",
                   "yudi_cp_microcode.h"):
        assert f"'{header}'" in builder, f"builder header pin missing {header}"
    for symbol in ("_yudi_stage8_gate_authorize", "_yudi_smmu_domain_init",
                   "_yudi_cp_microcode_init", "_yudi_zap_fw_load"):
        assert symbol in builder, f"builder production symbol gate missing {symbol}"


def check_runner() -> None:
    runner = HERE / "run-stage8-tests.sh"
    assert runner.is_file(), "missing run-stage8-tests.sh"
    text = runner.read_text(encoding="utf-8")
    assert "exit 77" in text and "NOT_RUN" in text
    # The suite compiles bare file names, so it must not depend on caller cwd.
    assert 'cd "$HERE"' in text, "runner must cd into its own directory"
    # A relative YUDI_GPU_BUILD must be resolved against the caller, and an
    # unset CC must default while an explicitly empty CC reports NOT_RUN.
    assert "OUT_BASE=" in text and 'case "$OUT_BASE"' in text
    assert "CC=${CC-cc}" in text
    assert "flag presence is not proof of instrumentation" in text
    for test in TEST_SOURCES:
        assert test in text, f"runner does not build {test}"
    mutation = HERE / "mutate-yudi-stage8-contract.py"
    assert mutation.is_file(), "missing mutate-yudi-stage8-contract.py"
    mutation_text = mutation.read_text(encoding="utf-8")
    assert "return 77" in mutation_text and "NOT_RUN" in mutation_text, (
        "mutation must report NOT_RUN instead of a traceback"
    )
    host = (HERE / "run-host-tests.sh").read_text(encoding="utf-8")
    assert "run-stage8-tests.sh" in host, (
        "run-host-tests.sh must call the stage8 suite"
    )
    assert 'CC="${CC:-}"' in host, (
        "run-host-tests.sh must not expand an unset CC under set -u"
    )
    assert "mutate-yudi-stage8-contract.py" in host, (
        "run-host-tests.sh must run the stage8 mutations"
    )


def check_patches() -> None:
    """Stage 8 stays out of XNU patches this round."""
    for path in sorted((ROOT / "patches").rglob("*")):
        if not path.is_file():
            continue
        text = path.read_text(encoding="utf-8", errors="ignore")
        for symbol in ENTRY_SYMBOLS + ["yudi_smmu_streams",
                                       "yudi_cp_microcode",
                                       "yudi_stage8_gate"]:
            assert symbol not in text, (
                f"{path.relative_to(ROOT)} references {symbol}: stage 8 must "
                "not change the XNU patch series"
            )


def check_docs() -> None:
    doc = (ROOT / "docs/gpu-stage8-smmu-cp-zap.md").read_text(encoding="utf-8")
    for needle in ("离线可证", "需真机", "需授权", "NOT_RUN", "release_ready",
                   "eligibility", "yudi_smmu_streams", "yudi_cp_microcode",
                   "yudi_zap_fw_load", "run-stage8-tests.sh"):
        assert needle in doc, f"docs/gpu-stage8-smmu-cp-zap.md missing {needle}"
    assert "三个" in doc


if __name__ == "__main__":
    check_modules()
    check_definitions()
    check_no_call_site()
    check_builder()
    check_runner()
    check_patches()
    check_docs()
    print("stage8 offline contract checks: PASS")
    sys.exit(0)
