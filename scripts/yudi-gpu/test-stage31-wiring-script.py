#!/usr/bin/env python3
"""Host tests for scripts/yudi-gpu/apply-stage31-wiring.py.

Uses synthetic bsd_init.c fixtures only: a clean shape and a tree that already
contains a yudi_aks_run block. Checks apply/check/revert, byte-identical
restore, duplicate/missing/ambiguous anchors, existing markers (including a
tree that already carries stage32 wiring), incomplete blocks, CRLF handling,
coexistence with the stage40 insertion script, and that the inserted block
carries only the stage31 entry. No real XNU tree or device is touched.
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
SCRIPT = HERE / "apply-stage31-wiring.py"
STAGE40_SCRIPT = HERE / "apply-stage40-wiring.py"
PATCH = ROOT / "patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch"
SERIES = ROOT / "patches/xnu-ipados18/series"


def load_module(path: Path, name: str):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


MODULE = load_module(SCRIPT, "apply_stage31_wiring")
STAGE40 = load_module(STAGE40_SCRIPT, "apply_stage40_wiring")
BLOCK = MODULE.STAGE31_BLOCK
BLOCK_BYTES = BLOCK.encode("utf-8")
STAGE40_BLOCK = STAGE40.STAGE40_BLOCK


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
 * bsd_do_post and load_init_program; no stage31/32 block is present.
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


class Stage31WiringScriptTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="yudi-stage31-wiring-")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)

    def fixture(self, name: str, text: str) -> Path:
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(text.encode("utf-8"))
        return path

    def run_script(self, path: Path, *args: str) -> subprocess.CompletedProcess:
        command = [sys.executable, str(SCRIPT), "--file", str(path), *args]
        return subprocess.run(command, capture_output=True, text=True, check=False)

    def run_stage40(self, path: Path, *args: str) -> subprocess.CompletedProcess:
        command = [sys.executable, str(STAGE40_SCRIPT), "--file", str(path), *args]
        return subprocess.run(command, capture_output=True, text=True, check=False)

    def assert_ok(self, result: subprocess.CompletedProcess) -> None:
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)

    def assert_fail(self, result: subprocess.CompletedProcess) -> None:
        self.assertNotEqual(result.returncode, 0, result.stdout)

    def test_block_is_stage31_only_and_strictly_opt_in(self):
        self.assertIn('PE_parse_boot_argn("yudi-gmu31-xnu"', BLOCK)
        self.assertIn("&& yudi_gmu31_optin == 1", BLOCK)
        self.assertIn("yudi_gmu31_xnu_stage31", BLOCK)
        self.assertIn("__attribute__((weak_import))", BLOCK)
        self.assertIn("yudi_gmu31_attempted", BLOCK)
        self.assertIn("yudi_gmu31_retained", BLOCK)
        self.assertIn("one-shot already", BLOCK)
        self.assertIn("stage32=unwired", BLOCK)
        self.assertIn("stage31_release_eligible=0", BLOCK)
        # Only exact 1 enables entry: the boot-arg condition itself must not
        # use a looser comparison such as != 0 / > 0 / >= 1.
        boot_arg_lines = [line for line in BLOCK.splitlines()
                          if "PE_parse_boot_argn(\"yudi-gmu31-xnu\"" in line
                          or "yudi_gmu31_optin" in line]
        boot_arg_condition = "\n".join(
            line for line in boot_arg_lines if "==" in line or "!=" in line)
        self.assertIn("== 1", boot_arg_condition)
        for looser in ("!= 0", ">= 1", "> 0", "!= 1"):
            self.assertNotIn(looser, boot_arg_condition)
        # stage32 is neither declared nor called by this candidate block.
        self.assertNotIn("yudi_gmu31_xnu_stage32", BLOCK)
        # The block itself performs no register write and no HFI/CM3 access.
        for forbidden in ("CM3_SYSRESET", "HFI_CTRL_INIT", "write32",
                          "yudi_aks_run", "yudi-stage40-census",
                          "yudi_stage40_xnu_census"):
            self.assertNotIn(forbidden, BLOCK)

    def test_patch_and_script_are_distinct_documented_paths(self):
        patch_text = PATCH.read_text(encoding="utf-8")
        # The clean-tree patch wires both entries; this script must not.
        self.assertIn("yudi_gmu31_xnu_stage32", patch_text)
        self.assertNotIn("yudi_gmu31_xnu_stage32", BLOCK)
        # The block must not be a silent copy of the patch additions.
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
        self.assertIn("stage32", script_text)
        self.assertIn("load_init_program(p);", script_text)

    def test_check_clean_shape_does_not_write(self):
        path = self.fixture("clean/bsd_init.c", CLEAN_BSD_INIT)
        original = path.read_bytes()
        result = self.run_script(path, "--check")
        self.assert_ok(result)
        self.assertIn("would insert stage31 block", result.stdout)
        self.assertEqual(path.read_bytes(), original)

    def test_apply_and_revert_clean_shape_byte_identical(self):
        path = self.fixture("clean/bsd_init.c", CLEAN_BSD_INIT)
        original = path.read_bytes()
        anchor = original.index(b"load_init_program(p);")
        line_start = original.rfind(b"\n", 0, anchor) + 1
        self.assert_ok(self.run_script(path))
        applied = path.read_bytes()
        self.assertEqual(applied,
                         original[:line_start] + BLOCK_BYTES + original[line_start:])
        self.assertEqual(applied.count(BLOCK_BYTES), 1)
        self.assertEqual(applied.count(b"load_init_program(p);"), 1)
        self.assertIn(b"yudi_gmu31_xnu_stage31", applied)
        self.assertNotIn(b"yudi_gmu31_xnu_stage32", applied)

        self.assert_ok(self.run_script(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), applied)

        self.assert_ok(self.run_script(path, "--revert"))
        self.assertEqual(path.read_bytes(), original)

    def test_aks_shape_check_apply_revert_byte_identical(self):
        path = self.fixture("aks/bsd_init.c", AKS_BSD_INIT)
        original = path.read_bytes()
        anchor = original.index(b"load_init_program(p);")
        line_start = original.rfind(b"\n", 0, anchor) + 1

        self.assert_ok(self.run_script(path, "--check"))
        self.assertEqual(path.read_bytes(), original)

        self.assert_ok(self.run_script(path))
        applied = path.read_bytes()
        self.assertEqual(applied,
                         original[:line_start] + BLOCK_BYTES + original[line_start:])
        self.assertLess(applied.index(b"yudi_aks_run"),
                        applied.index(b"yudi_gmu31_xnu_stage31"))
        self.assertEqual(applied.count(b"load_init_program(p);"), 1)
        self.assertNotIn(b"yudi_gmu31_xnu_stage32", applied)

        self.assert_ok(self.run_script(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), applied)
        self.assert_ok(self.run_script(path, "--revert"))
        self.assertEqual(path.read_bytes(), original)

    def test_duplicate_apply_refused(self):
        path = self.fixture("clean/bsd_init.c", CLEAN_BSD_INIT)
        self.assert_ok(self.run_script(path))
        applied = path.read_bytes()
        self.assert_fail(self.run_script(path))
        self.assert_fail(self.run_script(path, "--check"))
        self.assertEqual(path.read_bytes(), applied)
        self.assertEqual(applied.count(BLOCK_BYTES), 1)

    def test_missing_anchor_fail_closed(self):
        text = CLEAN_BSD_INIT.replace("\tload_init_program(p);\n", "")
        self.assertNotIn("load_init_program(p);", text)
        path = self.fixture("missing/bsd_init.c", text)
        original = path.read_bytes()
        self.assert_fail(self.run_script(path))
        self.assert_fail(self.run_script(path, "--check"))
        self.assert_fail(self.run_script(path, "--revert"))
        self.assertEqual(path.read_bytes(), original)

    def test_duplicate_anchor_fail_closed(self):
        text = CLEAN_BSD_INIT.replace(
            "\tload_init_program(p);\n",
            "\tload_init_program(p);\n\tload_init_program(p);\n",
        )
        path = self.fixture("duplicate/bsd_init.c", text)
        original = path.read_bytes()
        self.assert_fail(self.run_script(path))
        self.assert_fail(self.run_script(path, "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_stage32_wired_tree_refuses_stage31_script(self):
        # A tree that already carries the stage31+32 patch must not get the
        # stage31-only block on top: stage32 wiring is a different path.
        text = CLEAN_BSD_INIT.replace(
            "\tload_init_program(p);\n",
            "\tif (yudi_gmu31_xnu_stage32() != 0) {\n"
            "\t\tprintf(\"yudi-gmu31: stage32 rc\\n\");\n"
            "\t}\n"
            "\tload_init_program(p);\n",
        )
        path = self.fixture("stage32/bsd_init.c", text)
        original = path.read_bytes()
        self.assert_fail(self.run_script(path))
        self.assert_fail(self.run_script(path, "--check"))
        self.assert_fail(self.run_script(path, "--revert"))
        self.assert_fail(self.run_script(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_existing_marker_refuses_apply_and_rejects_partial_revert(self):
        marker_text = CLEAN_BSD_INIT.replace(
            "\tload_init_program(p);\n",
            "\t/* existing yudi-gmu31-xnu marker */\n"
            "\tload_init_program(p);\n",
        )
        path = self.fixture("marker/bsd_init.c", marker_text)
        original = path.read_bytes()
        self.assert_fail(self.run_script(path))
        self.assert_fail(self.run_script(path, "--check"))
        self.assert_fail(self.run_script(path, "--revert"))
        self.assert_fail(self.run_script(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_incomplete_block_revert_fail_closed(self):
        path = self.fixture("incomplete/bsd_init.c", AKS_BSD_INIT)
        self.assert_ok(self.run_script(path))
        corrupted = path.read_bytes().replace(
            b"\t\t\t}\n\t\t}\n\t}\n#endif\n", b"", 1)
        self.assertNotEqual(corrupted, path.read_bytes())
        path.write_bytes(corrupted)
        self.assert_fail(self.run_script(path, "--revert"))
        self.assert_fail(self.run_script(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), corrupted)

    def test_revert_not_applied_fail_closed(self):
        path = self.fixture("clean/bsd_init.c", CLEAN_BSD_INIT)
        original = path.read_bytes()
        self.assert_fail(self.run_script(path, "--revert"))
        self.assert_fail(self.run_script(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_crlf_roundtrip_preserves_bytes(self):
        text = AKS_BSD_INIT.replace("\n", "\r\n")
        path = self.fixture("crlf/bsd_init.c", text)
        original = path.read_bytes()
        self.assert_ok(self.run_script(path))
        applied = path.read_bytes()
        expected_block = BLOCK.replace("\n", "\r\n").encode("utf-8")
        self.assertIn(expected_block, applied)
        self.assertNotIn(b"\n", applied.replace(b"\r\n", b""))
        self.assert_ok(self.run_script(path, "--revert"))
        self.assertEqual(path.read_bytes(), original)

    def test_coexists_with_stage40_in_lifo_order(self):
        path = self.fixture("both/bsd_init.c", AKS_BSD_INIT)
        original = path.read_bytes()

        # Older block first, newer block second; revert newest first.
        self.assert_ok(self.run_stage40(path))
        with_stage40 = path.read_bytes()
        self.assert_ok(self.run_script(path))
        with_both = path.read_bytes()
        self.assertEqual(with_both.count(STAGE40_BLOCK.encode("utf-8")), 1)
        self.assertEqual(with_both.count(BLOCK_BYTES), 1)
        self.assertLess(with_both.index(b"yudi_stage40_xnu_census"),
                        with_both.index(b"yudi_gmu31_xnu_stage31"))

        # Out-of-order revert is refused, leaving the file untouched.
        self.assert_fail(self.run_stage40(path, "--revert"))
        self.assertEqual(path.read_bytes(), with_both)
        self.assertEqual(with_stage40, path.read_bytes().replace(BLOCK_BYTES, b""))

        self.assert_ok(self.run_script(path, "--revert", "--check"))
        self.assert_ok(self.run_script(path, "--revert"))
        self.assertEqual(path.read_bytes(), with_stage40)
        self.assert_ok(self.run_stage40(path, "--revert"))
        self.assertEqual(path.read_bytes(), original)


def main() -> int:
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(
        Stage31WiringScriptTests)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    if not result.wasSuccessful():
        return 1
    print("PASS: stage31 wiring insertion script tests")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
