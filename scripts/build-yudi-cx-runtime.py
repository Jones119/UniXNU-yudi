#!/usr/bin/env python3
"""Build the unique shared CX power/RSC transaction-helper archive.

The archive deliberately has no probe entry, ICC model/registry, census code,
host stub or XNU lock adapter.  GPU power and GPU clock only reference these
C ABI symbols; neither archive may pack its own copy.
"""
from __future__ import annotations

import argparse
import json
import re
import subprocess
from pathlib import Path

from yudi_kernel_archive import (
    ROOT,
    archive_object_members,
    archive_objects,
    build_sources,
    sha256,
)

OUT = ROOT / 'build/yudi-cx-runtime'
DEFAULT_TREE = Path('/home/gaojie/work/out/yudi/ipados-17.7.11-21H461/yudi/tree')
SOURCES = [
    ROOT / 'scripts/yudi-gpu/yudi_cx_power.c',
    ROOT / 'scripts/yudi-gpu/yudi_cx_lease.c',
]
EXPECTED_MEMBERS = ('yudi_cx_power.o', 'yudi_cx_lease.o')
EXPECTED_RUNTIME_SYMBOLS = {
    '_yudi_rsc_runtime_initialize',
    '_yudi_rsc_runtime_register_writer',
    '_yudi_rsc_runtime_acquire',
    '_yudi_rsc_runtime_bind',
    '_yudi_rsc_runtime_release',
    '_yudi_rsc_runtime_abandon_after_release_failure',
    '_yudi_rsc_runtime_tcs_available',
}
ALLOWED_UNDEFINED_SYMBOLS = EXPECTED_RUNTIME_SYMBOLS | {
    '_yudi_il_parse_session',
    '_bootsessionuuid_string',
    '_yudi_rsc_find_active_tcs',
    '_yudi_rsc_find_active_tcs_filtered',
    '_yudi_rsc_send_single',
    '___stack_chk_fail',
    '___stack_chk_guard',
}
FORBIDDEN_SYMBOL_PARTS = (
    'pthread', 'test_yudi', 'test-iokit', 'yudi_keyboard_host',
    'yudi_power_host', 'yudi_clock_host', '__wrap_', '__real_',
)


def fail(message: str) -> None:
    raise SystemExit(f'build-yudi-cx-runtime: {message}')


def parse_undefined_symbols(stdout: str, returncode: int = 0,
                            stderr: str = '') -> set[str]:
    """Strictly parse the CX archive's real undefined-symbol rows."""
    if returncode != 0:
        raise ValueError(f'llvm-nm failed rc={returncode}: {stderr[-500:]}')
    if not stdout or not stdout.strip():
        raise ValueError('empty llvm-nm undefined-symbol report')
    symbols: set[str] = set()
    for raw in stdout.splitlines():
        line = raw.strip()
        if not line:
            continue
        if line.endswith(':'):
            if re.fullmatch(r'[^\s:]+\.o:', line):
                continue
            raise ValueError(f'invalid archive header: {line!r}')
        fields = line.split()
        if len(fields) == 1:
            symbol = fields[0]
        elif len(fields) == 2 and fields[0] == 'U':
            symbol = fields[1]
        else:
            raise ValueError(f'unparseable llvm-nm row: {raw!r}')
        if not re.fullmatch(r'[A-Za-z_$][A-Za-z0-9_$.]*', symbol):
            raise ValueError(f'invalid symbol name: {raw!r}')
        if any(part in symbol for part in FORBIDDEN_SYMBOL_PARTS):
            raise ValueError(f'forbidden host/test symbol: {symbol}')
        symbols.add(symbol)
    missing = EXPECTED_RUNTIME_SYMBOLS - symbols
    if missing:
        raise ValueError(f'missing required runtime ABI references: {sorted(missing)}')
    if '_yudi_il_parse_session' not in symbols:
        raise ValueError('missing required _yudi_il_parse_session reference')
    unexpected = symbols - ALLOWED_UNDEFINED_SYMBOLS
    if unexpected:
        raise ValueError(f'unexpected CX undefined symbols: {sorted(unexpected)}')
    return symbols


def inspect_archive_symbols(archive: Path) -> set[str]:
    result = subprocess.run(['xcrun', 'llvm-nm', '-u', str(archive)],
                            capture_output=True, text=True)
    return parse_undefined_symbols(result.stdout, result.returncode,
                                   result.stderr)


def archive_members(archive: Path) -> list[str]:
    return archive_object_members(archive)


def validate_members(members: list[str]) -> None:
    if tuple(members) != EXPECTED_MEMBERS:
        fail(f'unexpected archive members: {members}')


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=DEFAULT_TREE)
    parser.add_argument('--out', type=Path, default=OUT)
    args = parser.parse_args()
    out: Path = args.out
    out.mkdir(parents=True, exist_ok=True)

    includes = [ROOT / 'scripts', ROOT / 'scripts/yudi-gpu']
    objects = build_sources(args.tree, out, SOURCES, includes)
    archive = out / 'libYudiCxRuntime.a'
    # archive_objects unlinks first, so stale objects in out are never packed.
    archive_objects(archive, objects)
    try:
        members = archive_members(archive)
        validate_members(members)
        undefined = inspect_archive_symbols(archive)
    except (OSError, subprocess.CalledProcessError, ValueError) as error:
        fail(str(error))

    report = {
        'members': members,
        'source_sha256': {str(path.relative_to(ROOT)): sha256(path)
                          for path in SOURCES},
        'object_sha256': {path.name: sha256(path) for path in objects},
        'archive_sha256': sha256(archive),
        'undefined_symbols': sorted(undefined),
        'runtime_registry_owner': 'libYudiRscRuntime.a',
        'probe_entry_points': [],
        'runtime_qualified': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'PASS: {archive} members={",".join(members)}')
    return 0


if __name__ == '__main__':
    try:
        raise SystemExit(main())
    except subprocess.CalledProcessError as error:
        fail(f'command failed: {error}')
