#!/usr/bin/env python3
"""Host tests for scripts/yudi-gpu/apply-stage32-wiring.py.

Uses synthetic bsd_init.c fixtures only: a clean shape and a tree that already
contains a yudi_aks_run block. Checks the stage31 prerequisite, apply/check/
revert, byte-identical restore, duplicate/missing/ambiguous anchors, patch
marker refusal, incomplete blocks, CRLF handling, and LIFO coexistence with the
stage40 and stage31 insertion scripts. No real XNU tree or device is touched.
"""
from __future__ import annotations

import importlib.util
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SCRIPT = HERE / "apply-stage32-wiring.py"
STAGE31_SCRIPT = HERE / "apply-stage31-wiring.py"
STAGE40_SCRIPT = HERE / "apply-stage40-wiring.py"
PATCH = ROOT / "patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch"
SERIES = ROOT / "patches/xnu-ipados18/series"


def load_module(path: Path, name: str):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


MODULE = load_module(SCRIPT, "apply_stage32_wiring")
STAGE31 = load_module(STAGE31_SCRIPT, "apply_stage31_wiring")
STAGE40 = load_module(STAGE40_SCRIPT, "apply_stage40_wiring")
BLOCK = MODULE.STAGE32_BLOCK
BLOCK_BYTES = BLOCK.encode("utf-8")


CLEAN_BSD_INIT = """\
/*
 * Synthetic clean bsd_init.c fixture (not real XNU source).
 */
void
bsd_init(void)
{
\tint p = 1;

\tbsd_init_kprintf("bsd_do_post - done");

\tload_init_program(p);
\tlock_trace = 1;
}
"""

AKS_BSD_INIT = """\
/*
 * Synthetic bsd_init.c fixture with a yudi_aks_run block between
 * bsd_do_post and load_init_program; no stage31/32/40 block is present.
 */
void
bsd_init(void)
{
\tint p = 1;

\tbsd_init_kprintf("bsd_do_post - done");

\tif (yudi_aks_run() != 0) {
\t\tprintf("yudi-aks: run failed\\n");
\t}

\tload_init_program(p);
\tlock_trace = 1;
}
"""


