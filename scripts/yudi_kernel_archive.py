#!/usr/bin/env python3
"""Shared helpers for optional yudi freestanding kernel archives."""
from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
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
    pattern = re.compile(r'(?<!\S)' + re.escape(flag) + r'(?!\S)')
    present = pattern.search(value) is not None
    if enabled == present:
        return 'unchanged'
    if enabled:
        updated_value = value + ' ' + flag if value else flag
    else:
        match = pattern.search(value)
        start, end = match.span()
        if start > 0 and value[start - 1].isspace():
            start -= 1
        elif end < len(value) and value[end].isspace():
            end += 1
        updated_value = value[:start] + value[end:]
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
                  includes: list[Path],
                  defines: dict[Path, list[str]] | None = None) -> list[Path]:
    record_path = tree / RECORD
    if not record_path.is_file():
        raise SystemExit(f'missing compile record {record_path}')
    record = json.loads(record_path.read_text().strip().rstrip(','))
    out.mkdir(parents=True, exist_ok=True)
    objects = []
    for source in sources:
        output = out / (source.stem + '.o')
        command = compile_command(record, source, output, includes)
        if defines and defines.get(source):
            command += list(defines[source])
        result = subprocess.run(command,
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


def archive_tool() -> str:
    """Return an ar that emits the Darwin __.SYMDEF SORTED index.

    GNU ar on this Linux host creates a GNU symbol table that ld64 may ignore,
    producing misleading "file built for iOS-arm64" warnings. Prefer the XNU
    toolchain's BSD ar and keep an explicit YUDI_AR escape hatch.
    """
    override = os.environ.get('YUDI_AR')
    if override:
        return override
    for directory in os.environ.get('XNU_TOOLCHAIN_BIN', '').split():
        candidate = Path(directory) / 'ar'
        if candidate.is_file():
            return str(candidate)
    for candidate in (Path('/opt/unixnu-linux/CommandLineTools/usr/bin/ar'),
                      Path('/opt/unixnu-linux/XcodeDefault.xctoolchain/usr/bin/ar')):
        if candidate.is_file():
            return str(candidate)
    found = shutil.which('xcrun')
    if found:
        return 'xcrun'
    return 'ar'


def parse_archive_members(stdout: str) -> list[str]:
    """Parse `ar t` one member per line, excluding only symbol-table metadata."""
    members: list[str] = []
    for raw in stdout.splitlines():
        member = raw.strip()
        if not member:
            continue
        if member in ('__.SYMDEF', '__.SYMDEF SORTED'):
            continue
        members.append(member)
    return members


def archive_object_members(archive: Path) -> list[str]:
    tool = archive_tool()
    command = [tool]
    if Path(tool).name == 'xcrun':
        command.append('ar')
    command += ['t', str(archive)]
    result = subprocess.run(command, check=True, capture_output=True, text=True)
    return parse_archive_members(result.stdout)


def archive_objects(archive: Path, objects: list[Path]) -> None:
    archive.unlink(missing_ok=True)
    tool = archive_tool()
    command = [tool]
    if Path(tool).name == 'xcrun':
        command.append('ar')
    command += ['rcs', str(archive), *map(str, objects)]
    subprocess.run(command, check=True)
