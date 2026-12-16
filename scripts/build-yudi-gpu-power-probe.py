#!/usr/bin/env python3
"""Build the independently gated yudi CX power-experiment archive."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import struct
import subprocess
from pathlib import Path

from yudi_kernel_archive import archive_object_members

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/yudi-gpu-power-probe'
RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
FLAG = '-Wl,-force_load,{tree}/build/yudi-gpu-power-probe/libYudiGpuPowerProbe.a'
EXPECTED_RUNTIME_SYMBOLS = {
    '_yudi_rsc_runtime_initialize',
    '_yudi_rsc_runtime_init_state',
    '_yudi_rsc_runtime_register_writer',
    '_yudi_rsc_runtime_acquire',
    '_yudi_rsc_runtime_bind',
    '_yudi_rsc_runtime_release',
    '_yudi_rsc_runtime_abandon_after_release_failure',
    '_yudi_rsc_runtime_tcs_available',
    '_yudi_rsc_runtime_snapshot',
}
# After the R21 link fix, init_state/snapshot stay in the probe entry; the
# other seven references are owned by the external shared CX archive.
ENTRY_RUNTIME_SYMBOLS = {
    '_yudi_rsc_runtime_init_state',
    '_yudi_rsc_runtime_snapshot',
}
CX_RUNTIME_SYMBOLS = EXPECTED_RUNTIME_SYMBOLS - ENTRY_RUNTIME_SYMBOLS
REQUIRED_CX_REFERENCES = {
    '_yudi_cx_vote_with_lease',
    '_yudi_cx_gdsc_enable',
    '_yudi_cx_gdsc_collapse',
}
OBSERVABILITY_RUNTIME_SYMBOL = '_yudi_rsc_runtime_registry_snapshot'
REQUIRED_POWER_SYMBOLS = (ENTRY_RUNTIME_SYMBOLS | REQUIRED_CX_REFERENCES |
                          {OBSERVABILITY_RUNTIME_SYMBOL})
ALLOWED_UNDEFINED_SYMBOLS = {
    '_IODelay', '_IOLog', '_IOSleep', '_PE_parse_boot_argn',
    '__ZN14IODeviceMemory9withRangeEyy',
    '___stack_chk_fail', '___stack_chk_guard',
    '_yudi_cx_gdsc_enable', '_yudi_cx_gdsc_collapse',
    '_yudi_cx_vote_with_lease',
    '_yudi_rsc_cmd_reg', '_yudi_rsc_tcs_reg',
    OBSERVABILITY_RUNTIME_SYMBOL,
} | ENTRY_RUNTIME_SYMBOLS
FORBIDDEN_SYMBOL_PARTS = (
    'pthread', 'test_yudi', 'test-iokit', 'yudi_keyboard_host',
    'yudi_power_host', '__wrap_', '__real_',
)


def fail(message: str) -> None:
    raise SystemExit(f'build-yudi-gpu-power-probe: {message}')


def validate_undefined_symbols(symbols: set[str]) -> set[str]:
    missing = REQUIRED_POWER_SYMBOLS - symbols
    if missing:
        raise ValueError(
            f'missing required probe/CX ABI references: {sorted(missing)}')
    unexpected = symbols - ALLOWED_UNDEFINED_SYMBOLS
    if unexpected:
        raise ValueError(f'unexpected power undefined symbols: {sorted(unexpected)}')
    return symbols


def parse_undefined_symbols(stdout: str, returncode: int = 0,
                            stderr: str = '',
                            allow_archive_headers: bool = False) -> set[str]:
    """Parse only real undefined nm rows and require a complete report.

    `llvm-nm -u` prints bare names; other variants print `U name`.  Defined
    T/t/D/d/B/b/R/r rows are never accepted as evidence of an undefined symbol.
    """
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
            if allow_archive_headers and re.fullmatch(r'[^\s:]+\.o:', line):
                continue
            raise ValueError(f'archive header is not an undefined row: {line!r}')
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
    return validate_undefined_symbols(symbols)


def inspect_undefined_symbols(object_path: Path,
                              allow_archive_headers: bool = False) -> set[str]:
    if not object_path.is_file():
        raise ValueError(f'missing object/report: {object_path}')
    result = subprocess.run(['xcrun', 'llvm-nm', '-u', str(object_path)],
                            capture_output=True, text=True)
    return parse_undefined_symbols(
        result.stdout, result.returncode, result.stderr,
        allow_archive_headers=allow_archive_headers)


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def active_config() -> Path:
    out = Path(os.environ.get('UNIXNU_OUT', '/home/gaojie/work/out'))
    return out / 'yudi/ipados-17.7.11-21H461/yudi/.config'


def set_linked(path: Path, enabled: bool) -> str:
    text = path.read_text()
    keys = list(re.finditer(r'^CONFIG_XNU_EXTRA_LD_ARCHIVES=.*$', text, re.M))
    matches = list(re.finditer(r'^CONFIG_XNU_EXTRA_LD_ARCHIVES="([^"]*)"$', text, re.M))
    if len(keys) != 1 or len(matches) != 1:
        fail(f'expected exactly one active quoted archive key, got {len(keys)}/{len(matches)}')
    value = matches[0].group(1)
    present = FLAG in value.split()
    if enabled == present:
        return 'unchanged'
    if enabled:
        updated_value = value + ' ' + FLAG
    elif value.endswith(' ' + FLAG):
        updated_value = value[:-(len(FLAG) + 1)]
    elif value == FLAG:
        updated_value = ''
    else:
        fail('archive flag is not at the end; inspect active config manually')
    start, end = matches[0].span(1)
    updated = text[:start] + updated_value + text[end:]
    temporary = path.with_suffix('.gpu-power.tmp')
    temporary.write_text(updated)
    os.replace(temporary, path)
    return 'enabled' if enabled else 'disabled'


def compile_command(record: dict, source: Path, output: Path) -> list[str]:
    arguments = record['arguments']
    command = [arguments[0]]
    replaced_source = replaced_output = False
    index = 1
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            command.append(str(source))
            replaced_source = True
        elif value == '-o':
            command += ['-o', str(output)]
            index += 1
            replaced_output = True
        elif value in ('-MF', '-MT', '-MQ', '-MJ'):
            index += 1
        elif value in ('-MD', '-MMD', '-MP'):
            pass
        elif value == '-Xclang' and index + 1 < len(arguments) and arguments[index + 1].startswith('-W'):
            index += 1
        elif not value.startswith('-W'):
            command.append(value)
        index += 1
    if not replaced_source or not replaced_output:
        fail('compile record lacks source/-o replacement')
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                '-Wno-missing-designated-field-initializers',
                '-Wno-c99-designator', '-Wno-reorder-init-list',
                '-Wno-deprecated-enum-enum-conversion',
                '-Wno-unnecessary-virtual-specifier', '-Wno-deprecated-declarations',
                '-I', str(ROOT / 'scripts'),
                '-I', str(ROOT / 'scripts/yudi-gpu')]
    return command


def compile_one(record: dict, source: Path, output: Path) -> None:
    result = subprocess.run(compile_command(record, source, output),
                            cwd=record['directory'], capture_output=True, text=True)
    (OUT / f'{output.stem}.compile.log').write_text(result.stdout + result.stderr)
    if result.returncode:
        fail(f'{source.name} compile failed:\n{(result.stdout + result.stderr)[-5000:]}')
    data = output.read_bytes()
    if len(data) < 32 or struct.unpack_from('<I', data)[0] != 0xfeedfacf:
        fail(f'{output} is not Mach-O')
    if struct.unpack_from('<i', data, 4)[0] != 0x0100000c:
        fail(f'{output} is not arm64')


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path,
                        default=Path('/home/gaojie/work/out/yudi/ipados-17.7.11-21H461/yudi/tree'))
    parser.add_argument('--enable-link', action='store_true')
    parser.add_argument('--disable-link', action='store_true')
    parser.add_argument('--config', type=Path, default=active_config())
    args = parser.parse_args()
    if args.enable_link and args.disable_link:
        fail('--enable-link and --disable-link are exclusive')
    if args.enable_link or args.disable_link:
        print(f'{set_linked(args.config, args.enable_link)}: {args.config}')
        return 0

    record_path = args.tree / RECORD
    if not record_path.is_file():
        fail(f'missing compile record {record_path}')
    record = json.loads(record_path.read_text().strip().rstrip(','))
    OUT.mkdir(parents=True, exist_ok=True)
    # CX power/lease implementations live only in libYudiCxRuntime.a.
    sources = [ROOT / 'scripts/YudiGpuPowerProbe.cpp']
    objects = []
    for source in sources:
        output = OUT / (source.stem + '.o')
        compile_one(record, source, output)
        objects.append(output)
    archive = OUT / 'libYudiGpuPowerProbe.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', str(archive), *map(str, objects)], check=True)
    try:
        # Inspect the actual archive so runtime references moved into the CX
        # helper still count, while an empty/missing whole report always fails.
        undefined = inspect_undefined_symbols(archive,
                                              allow_archive_headers=True)
    except (OSError, ValueError) as error:
        fail(f'undefined-symbol report rejected: {error}')
    runtime_symbols = sorted(symbol for symbol in undefined
                             if symbol.startswith('_yudi_rsc_runtime_'))
    members = archive_object_members(archive)
    for name in ('yudi_cx_power.o', 'yudi_cx_lease.o',
                 'yudi_icc_lease.o', 'yudi_rsc_runtime.o',
                 'yudi_rsc_runtime_xnu.o', 'test_yudi_rsc_shared.o'):
        if name in members:
            fail(f'power archive must not repack {name}')
    report = {
        'source_sha256': {str(p.relative_to(ROOT)): sha256(p) for p in sources},
        'header_sha256': sha256(ROOT / 'scripts/yudi-gpu/yudi_cx_power.h'),
        'object_sha256': {p.name: sha256(p) for p in objects},
        'shared_runtime_undefined_symbols': sorted(runtime_symbols),
        'external_cx_undefined_symbols': sorted(
            symbol for symbol in undefined if symbol.startswith('_yudi_cx_')),
        'required_runtime_abi_partition': {
            'entry': sorted(ENTRY_RUNTIME_SYMBOLS),
            'cx_runtime': sorted(CX_RUNTIME_SYMBOLS),
            'total': sorted(EXPECTED_RUNTIME_SYMBOLS),
        },
        'archive_sha256': sha256(archive),
        'boot_arg': 'yudi-gpupwr=1|2|3', 'default_boot_argument': False,
        'scope': 'stage1 read-only; stage2 one cx.lvl hlvl=6 ACTIVE vote; stage3 CX GDSC only',
        'forbidden': 'no GX/BCR/clock/RSCC/GMU/SMMU/firmware/QMP/SCM access',
        'runtime_qualified': False,
    }
    (OUT / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'PASS: {archive} arm64, gated by yudi-gpupwr=1|2|3')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