class Stage32WiringScriptTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="yudi-stage32-wiring-")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)

    def fixture(self, name: str, text: str) -> Path:
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(text.encode("utf-8"))
        return path

    def run_script(self, script: Path, path: Path,
                   *args: str) -> subprocess.CompletedProcess:
        command = [sys.executable, str(script), "--file", str(path), *args]
        return subprocess.run(command, capture_output=True, text=True, check=False)

    def run_stage32(self, path: Path, *args: str) -> subprocess.CompletedProcess:
        return self.run_script(SCRIPT, path, *args)

    def run_stage31(self, path: Path, *args: str) -> subprocess.CompletedProcess:
        return self.run_script(STAGE31_SCRIPT, path, *args)

    def run_stage40(self, path: Path, *args: str) -> subprocess.CompletedProcess:
        return self.run_script(STAGE40_SCRIPT, path, *args)

    def assert_ok(self, result: subprocess.CompletedProcess) -> None:
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)

    def assert_fail(self, result: subprocess.CompletedProcess) -> None:
        self.assertNotEqual(result.returncode, 0, result.stdout)

    def stage31_tree(self, text: str = AKS_BSD_INIT) -> Path:
        path = self.fixture("stage31/bsd_init.c", text)
        self.assert_ok(self.run_stage31(path))
        return path

    def test_block_is_stage32_only_and_strictly_opt_in(self):
        self.assertIn('PE_parse_boot_argn("yudi-gmu31-xnu"', BLOCK)
        self.assertIn("&& yudi_gmu32_optin == 1", BLOCK)
        self.assertIn("yudi_gmu31_xnu_stage32", BLOCK)
        self.assertIn("__attribute__((weak_import))", BLOCK)
        self.assertIn("yudi_gmu32_attempted", BLOCK)
        self.assertIn("yudi_gmu32_retained", BLOCK)
        self.assertIn("stage32 one-shot already", BLOCK)
        self.assertIn("stage31_required=1", BLOCK)
        self.assertIn("hfi_init=1 ack_matched=1 smmu_cp_zap=0", BLOCK)
        # The block never declares or calls the stage31 entry.
        self.assertNotIn("yudi_gmu31_xnu_stage31", BLOCK)
        # No register, ring, SMMU, CP or ZAP access in the inserted text.
        for forbidden in ("CM3_SYSRESET", "HFI_CTRL_INIT", "write32",
                          "yudi_aks_run", "yudi-stage40-census",
                          "yudi_stage40_xnu_census", "smmu_write",
                          "smmu_map", "zap_register"):
            self.assertNotIn(forbidden, BLOCK)

    def test_patch_and_script_are_distinct_documented_paths(self):
        patch_text = PATCH.read_text(encoding="utf-8")
        # The clean-tree patch wires both entries; this script only stage32.
        self.assertIn("yudi_gmu31_xnu_stage31", patch_text)
        self.assertIn("yudi_gmu31_xnu_stage32", patch_text)
        self.assertNotIn("yudi_gmu31_xnu_stage31", BLOCK)
        self.assertNotEqual(BLOCK, patch_text)
        series = SERIES.read_text(encoding="utf-8")
        listed = [line.strip() for line in series.splitlines()
                  if line.strip() and not line.strip().startswith("#")]
        self.assertEqual(listed, [
            "yudi-gmu31-stage31-32-wiring.patch",
            "yudi-stage40-census-wiring.patch",
        ])
        self.assertIn("apply-stage31-wiring.py", series)
        script_text = SCRIPT.read_text(encoding="utf-8")
        self.assertIn("stage31 block is not applied immediately", script_text)
        self.assertIn("load_init_program(p);", script_text)

    def test_apply_requires_stage31_block(self):
        path = self.fixture("clean/bsd_init.c", CLEAN_BSD_INIT)
        original = path.read_bytes()
        self.assert_fail(self.run_stage32(path))
        self.assert_fail(self.run_stage32(path, "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_comment_naming_stage31_does_not_satisfy_prerequisite(self):
        text = CLEAN_BSD_INIT.replace(
            "\tload_init_program(p);\n",
            "\t/* yudi_gmu31_xnu_stage31 is wired elsewhere; see notes */\n"
            "\tload_init_program(p);\n",
        )
        path = self.fixture("comment/bsd_init.c", text)
        original = path.read_bytes()
        self.assert_fail(self.run_stage32(path))
        self.assert_fail(self.run_stage32(path, "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_stage31_block_not_adjacent_to_anchor_refused(self):
        # Applying stage40 after stage31 breaks the documented order; the
        # stage31 block is no longer immediately before the anchor.
        path = self.fixture("wrong-order/bsd_init.c", AKS_BSD_INIT)
        self.assert_ok(self.run_stage31(path))
        self.assert_ok(self.run_stage40(path))
        original = path.read_bytes()
        self.assert_fail(self.run_stage32(path))
        self.assert_fail(self.run_stage32(path, "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_check_does_not_write(self):
        path = self.stage31_tree()
        original = path.read_bytes()
        result = self.run_stage32(path, "--check")
        self.assert_ok(result)
        self.assertIn("would insert stage32 block", result.stdout)
        self.assertEqual(path.read_bytes(), original)

    def test_apply_and_revert_byte_identical(self):
        path = self.stage31_tree()
        original = path.read_bytes()
        anchor = original.index(b"load_init_program(p);")
        line_start = original.rfind(b"\n", 0, anchor) + 1
        self.assert_ok(self.run_stage32(path))
        applied = path.read_bytes()
        self.assertEqual(applied,
                         original[:line_start] + BLOCK_BYTES + original[line_start:])
        self.assertEqual(applied.count(BLOCK_BYTES), 1)
        self.assertEqual(applied.count(b"load_init_program(p);"), 1)
        self.assertIn(b"yudi_gmu31_xnu_stage32", applied)
        # The stage31 block is untouched and stays above the stage32 block.
        self.assertLess(applied.index(b"yudi_gmu31_xnu_stage31"),
                        applied.index(b"yudi_gmu31_xnu_stage32"))

        self.assert_ok(self.run_stage32(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), applied)

        self.assert_ok(self.run_stage32(path, "--revert"))
        self.assertEqual(path.read_bytes(), original)

    def test_duplicate_apply_refused(self):
        path = self.stage31_tree()
        self.assert_ok(self.run_stage32(path))
        applied = path.read_bytes()
        self.assert_fail(self.run_stage32(path))
        self.assert_fail(self.run_stage32(path, "--check"))
        self.assertEqual(path.read_bytes(), applied)
        self.assertEqual(applied.count(BLOCK_BYTES), 1)

    def test_missing_anchor_fail_closed(self):
        path = self.stage31_tree()
        data = path.read_bytes().replace(b"\tload_init_program(p);\n", b"", 1)
        self.assertNotIn(b"load_init_program(p);", data)
        path.write_bytes(data)
        original = path.read_bytes()
        self.assert_fail(self.run_stage32(path))
        self.assert_fail(self.run_stage32(path, "--check"))
        self.assert_fail(self.run_stage32(path, "--revert"))
        self.assertEqual(path.read_bytes(), original)

    def test_duplicate_anchor_fail_closed(self):
        path = self.stage31_tree()
        data = path.read_bytes().replace(
            b"\tload_init_program(p);\n",
            b"\tload_init_program(p);\n\tload_init_program(p);\n", 1)
        path.write_bytes(data)
        original = path.read_bytes()
        self.assert_fail(self.run_stage32(path))
        self.assert_fail(self.run_stage32(path, "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_patch_wired_tree_refuses_script(self):
        # A tree that already carries the stage31+32 patch must be left alone.
        text = CLEAN_BSD_INIT.replace(
            "\tload_init_program(p);\n",
            "\tif (yudi_gmu31_xnu_stage32() != 0) {\n"
            "\t\tprintf(\"yudi-gmu31: stage32 rc\\n\");\n"
            "\t}\n"
            "\tload_init_program(p);\n",
        )
        path = self.fixture("patch/bsd_init.c", text)
        original = path.read_bytes()
        self.assert_fail(self.run_stage32(path))
        self.assert_fail(self.run_stage32(path, "--check"))
        self.assert_fail(self.run_stage32(path, "--revert"))
        self.assert_fail(self.run_stage32(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_existing_marker_refuses_apply_and_rejects_partial_revert(self):
        path = self.stage31_tree()
        data = path.read_bytes().replace(
            b"\tload_init_program(p);\n",
            b"\t/* existing yudi_gmu32_optin marker */\n"
            b"\tload_init_program(p);\n", 1)
        path.write_bytes(data)
        original = path.read_bytes()
        self.assert_fail(self.run_stage32(path))
        self.assert_fail(self.run_stage32(path, "--check"))
        self.assert_fail(self.run_stage32(path, "--revert"))
        self.assert_fail(self.run_stage32(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_incomplete_block_revert_fail_closed(self):
        path = self.stage31_tree()
        self.assert_ok(self.run_stage32(path))
        corrupted = path.read_bytes().replace(
            b"\t\t\t\t\tprintf(\"yudi-gmu31: stage32 entry absent; retained=1\\n\");\n",
            b"", 1)
        self.assertNotEqual(corrupted, path.read_bytes())
        path.write_bytes(corrupted)
        self.assert_fail(self.run_stage32(path, "--revert"))
        self.assert_fail(self.run_stage32(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), corrupted)

    def test_revert_not_applied_fail_closed(self):
        path = self.stage31_tree()
        original = path.read_bytes()
        self.assert_fail(self.run_stage32(path, "--revert"))
        self.assert_fail(self.run_stage32(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_crlf_roundtrip_preserves_bytes(self):
        path = self.fixture("crlf/bsd_init.c",
                            AKS_BSD_INIT.replace("\n", "\r\n"))
        self.assert_ok(self.run_stage31(path))
        original = path.read_bytes()
        self.assert_ok(self.run_stage32(path))
        applied = path.read_bytes()
        expected_block = BLOCK.replace("\n", "\r\n").encode("utf-8")
        self.assertIn(expected_block, applied)
        self.assertNotIn(b"\n", applied.replace(b"\r\n", b""))
        self.assert_ok(self.run_stage32(path, "--revert"))
        self.assertEqual(path.read_bytes(), original)

    def test_coexists_with_stage40_and_stage31_in_lifo_order(self):
        path = self.fixture("both/bsd_init.c", AKS_BSD_INIT)
        original = path.read_bytes()

        # Apply oldest first, newest last; revert newest first.
        self.assert_ok(self.run_stage40(path))
        with_stage40 = path.read_bytes()
        self.assert_ok(self.run_stage31(path))
        with_both = path.read_bytes()
        self.assert_ok(self.run_stage32(path))
        with_all = path.read_bytes()
        self.assertEqual(with_all.count(STAGE40.STAGE40_BLOCK.encode("utf-8")), 1)
        self.assertEqual(with_all.count(STAGE31.STAGE31_BLOCK.encode("utf-8")), 1)
        self.assertEqual(with_all.count(BLOCK_BYTES), 1)
        self.assertLess(with_all.index(b"yudi_stage40_xnu_census"),
                        with_all.index(b"yudi_gmu31_xnu_stage31"))
        self.assertLess(with_all.index(b"yudi_gmu31_xnu_stage31"),
                        with_all.index(b"yudi_gmu31_xnu_stage32"))

        # Out-of-order reverts are refused and leave the file untouched.
        self.assert_fail(self.run_stage31(path, "--revert"))
        self.assertEqual(path.read_bytes(), with_all)
        self.assert_fail(self.run_stage40(path, "--revert"))
        self.assertEqual(path.read_bytes(), with_all)
        self.assertEqual(with_both, with_all.replace(BLOCK_BYTES, b""))

        self.assert_ok(self.run_stage32(path, "--revert", "--check"))
        self.assert_ok(self.run_stage32(path, "--revert"))
        self.assertEqual(path.read_bytes(), with_both)
        self.assert_ok(self.run_stage31(path, "--revert"))
        self.assertEqual(path.read_bytes(), with_stage40)
        self.assert_ok(self.run_stage40(path, "--revert"))
        self.assertEqual(path.read_bytes(), original)


def main() -> int:
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(
        Stage32WiringScriptTests)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    if not result.wasSuccessful():
        return 1
    print("PASS: stage32 wiring insertion script tests")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
