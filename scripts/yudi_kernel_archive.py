#!/usr/bin/env python3
"""Shared helpers for optional yudi freestanding kernel archives."""
from __future__ import annotations

import hashlib
import json
import os
import re
import struct
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def active_config() -> Path:
    out = Path(os.environ.get('UNIXNU_OUT', '/home/gaojie/work/out'))
    return out / 'yudi/ipados-17.7.11-21H461/yudi/.config'


def set_linked(path: Path, flag: str, enabled: bool, temporary_suffix: str) -> str:
    text = path.read_text()
    keys = list(re.finditer(r'^CONFIG_XNU_EXTRA_LD_ARCHIVES=.*$', text, re.M))
    matches = list(re.finditer(r'^CONFIG_XNU_EXTRA_LD_ARCHIVES="([^"]*)"$', text, re.M))
    if len(keys) != 1 or len(matches) != 1:
        raise SystemExit(f'expected one active quoted archive key, got {len(keys)}/{len(matches)}')
    value = matches[0].group(1)
    present = flag in value.split()
    if enabled == present:
        return 'unchanged'
    if enabled:
        updated_value = value + ' ' + flag
    elif value.endswith(' ' + flag):
        updated_value = value[:-(len(flag) + 1)]
    elif value == flag:
        updated_value = ''
    else:
        raise SystemExit('archive flag is not at the end; inspect active config manually')
    start, end = matches[0].span(1)
    updated = text[:start] + updated_value + text[end:]
    temporary = path.with_suffix(temporary_suffix)
    temporary.write_text(updated)
    os.replace(temporary, path)
    return 'enabled' if enabled else 'disabled'


def compile_command(record: dict, source: Path, output: Path, includes: list[Path]) -> list[str]:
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
        raise SystemExit('compile record lacks source/-o replacement')
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                '-Wno-missing-field-initializers', '-Wno-missing-braces',
                '-Wno-missing-designated-field-initializers',
                '-Wno-c99-designator', '-Wno-reorder-init-list',
                '-Wno-deprecated-enum-enum-conversion',
                '-Wno-unnecessary-virtual-specifier', '-Wno-deprecated-declarations']
    for include in includes:
        command += ['-I', str(include)]
    return command


def build_sources(tree: Path, out: Path, sources: list[Path],
                 includes: list[Path]) -> list[Path]:
    record_path = tree / RECORD
    if not record_path.is_file():
        raise SystemExit(f'missing compile record {record_path}')
    record = json.loads(record_path.read_text().strip().rstrip(','))
    out.mkdir(parents=True, exist_ok=True)
    objects = []
    for source in sources:
        output = out / (source.stem + '.o')
        result = subprocess.run(compile_command(record, source, output, includes),
                                cwd=record['directory'], capture_output=True, text=True)
        (out / f'{output.stem}.compile.log').write_text(result.stdout + result.stderr)
        if result.returncode:
            raise SystemExit(f'{source.name} compile failed:\n{(result.stdout + result.stderr)[-5000:]}')
        data = output.read_bytes()
        if len(data) < 32 or struct.unpack_from('<I', data)[0] != 0xfeedfacf:
            raise SystemExit(f'{output} is not Mach-O')
        if struct.unpack_from('<i', data, 4)[0] != 0x0100000c:
            raise SystemExit(f'{output} is not arm64')
        objects.append(output)
    return objects


def archive_objects(archive: Path, objects: list[Path]) -> None:
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', str(archive), *map(str, objects)], check=True)
