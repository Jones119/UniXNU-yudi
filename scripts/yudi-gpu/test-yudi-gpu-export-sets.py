#!/usr/bin/env python3
"""SPDX-License-Identifier: BSD-2-Clause-Patent"""
"""Pin the three copies of each clock archive export set to one another.

Every gated clock archive states its export surface three times:

  * scripts/build-yudi-gpu-clock-probe.py  (CLOCK_READY/CLOCK_WRITE_PUBLIC_SYMBOLS)
    is the set the real archive is checked against with llvm-nm;
  * the arm64 gate inside run-clock-{ready,write}-tests.sh pins the core object's
    defined symbols;
  * the module header declares the API, and the core .c defines it.

They are edited by hand, so a new export added to one of them and not the others
only fails much later, in a real archive build (e.g. the stage31 v2
`clock_ready_format_phase` omission). This check compares all of them offline:

  header declarations == core definitions
  archive set         == header declarations + glue (extern "C") definitions
  arm64 runner set    == header declarations

The glue entry (`*_boot`) lives only in the .cpp, so it is in the archive but in
neither the core object gate nor the header. `--self-test` proves the check has
teeth: dropping one `clock_ready_format_phase` line from any of the three copies
in a throwaway tree must make this same comparison exit 1.

Host-only: reads five text files per module, never compiles, never touches a
device. Exit codes: 0 = all sets agree, 1 = a mismatch or a missed self-test.
"""
import argparse
import re
import shutil
import sys
import tempfile
from pathlib import Path

BUILD_SCRIPT = 'scripts/build-yudi-gpu-clock-probe.py'

MODULES = (
    {
        'name': 'clock-ready',
        'prefix': 'yudi_gmu31_clock_ready_',
        'archive_symbol': 'CLOCK_READY_PUBLIC_SYMBOLS',
        'header': 'scripts/yudi-gpu/yudi_gmu31_clock_ready.h',
        'core': 'scripts/yudi-gpu/yudi_gmu31_clock_ready.c',
        'glue': 'scripts/yudi-gpu/yudi_gmu31_clock_ready_xnu.cpp',
        'runner': 'scripts/yudi-gpu/run-clock-ready-tests.sh',
    },
    {
        'name': 'clock-write',
        'prefix': 'yudi_gmu31_clock_write_',
        'archive_symbol': 'CLOCK_WRITE_PUBLIC_SYMBOLS',
        'header': 'scripts/yudi-gpu/yudi_gmu31_clock_write.h',
        'core': 'scripts/yudi-gpu/yudi_gmu31_clock_write.c',
        'glue': 'scripts/yudi-gpu/yudi_gmu31_clock_write_xnu.cpp',
        'runner': 'scripts/yudi-gpu/run-clock-write-tests.sh',
    },
)

# Unmangled on purpose: the header declares the C name, the other two copies
# carry the Mach-O form, and the plain name is a substring of both.
SELF_TEST_SYMBOL = 'yudi_gmu31_clock_ready_format_phase'

DEFINITION_RE = re.compile(
    r'^(?:int|void|unsigned|uint32_t|const char\s*\*)\s*'
    r'(yudi_gmu31_clock_(?:ready|write)_[a-z0-9_]+)\s*\(',
    re.MULTILINE)
CALL_SITE_RE = re.compile(
    r'\b(yudi_gmu31_clock_(?:ready|write)_[a-z0-9_]+)\s*\(')
GLUE_EXPORT_RE = re.compile(
    r'extern\s+"C"\s+[^;{}]*?\b'
    r'(yudi_gmu31_clock_(?:ready|write)_[a-z0-9_]+)\s*\([^;{}]*\)\s*\{')


def read(root, relative):
    path = Path(root) / relative
    if not path.is_file():
        raise SystemExit('FAIL: missing file %s' % path)
    return path.read_text(encoding='utf-8')


def archive_set(root, module):
    text = read(root, BUILD_SCRIPT)
    match = re.search(
        r'%s\s*=\s*frozenset\(\((.*?)\)\)' % module['archive_symbol'],
        text, re.DOTALL)
    if not match:
        raise SystemExit(
            'FAIL: %s not found in %s'
            % (module['archive_symbol'], BUILD_SCRIPT))
    names = set(re.findall(r"'(_yudi_[a-z0-9_]+)'", match.group(1)))
    if not names:
        raise SystemExit(
            'FAIL: %s is empty in %s'
            % (module['archive_symbol'], BUILD_SCRIPT))
    return names


