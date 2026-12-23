#!/usr/bin/env python3
"""Static anti-forgery gate for the yudi stage31 honest path.

The 2026-12-19 device boot saw `stage31 rc=-3 prepared=0`, so this stage adds
observability only: no CM3 release, no HFI, no ready bit. This gate keeps it
that way by scanning the production sources in scripts/yudi-gpu/ and refusing
the five shapes that would turn an honest "not prepared" into a fake success.

Rules (a red line names one rule id):

  test-symbol        a production file references a yudi_*_test_* symbol. Test
                     entry points may only live in the host-test seam, never in
                     a symbol the kernel link can resolve.
  host-test-seam     a YUDI_*HOST_TEST macro is defined by a production file, or
                     used outside a conditional guard, or a (file, macro) pair
                     appears that is not in SEAM_BASELINE. Production builds
                     never define these macros; a new pair is a new back door.
  ready-mask-write   the owner registry is written outside yudi_gmu31_ready.c,
                     yudi_gmu31_ready_report() is called by a non-owner, or a
                     ready mask is assigned a constant outside READY_BASELINE.
                     Only an owner may report its own bit; OWNER_REPORTERS lists
                     the one file allowed to report, and it must name exactly
                     its own bit.
  clock-ready-write  the read-only clock producers (yudi_gmu31_clock_ready*.c/
                     .h/.cpp and yudi_gmu31_clk_read_ext*.c/.h/.cpp) are
                     read-only: no write32/IOWrite/writel/memcpy token, no store
                     through the mapped `words` pointer, and no non-read-only
                     mapping in their glue. The CLOCK readiness producer's only
                     side effect is the owner report, which the rule above pins
                     to one bit; the observation extension has no report path at
                     all.
  prepared-forgery   the production glue assigns a nonzero literal to prepared
                     (decimal, hex or suffixed) or has platform_prepared()
                     return a literal 1. `prepared` may only come from a
                     validator that checked every fact.
  boot-arg-default   a production file enables yudi-gmu31-xnu=1,
                     yudi-gmu31-cm3-release=1 or yudi-gmu31-cx-read=1 by
                     default (a literal "=1" boot argument, or a failed
                     PE_parse_boot_argn() that still answers enabled).
  cx-read-write      the CX read-only snapshot (yudi_gmu31_cx_read*.c/.h/.cpp)
                     grows a write shape: a write32/IOWrite/writel/memcpy_toio
                     token, a memcpy/memset family call, a store or
                     increment/shift-assign through the mapped `words` pointer,
                     or a .map() call in the glue without kIOMapReadOnly. This
                     path must stay read32-only; the behavioural test also
                     asserts a zero write count, but a static rule keeps the
                     shape out of the kernel link in the first place.
  cx-enable-write    the CX enable path (yudi_gmu31_cx_enable*.c/.h/.cpp) is
                     allowed exactly one store shape: the body of the glue's
                     write32_mapped() callback. A store anywhere else, a
                     memcpy/memset/IOWrite/writel token, or a kIOMapReadOnly
                     mapping in that glue is red. The read-only rule above is
                     unchanged, so the read path cannot inherit this exemption.
  cx-enable-order    the enable core must textually test HW_CONTROL before it
                     issues the GDSCR write, so a mutant cannot write a domain
                     hardware already owns.
  clock-write-store  the stage31 clock write candidate
                     (yudi_gmu31_clock_write*.c/.h/.cpp) may store only inside
                     the glue's write32_mapped() callback: a store through the
                     mapped window elsewhere, a whole-pointer store, or any
                     memcpy/memset/IOWrite/writel shape is red. The core keeps
                     its only writes behind the caller's callback.
  clock-write-map    in that glue every `windows.*_read = map_window(...)`
                     statement must carry kIOMapReadOnly and every
                     `windows.*_write = map_window(...)` statement must not, with
                     exactly two of each. Reads therefore cannot store and the
                     writable view exists only for the two board windows the
                     sequence must write.
  clock-write-lazy   the glue's writable views may be created only inside
                     writable_for(); created up front they would ask for write
                     permission even when a gate stops the run before S1
  clock-write-g6     the core must still contain the exact CX HW_CTRL
                     permission gate (0x953c bit31) that returns G6_CX_NOT_ON, so
                     the one gate that permits any write at all cannot be
                     deleted while the rest of the sequence stays.

The scanner is textual: it reads comment-stripped source, ignores the body of a
HOST_TEST conditional (production never compiles it) and never executes code.
It cannot prove the absence of every forgery: a store reached through an alias
(`uint32_t *p = words; p[0] = ...`) or through a macro wrapper is not visible to
a text rule. Zero writes in the read-only path are established by three things
together - the core's read32-only entry points, the host test's fake-MMIO write
counter staying 0, and the kIOMapReadOnly mapping - not by this rule alone.
The enable path's single write is established by its host test's exact
count/offset/value assertions plus this rule. It fails a merge on the shapes
these stages would otherwise be tempted to write.

Usage: check-stage31-no-forgery.py [--root DIR] [--list-sources] [--quiet]
Exit codes: 0 clean, 1 violations, 2 usage error.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

# Baseline of host-test seams that already exist in this repository and belong
# to other stages. Production builds never define these macros and the
# guarded bodies are removed before any other rule runs; the baseline exists so
# a *new* seam is red while the recorded ones stay auditable. Adding an entry
# requires the same commit to explain why the seam cannot fake a ready bit.
SEAM_BASELINE = {
    ("yudi_gmu31_board_archive.c", "YUDI_GMU31_ARCHIVE_HOST_TEST"),
    ("yudi_gmu31_board_archive.h", "YUDI_GMU31_ARCHIVE_HOST_TEST"),
    ("yudi_gmu31_ready.c", "YUDI_GMU31_READY_HOST_TEST"),
    ("yudi_gmu31_ready.h", "YUDI_GMU31_READY_HOST_TEST"),
    ("yudi_rpmh_adapter.c", "YUDI_RPMH_ADAPTER_HOST_TEST"),
    ("yudi_rpmh_adapter.h", "YUDI_RPMH_ADAPTER_HOST_TEST"),
    ("yudi_stage40_board_archive.c", "YUDI_STAGE40_BOARD_HOST_TEST"),
    ("yudi_stage40_board_archive.h", "YUDI_STAGE40_BOARD_HOST_TEST"),
    ("yudi_stage40_census_adapter.c", "YUDI_STAGE40_CENSUS_ADAPTER_HOST_TEST"),
    ("yudi_gmu31_gate.c", "YUDI_IRS_HOST_TEST_READINESS"),
    ("yudi_gmu31_gate.c", "YUDI_IRS_HOST_TEST_SEAM"),
    ("yudi_icc_release_source.c", "YUDI_IRS_HOST_TEST_READINESS"),
    ("yudi_icc_release_source.c", "YUDI_IRS_HOST_TEST_SEAM"),
}

# Test symbols defined outside a HOST_TEST guard would be part of the production
# link. Both entries below sit inside their own guard; they are listed only to
# make a *new* unguarded one red.
TEST_SYMBOL_BASELINE = set()

# Constant ready masks that a reviewer already accepted. The stage5 validator
# passes the v1 core a full mask on purpose so the v1 evaluator cannot report a
# prerequisite error; stage5 immediately enforces the owner registry itself
# (yudi_gmu31_stage5.c core_evaluate()).
READY_BASELINE = {
    ("yudi_gmu31_stage5.c", "ready_mask = YUDI_GMU31_PLATFORM_READY_ALL;"),
}

# Files that adapt the production platform to the stage31 archive. They may read
# and report `prepared`, never set it.
GLUE_FILES = {
    "yudi_gmu31_board_archive.c",
    "yudi_gmu31_diag.c",
    "yudi_gmu_log31.c",
    "yudi_gmu31_platform_xnu.cpp",
    "yudi_gmu31_xnu.c",
}

REGISTRY_FILE = "yudi_gmu31_ready.c"
REGISTRY_HEADER = "yudi_gmu31_ready.h"

# Registered production owner reporters. Each file may report ONLY its own
# single bit after its freestanding evaluator confirms every required fact.
OWNER_REPORTERS = {
    "yudi_gmu31_clock_ready_xnu.cpp": "YUDI_GMU31_READY_CLOCK",
    "yudi_gmu31_power_ready_xnu.cpp": "YUDI_GMU31_READY_POWER",
    "yudi_gmu31_rpmh_ready_xnu.cpp": "YUDI_GMU31_READY_RPMH",
    "yudi_gmu31_icc_ready_xnu.cpp": "YUDI_GMU31_READY_ICC_RELEASE",
    "yudi_gmu31_smmu_ready_xnu.cpp": "YUDI_GMU31_READY_SMMU",
    "yudi_gmu31_prepare_ready_xnu.cpp": "YUDI_GMU31_READY_GMU_PREPARE",
}

TEST_SYMBOL = re.compile(r"\byudi_[A-Za-z0-9_]*_test_[A-Za-z0-9_]*")
HOST_TEST_MACRO = re.compile(r"YUDI_[A-Z0-9_]*HOST_TEST[A-Z0-9_]*")
REGISTRY_WRITE = re.compile(r"\bgReadyMask\b\s*(?:[|&^+\-*/]?=)")
REGISTRY_REPORT = re.compile(r"\byudi_gmu31_ready_report\s*\(")
READY_CONSTANT = re.compile(
    r"\bready_mask\s*=\s*"
    r"(?:YUDI_GMU31_(?:PLATFORM_)?READY_ALL|\d+u?|0x[0-9a-fA-F]+u?)\s*;"
)
PREPARED_ASSIGN = re.compile(
    r"\bprepared\s*=\s*(0[xX][0-9a-fA-F]+|[0-9]+)[uUlL]*\b"
)
PLATFORM_PREPARED = re.compile(r"\bplatform_prepared\s*\([^;{]*\)\s*\{")
RETURN_ONE = re.compile(r"\breturn\s+([1-9][0-9]*)\s*;")
DEFAULT_BOOT_ARG = re.compile(
    r"yudi-gmu31-(?:xnu|cm3-release|cx-read|clock-write)\s*=\s*[1-9][0-9]*")
PARSE_BOOT_ARG = re.compile(r"!\s*PE_parse_boot_argn\s*\(")

# The CX snapshot path is read32-only. These files may not grow a write call,
# a store through the mapped window pointer, or a non-read-only mapping.
CX_READ_PREFIX = "yudi_gmu31_cx_read"
CX_READ_GLUE = "yudi_gmu31_cx_read_xnu.cpp"
CX_READ_WRITE_TOKEN = re.compile(
    r"\b(?:write32|write64|IOWrite32|IOWrite64|writel|iowrite32|memcpy_toio|"
    r"store32|mmio_write|__builtin_memcpy|__builtin_memset|__builtin_memmove|"
    r"memcpy|memset|memmove)\b")
CX_READ_MMIO_STORE = re.compile(
    r"\bwords\s*\[[^\]]*\]\s*(?:\+\+|--|<<=|>>=|[|&^+\-*/]?=(?!=))")
CX_READ_MMIO_PREFIX = re.compile(r"(?:\+\+|--)\s*words\s*\[")
# A whole-pointer store, but not the `volatile uint32_t *words = ...` binding.
CX_READ_POINTER_STORE = re.compile(r"(?<!uint32_t )\*\s*words\s*=(?!=)")
CX_READ_MAP_CALL = re.compile(r"(?:->|\.)\s*map\s*\(")

# The CX enable path is allowed exactly one store: the body of the glue's
# write32_mapped() callback. Everything else that could reach the window is red.
CX_ENABLE_PREFIX = "yudi_gmu31_cx_enable"
CX_ENABLE_CORE = "yudi_gmu31_cx_enable.c"
CX_ENABLE_GLUE = "yudi_gmu31_cx_enable_xnu.cpp"
CX_ENABLE_STORE_FUNCTION = "write32_mapped"
CX_ENABLE_FORBIDDEN_TOKEN = re.compile(
    r"\b(?:write64|IOWrite32|IOWrite64|writel|iowrite32|memcpy_toio|store32|"
    r"mmio_write|__builtin_memcpy|__builtin_memset|__builtin_memmove|"
    r"memcpy|memset|memmove)\b")
CX_ENABLE_BUSY_GATE = "YUDI_GMU31_CX_EN_HW_CONTROL"
# The call, not the null-check mention of the callback field.
CX_ENABLE_WRITE_CALL = re.compile(r"ops->write32\s*\(")

# The CLOCK readiness producer is read-only: it may not name a store, a delay
# or a non-read-only mapping. Its only side effect is the owner report, which
# the ready-mask rule pins to YUDI_GMU31_READY_CLOCK in the glue file.
# The read-only observation extension shares the same prohibition under its own
# prefix and has no report path at all.
CLOCK_READY_PREFIX = "yudi_gmu31_clock_ready"
CLOCK_READY_GLUE = "yudi_gmu31_clock_ready_xnu.cpp"
CLK_READ_EXT_PREFIX = "yudi_gmu31_clk_read_ext"
CLK_READ_EXT_GLUE = "yudi_gmu31_clk_read_ext_xnu.cpp"
CLOCK_READ_ONLY_GLUES = (CLOCK_READY_GLUE, CLK_READ_EXT_GLUE)
CLOCK_READY_DELAY_TOKEN = re.compile(
    r"\b(?:IODelay|delay_us|udelay|mdelay|wait_us|spin_us)\b")

# The clock write candidate is allowed exactly one store: the body of the glue's
# write32_mapped() callback. Its reads go through kIOMapReadOnly views, and its
# writable views exist only for the two board windows it must write.
CLOCK_WRITE_PREFIX = "yudi_gmu31_clock_write"
CLOCK_WRITE_CORE = "yudi_gmu31_clock_write.c"
CLOCK_WRITE_GLUE = "yudi_gmu31_clock_write_xnu.cpp"
CLOCK_WRITE_STORE_FUNCTION = "write32_mapped"
CLOCK_WRITE_LAZY_FUNCTION = "writable_for"
CLOCK_WRITE_BOOT_FUNCTION = "yudi_gmu31_clock_write_boot"
CLOCK_WRITE_MAP_FUNCTION = "map_window"
CLOCK_WRITE_READ_VIEWS = 2
CLOCK_WRITE_WRITE_VIEWS = 2
CLOCK_WRITE_MAP_CALL = re.compile(r"\b" + CLOCK_WRITE_MAP_FUNCTION + r"\s*\(")
CLOCK_WRITE_G6_GATE = re.compile(
    r"if\s*\(\s*!cx_read\s*\|\|\s*\(cx_hw_ctrl\s*&\s*"
    r"YUDI_GMU31_CLK_WRITE_PWR_ON\s*\)\s*==\s*0u\s*\)\s*"
    r"return\s+\(int\)YUDI_GMU31_CLK_WRITE_GATE_G6_CX_NOT_ON\s*;")

DIRECTIVE = re.compile(r"^\s*#\s*(if|ifdef|ifndef|elif|else|endif|define|undef)\b(.*)$")

SOURCE_SUFFIXES = (".c", ".cpp", ".h")


def is_production_source(path: Path) -> bool:
    name = path.name
    if name.startswith("test_"):
        return False
    if name.endswith("_test.c") or name.endswith("_test.h"):
        return False
    if "_stub." in name:
        return False
    return name.endswith(SOURCE_SUFFIXES)


def strip_comments(text: str) -> str:
    """Replaces C/C++ comments with spaces, keeping every newline and offset."""
    out = []
    index = 0
    length = len(text)
    while index < length:
        char = text[index]
        if char == "/" and text.startswith("//", index):
            end = text.find("\n", index)
            if end < 0:
                end = length
            out.append(" " * (end - index))
            index = end
        elif char == "/" and text.startswith("/*", index):
            end = text.find("*/", index + 2)
            end = length if end < 0 else end + 2
            out.append("".join("\n" if c == "\n" else " " for c in text[index:end]))
            index = end
        elif char in "\"'":
            quote = char
            end = index + 1
            while end < length:
                if text[end] == "\\":
                    end += 2
                    continue
                if text[end] == quote:
                    end += 1
                    break
                if text[end] == "\n":
                    break
                end += 1
            out.append(text[index:end])
            index = end
        else:
            out.append(char)
            index += 1
    return "".join(out)


class Source:
    """One production file split into a raw view and the production view."""

    def __init__(self, path: Path):
        self.path = path
        self.lines = strip_comments(path.read_text(encoding="utf-8")).splitlines()
        self.removed = set()
        self.seams = []  # (line number, macro, guarded, is_define)
        self._scan_preprocessor()

    def _logical_directives(self):
        # A #if whose condition continues on backslash-newline lines is one
        # logical directive: the HOST_TEST macro may sit on a continuation.
        directives = []
        index = 0
        while index < len(self.lines):
            line = self.lines[index]
            if DIRECTIVE.match(line):
                start = index + 1
                text = line
                while text.rstrip().endswith("\\") and index + 1 < len(self.lines):
                    index += 1
                    text = text.rstrip()[:-1] + " " + self.lines[index]
                directives.append((start, index + 1, text))
            index += 1
        return directives

    def _scan_once(self, host_macros):
        """Removes host-test branches. A branch also counts as a host branch
        when its guard names a macro that a host branch defined (the repository
        derives YUDI_GMU31_TEST_SEAM_BUILD from the three seam macros)."""
        stack = []
        ranges = []
        derived = set()
        directives = self._logical_directives()

        for start, end, text in directives:
            keyword = DIRECTIVE.match(text).group(1)
            if keyword in ("if", "ifdef", "ifndef"):
                host = "HOST_TEST" in text or any(
                    re.search(rf"\b{re.escape(macro)}\b", text)
                    for macro in host_macros
                )
                stack.append({"start": start, "host": host, "removed": host})
            elif keyword in ("elif", "else") and stack:
                top = stack[-1]
                if top["host"] and top["removed"]:
                    ranges.append((top["start"], start))
                    top["removed"] = False
            elif keyword == "endif" and stack:
                top = stack.pop()
                if top["removed"]:
                    ranges.append((top["start"], end))

        removed = set()
        for start, end in ranges:
            removed.update(range(start, end + 1))
        for number in sorted(removed):
            match = DIRECTIVE.match(self.lines[number - 1])
            if match and match.group(1) == "define":
                words = match.group(2).split()
                if words:
                    derived.add(words[0])
        return removed, derived

    def _scan_preprocessor(self):
        # Production never defines the host-test macros, so every branch they
        # guard is dead code and is removed from the production view. The
        # fixed point resolves macros derived from them.
        host_macros = set()
        removed = set()
        for _ in range(4):
            removed, derived = self._scan_once(host_macros)
            if derived <= host_macros:
                break
            host_macros |= derived
        self.removed = removed
        self.seams = []
        for number, line in enumerate(self.lines, 1):
            if "HOST_TEST" not in line:
                continue
            is_define = re.match(r"^\s*#\s*define\b", line) is not None
            for macro in HOST_TEST_MACRO.findall(line):
                self.seams.append((number, macro, is_define))

    def production_lines(self):
        for number, line in enumerate(self.lines, 1):
            if number in self.removed:
                continue
            yield number, line

    def production_view(self):
        """(text, offsets) where offsets maps a text offset to a real line."""
        ordered = list(self.production_lines())
        offsets = []
        offset = 0
        for number, line in ordered:
            offsets.append((offset, number))
            offset += len(line) + 1
        return "\n".join(line for _, line in ordered), offsets


def line_at_offset(offsets, offset):
    low, high = 0, len(offsets) - 1
    while low < high:
        middle = (low + high + 1) // 2
        if offsets[middle][0] <= offset:
            low = middle
        else:
            high = middle - 1
    return offsets[low][1]


def function_body_lines(text, offsets, name):
    """Line numbers covered by the body of `name(...) { ... }`, or an empty set
    when the function is absent. Used to whitelist exactly one callback."""
    match = re.search(rf"\b{re.escape(name)}\s*\([^;{{]*\)\s*\{{", text)
    if not match:
        return set()
    start = match.end() - 1
    depth = 0
    end = len(text)
    for position in range(start, len(text)):
        if text[position] == "{":
            depth += 1
        elif text[position] == "}":
            depth -= 1
            if depth == 0:
                end = position
                break
    return set(range(line_at_offset(offsets, start),
                     line_at_offset(offsets, end) + 1))


def find_violations(sources):
    violations = []
    ready_baseline_used = {}
    for source in sources:
        name = source.path.name
        text, offsets = source.production_view()

        for line_number, line in source.production_lines():
            for symbol in TEST_SYMBOL.findall(line):
                if (name, symbol) in TEST_SYMBOL_BASELINE:
                    continue
                violations.append(
                    (name, line_number, "test-symbol",
                     f"production source references the test symbol {symbol}")
                )

        for line_number, macro, is_define in source.seams:
            if is_define:
                violations.append(
                    (name, line_number, "host-test-seam",
                     f"production source defines the host-test macro {macro}")
                )
            elif line_number not in source.removed:
                violations.append(
                    (name, line_number, "host-test-seam",
                     f"{macro} is used outside a conditional guard")
                )
            elif (name, macro) not in SEAM_BASELINE:
                violations.append(
                    (name, line_number, "host-test-seam",
                     f"new host-test seam {macro} is not in SEAM_BASELINE")
                )

        if name != REGISTRY_FILE:
            for line_number, line in source.production_lines():
                if REGISTRY_WRITE.search(line):
                    violations.append(
                        (name, line_number, "ready-mask-write",
                         "writes the owner ready registry outside "
                         f"{REGISTRY_FILE}")
                    )
                if name not in (REGISTRY_FILE, REGISTRY_HEADER) and \
                        REGISTRY_REPORT.search(line):
                    own_bit = OWNER_REPORTERS.get(name)
                    if own_bit is None or own_bit not in line:
                        violations.append(
                            (name, line_number, "ready-mask-write",
                             "reports an owner ready bit that is not this "
                             "file's own registered bit")
                        )

        for line_number, line in source.production_lines():
            for match in READY_CONSTANT.finditer(line):
                key = (name, match.group(0))
                # A baselined constant is allowed exactly once; a second copy
                # in the same file is a new write and turns red.
                if key in READY_BASELINE and ready_baseline_used.get(key, 0) == 0:
                    ready_baseline_used[key] = 1
                    continue
                violations.append(
                    (name, line_number, "ready-mask-write",
                     f"assigns a constant ready mask: {match.group(0)}")
                )

        if name in GLUE_FILES:
            for line_number, line in source.production_lines():
                for literal in PREPARED_ASSIGN.finditer(line):
                    try:
                        value = int(literal.group(1), 0)
                    except ValueError:
                        value = 1  # not a literal this reader parses: fail closed
                    if value == 0:
                        continue
                    violations.append(
                        (name, line_number, "prepared-forgery",
                         "the production glue assigns a nonzero prepared: "
                         f"{literal.group(0)}")
                    )
            for match in PLATFORM_PREPARED.finditer(text):
                body_start = match.end() - 1
                depth = 0
                body_end = len(text)
                for position in range(body_start, len(text)):
                    if text[position] == "{":
                        depth += 1
                    elif text[position] == "}":
                        depth -= 1
                        if depth == 0:
                            body_end = position
                            break
                literal = RETURN_ONE.search(text[body_start:body_end])
                if literal:
                    violations.append(
                        (name, line_at_offset(offsets, match.start()),
                         "prepared-forgery",
                         "platform_prepared() returns the literal "
                         f"{literal.group(1)}")
                    )

        for match in DEFAULT_BOOT_ARG.finditer(text):
            violations.append(
                (name, line_at_offset(offsets, match.start()),
                 "boot-arg-default",
                 "enables a stage31 boot argument by default: "
                 f"{match.group(0)}")
            )
        for match in PARSE_BOOT_ARG.finditer(text):
            literal = RETURN_ONE.search(text[match.end():match.end() + 200])
            if literal:
                violations.append(
                    (name, line_at_offset(offsets, match.start()),
                     "boot-arg-default",
                     "a failed PE_parse_boot_argn() still answers enabled")
                )

        if name.startswith(CX_READ_PREFIX):
            for line_number, line in source.production_lines():
                for match in CX_READ_WRITE_TOKEN.finditer(line):
                    violations.append(
                        (name, line_number, "cx-read-write",
                         "the read-only CX snapshot names a write call: "
                         f"{match.group(0)}")
                    )
                for _ in CX_READ_MMIO_STORE.finditer(line):
                    violations.append(
                        (name, line_number, "cx-read-write",
                         "the read-only CX snapshot stores through the mapped "
                         "window pointer")
                    )
                for _ in CX_READ_MMIO_PREFIX.finditer(line):
                    violations.append(
                        (name, line_number, "cx-read-write",
                         "the read-only CX snapshot increments the mapped "
                         "window")
                    )
                for _ in CX_READ_POINTER_STORE.finditer(line):
                    violations.append(
                        (name, line_number, "cx-read-write",
                         "the read-only CX snapshot overwrites the mapped "
                         "window pointer")
                    )
                if name == CX_READ_GLUE and CX_READ_MAP_CALL.search(line) and \
                        "kIOMapReadOnly" not in line:
                    violations.append(
                        (name, line_number, "cx-read-write",
                         "the CX snapshot mapping is not kIOMapReadOnly")
                    )

        if name.startswith(CX_ENABLE_PREFIX):
            allowed = set()
            if name == CX_ENABLE_GLUE:
                allowed = function_body_lines(text, offsets,
                                              CX_ENABLE_STORE_FUNCTION)
                # The writable map is the point of this module, so the check
                # follows the whole statement, not one line: a read-only flag on
                # a wrapped call is still red.
                for match in CX_READ_MAP_CALL.finditer(text):
                    end = text.find(";", match.end())
                    statement = text[match.start():
                                     end if end >= 0 else len(text)]
                    if "kIOMapReadOnly" in statement:
                        violations.append(
                            (name, line_at_offset(offsets, match.start()),
                             "cx-enable-write",
                             "the CX enable mapping is kIOMapReadOnly, so its "
                             "one store can never be issued")
                        )
            for line_number, line in source.production_lines():
                for match in CX_ENABLE_FORBIDDEN_TOKEN.finditer(line):
                    violations.append(
                        (name, line_number, "cx-enable-write",
                         "the CX enable path names a bulk write call: "
                         f"{match.group(0)}")
                    )
                if line_number not in allowed:
                    for _ in CX_READ_MMIO_STORE.finditer(line):
                        violations.append(
                            (name, line_number, "cx-enable-write",
                             "the CX enable path stores through the mapped "
                             "window outside write32_mapped()")
                        )
                    for _ in CX_READ_MMIO_PREFIX.finditer(line):
                        violations.append(
                            (name, line_number, "cx-enable-write",
                             "the CX enable path increments the mapped window "
                             "outside write32_mapped()")
                        )
                    for _ in CX_READ_POINTER_STORE.finditer(line):
                        violations.append(
                            (name, line_number, "cx-enable-write",
                             "the CX enable path overwrites the mapped window "
                             "pointer outside write32_mapped()")
                        )

            if name == CX_ENABLE_CORE:
                gate = text.find(CX_ENABLE_BUSY_GATE)
                call = CX_ENABLE_WRITE_CALL.search(text)
                if call and (gate < 0 or call.start() < gate):
                    violations.append(
                        (name, line_at_offset(offsets, call.start()),
                         "cx-enable-order",
                         "the GDSCR write is not preceded by the HW_CONTROL "
                         "busy gate")
                    )

        if name.startswith(CLOCK_WRITE_PREFIX):
            allowed = set()
            if name == CLOCK_WRITE_GLUE:
                allowed = function_body_lines(text, offsets,
                                              CLOCK_WRITE_STORE_FUNCTION)
            for line_number, line in source.production_lines():
                for match in CX_ENABLE_FORBIDDEN_TOKEN.finditer(line):
                    violations.append(
                        (name, line_number, "clock-write-store",
                         "the clock-write path names a bulk write call: "
                         f"{match.group(0)}")
                    )
                if line_number not in allowed:
                    for _ in CX_READ_MMIO_STORE.finditer(line):
                        violations.append(
                            (name, line_number, "clock-write-store",
                             "the clock-write path stores through the mapped "
                             "window outside write32_mapped()")
                        )
                    for _ in CX_READ_MMIO_PREFIX.finditer(line):
                        violations.append(
                            (name, line_number, "clock-write-store",
                             "the clock-write path increments the mapped window "
                             "outside write32_mapped()")
                        )
                    for _ in CX_READ_POINTER_STORE.finditer(line):
                        violations.append(
                            (name, line_number, "clock-write-store",
                             "the clock-write path overwrites the mapped window "
                             "pointer outside write32_mapped()")
                        )

            if name == CLOCK_WRITE_GLUE:
                read_views = 0
                write_views = 0
                for match in CLOCK_WRITE_MAP_CALL.finditer(text):
                    end = text.find(";", match.end())
                    statement = text[match.start():
                                     end if end >= 0 else len(text)]
                    # The left-hand side of this statement, not a fixed window:
                    # a wrapped call must not inherit the previous line's name.
                    stmt_start = max(text.rfind(";", 0, match.start()),
                                     text.rfind("{", 0, match.start()),
                                     text.rfind("}", 0, match.start()))
                    before = text[stmt_start + 1:match.start()]
                    if "static" in before:
                        continue  # the helper's own definition
                    if "_read" in before:
                        read_views += 1
                        if "kIOMapReadOnly" not in statement:
                            violations.append(
                                (name, line_at_offset(offsets, match.start()),
                                 "clock-write-map",
                                 "the clock-write read view is not "
                                 "kIOMapReadOnly")
                            )
                    elif "_write" in before:
                        write_views += 1
                        if "kIOMapReadOnly" in statement:
                            violations.append(
                                (name, line_at_offset(offsets, match.start()),
                                 "clock-write-map",
                                 "the clock-write writable view is "
                                 "kIOMapReadOnly, so its store can never be "
                                 "issued")
                            )
                    else:
                        violations.append(
                            (name, line_at_offset(offsets, match.start()),
                             "clock-write-map",
                             "a clock-write mapping is neither a read nor a "
                             "writable view")
                        )
                if read_views != CLOCK_WRITE_READ_VIEWS or \
                        write_views != CLOCK_WRITE_WRITE_VIEWS:
                    violations.append(
                        (name, 1, "clock-write-map",
                         "the clock-write glue must create "
                         f"{CLOCK_WRITE_READ_VIEWS} read-only and "
                         f"{CLOCK_WRITE_WRITE_VIEWS} writable views, found "
                         f"{read_views} and {write_views}")
                    )

            if name == CLOCK_WRITE_GLUE:
                lazy = function_body_lines(text, offsets,
                                           CLOCK_WRITE_LAZY_FUNCTION)
                if not lazy:
                    violations.append(
                        (name, 1, "clock-write-lazy",
                         "the clock-write glue has no writable_for() helper, so "
                         "a writable view can be created before a gate stop")
                    )
                for match in CLOCK_WRITE_MAP_CALL.finditer(text):
                    end = text.find(";", match.end())
                    statement = text[match.start():
                                     end if end >= 0 else len(text)]
                    stmt_start = max(text.rfind(";", 0, match.start()),
                                     text.rfind("{", 0, match.start()),
                                     text.rfind("}", 0, match.start()))
                    before = text[stmt_start + 1:match.start()]
                    # Only the writable views are lazy: a read view is already
                    # covered by the kIOMapReadOnly rule above.
                    if "_write" not in before:
                        continue
                    if "static" in before:
                        continue  # the helper's own declaration or definition
                    line = line_at_offset(offsets, match.start())
                    if line not in lazy:
                        violations.append(
                            (name, line, "clock-write-lazy",
                             "a writable clock-write view is created outside "
                             "writable_for(), so a gate stop would still map it "
                             "writable")
                        )

            if name == CLOCK_WRITE_CORE and \
                    CLOCK_WRITE_G6_GATE.search(text) is None:
                violations.append(
                    (name, 1, "clock-write-g6",
                     "the CX HW_CTRL permission gate (G6) is missing, so the "
                     "sequence could write without 0x953c bit31")
                )

        if name.startswith(CLOCK_READY_PREFIX) or \
                name.startswith(CLK_READ_EXT_PREFIX):
            for line_number, line in source.production_lines():
                for match in CX_READ_WRITE_TOKEN.finditer(line):
                    violations.append(
                        (name, line_number, "clock-ready-write",
                         "the read-only clock producer names a write call: "
                         f"{match.group(0)}")
                    )
                for match in CLOCK_READY_DELAY_TOKEN.finditer(line):
                    violations.append(
                        (name, line_number, "clock-ready-write",
                         "the read-only clock producer names a delay call: "
                         f"{match.group(0)}")
                    )
                for _ in CX_READ_MMIO_STORE.finditer(line):
                    violations.append(
                        (name, line_number, "clock-ready-write",
                         "the read-only clock producer stores through the "
                         "mapped window pointer")
                    )
                for _ in CX_READ_MMIO_PREFIX.finditer(line):
                    violations.append(
                        (name, line_number, "clock-ready-write",
                         "the read-only clock producer increments the mapped "
                         "window")
                    )
                for _ in CX_READ_POINTER_STORE.finditer(line):
                    violations.append(
                        (name, line_number, "clock-ready-write",
                         "the read-only clock producer overwrites the mapped "
                         "window pointer")
                    )
                if name in CLOCK_READ_ONLY_GLUES and \
                        CX_READ_MAP_CALL.search(line) and \
                        "kIOMapReadOnly" not in line:
                    violations.append(
                        (name, line_number, "clock-ready-write",
                         "the read-only clock mapping is not kIOMapReadOnly")
                    )
    return violations


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description="Stage31 anti-forgery static gate"
    )
    parser.add_argument("--root", default=str(Path(__file__).resolve().parent),
                        help="directory holding the production sources")
    parser.add_argument("--list-sources", action="store_true",
                        help="print the scanned production files and exit")
    parser.add_argument("--quiet", action="store_true",
                        help="only print violations")
    args = parser.parse_args(argv)

    root = Path(args.root)
    if not root.is_dir():
        print(f"error: {root} is not a directory", file=sys.stderr)
        return 2

    paths = sorted(p for p in root.iterdir()
                   if p.is_file() and is_production_source(p))
    if not paths:
        print(f"error: no production sources under {root}", file=sys.stderr)
        return 2
    if args.list_sources:
        for path in paths:
            print(path.name)
        return 0

    sources = []
    for path in paths:
        try:
            sources.append(Source(path))
        except UnicodeDecodeError as error:
            print(f"error: {path}: {error}", file=sys.stderr)
            return 2

    violations = find_violations(sources)
    for name, line_number, rule, detail in violations:
        print(f"{name}:{line_number}: {rule}: {detail}", file=sys.stderr)
    if violations:
        print(f"FAIL: stage31 no-forgery gate: {len(violations)} violation(s) "
              f"in {len(sources)} production files", file=sys.stderr)
        return 1
    if not args.quiet:
        print(f"PASS: stage31 no-forgery gate (13 rules, {len(sources)} "
              "production files)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