def runner_set(root, module):
    text = read(root, module['runner'])
    match = re.search(r'allowed_defined\s*=\s*\{(.*?)\n\}', text, re.DOTALL)
    if not match:
        raise SystemExit(
            'FAIL: allowed_defined not found in %s' % module['runner'])
    names = set(re.findall(r'"(_yudi_[a-z0-9_]+)"', match.group(1)))
    if not names:
        raise SystemExit(
            'FAIL: allowed_defined is empty in %s' % module['runner'])
    return names


def header_set(root, module):
    names = set(CALL_SITE_RE.findall(read(root, module['header'])))
    if not names:
        raise SystemExit(
            'FAIL: no %s declaration in %s'
            % (module['prefix'], module['header']))
    return {'_' + name for name in names}


def core_set(root, module):
    names = set(DEFINITION_RE.findall(read(root, module['core'])))
    if not names:
        raise SystemExit(
            'FAIL: no %s definition in %s'
            % (module['prefix'], module['core']))
    return {'_' + name for name in names}


def glue_set(root, module):
    return {'_' + name
            for name in GLUE_EXPORT_RE.findall(read(root, module['glue']))}


def compare(root, verbose, quiet=False):
    failures = []
    summary = []

    for module in MODULES:
        archive = archive_set(root, module)
        runner = runner_set(root, module)
        header = header_set(root, module)
        core = core_set(root, module)
        glue = glue_set(root, module)

        if header != core:
            failures.append(
                '%s header/definition mismatch: missing definitions=%s '
                'undeclared definitions=%s'
                % (module['name'], sorted(header - core), sorted(core - header)))
        if archive != header | glue:
            failures.append(
                '%s archive set vs header+glue mismatch: missing=%s '
                'unexpected=%s'
                % (module['name'], sorted((header | glue) - archive),
                   sorted(archive - (header | glue))))
        if runner != header:
            failures.append(
                '%s arm64 runner set vs header mismatch: missing=%s '
                'unexpected=%s'
                % (module['name'], sorted(header - runner),
                   sorted(runner - header)))
        # clock-ready exports its boot entry plus the post-write owner report
        # helper; clock-write exports only its boot entry.
        expected_glue = 2 if module['name'] == 'clock-ready' else 1
        if len(glue) != expected_glue:
            failures.append(
                '%s glue must export exactly %d entr(y/ies), saw %s'
                % (module['name'], expected_glue, sorted(glue)))
        if header & glue:
            failures.append(
                '%s symbols declared in the header and defined in the glue: %s'
                % (module['name'], sorted(header & glue)))

        if verbose:
            summary.append(
                '%s archive=%d core=%d header=%d runner=%d glue=%d'
                % (module['name'], len(archive), len(core), len(header),
                   len(runner), len(glue)))

    if not quiet:
        for failure in failures:
            print('FAIL: ' + failure, file=sys.stderr)
    if failures:
        return 1
    if verbose:
        print('PASS: clock export sets agree (%s)' % '; '.join(summary))
    return 0


def copy_tree(source, destination):
    for relative in [BUILD_SCRIPT] + [
            module[key] for module in MODULES
            for key in ('header', 'core', 'glue', 'runner')]:
        target = Path(destination) / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(Path(source) / relative, target)


def drop_symbol(relative, symbol, destination):
    path = Path(destination) / relative
    lines = path.read_text(encoding='utf-8').splitlines(keepends=True)
    kept = [line for line in lines if symbol not in line]
    if len(kept) == len(lines):
        raise SystemExit('FAIL: %s in %s' % (symbol, relative))
    path.write_text(''.join(kept), encoding='utf-8')


def self_test(root):
    targets = (
        ('build list', BUILD_SCRIPT),
        ('arm64 runner list', MODULES[0]['runner']),
        ('header declaration', MODULES[0]['header']),
    )
    for label, relative in targets:
        with tempfile.TemporaryDirectory() as temporary:
            copy_tree(root, temporary)
            drop_symbol(relative, SELF_TEST_SYMBOL, temporary)
            if compare(temporary, verbose=False, quiet=True) == 0:
                print('FAIL: self-test accepted a dropped %s in the %s'
                      % (SELF_TEST_SYMBOL, label), file=sys.stderr)
                return 1
            print('PASS: self-test rejects a dropped %s in the %s'
                  % (SELF_TEST_SYMBOL, label))
    return 0


def main():
    parser = argparse.ArgumentParser(
        description='pin the clock archive export sets')
    parser.add_argument('--root', default=str(Path(__file__).resolve().parents[2]),
                        help='repository root (default: this checkout)')
    parser.add_argument('--self-test', action='store_true',
                        help='prove a dropped format_phase is rejected')
    arguments = parser.parse_args()

    status = compare(arguments.root, verbose=True)
    if status != 0:
        return status
    if arguments.self_test:
        return self_test(arguments.root)
    return 0


if __name__ == '__main__':
    sys.exit(main())
