#!/usr/bin/env python3
"""Build the gated yudi GPUCC diagnostic against the real kernel record.

board.toml builds this archive, but the source yudi_defconfig does not link it.
--enable-link adds it to the generated active .config for a candidate kernel;
--disable-link removes it again. No yudi-gmu boot argument is declared and the
probe is inactive unless the user supplies one. Use --check before a kernel
build, or --tree to point at an existing output tree. Runtime stage 1 only
reads verified GPUCC registers.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import struct
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
OUT = ROOT / 'build/yudi-gpu-diag'


def fail(message: str) -> None:
    raise SystemExit(f'build-yudi-gpu-diag: {message}')


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_macho(path: Path) -> None:
    data = path.read_bytes()
    if len(data) < 32 or struct.unpack_from('<I', data, 0)[0] != 0xfeedfacf:
        fail(f'{path} is not a 64-bit Mach-O')
    cpu_type = struct.unpack_from('<i', data, 4)[0]
    if cpu_type != 0x0100000c:
        fail(f'{path} has unexpected CPU type {cpu_type:#x}')


def active_config() -> Path:
    out = Path(os.environ.get('UNIXNU_OUT', '/home/gaojie/work/out'))
    return out / 'yudi/ipados-17.7.11-21H461/yudi/.config'


def set_linked(path: Path, enabled: bool) -> str:
    """Change only the generated active config, never the source defconfig.

    Returns enabled/disabled when the file changed, unchanged otherwise. The
    exact substring removal makes --disable-link restore the prior argument
    string as long as no other edit happened inside the quoted value.
    """
    text = path.read_text()
    key_lines = list(re.finditer(r'^CONFIG_XNU_EXTRA_LD_ARCHIVES=.*$', text, re.MULTILINE))
    matches = list(re.finditer(r'^CONFIG_XNU_EXTRA_LD_ARCHIVES="([^"]*)"$', text, re.MULTILINE))
    if len(key_lines) != 1 or len(matches) != 1:
        fail(f'{path}: expected exactly one quoted CONFIG_XNU_EXTRA_LD_ARCHIVES; '
             f'found {len(key_lines)} key lines and {len(matches)} quoted values')
    match = matches[0]
    value = match.group(1)
    flag = '-Wl,-force_load,{tree}/build/yudi-gpu-diag/libYudiGpuDiag.a'
    present = flag in value.split()
    if enabled == present:
        return 'unchanged'
    if enabled:
        # Always add exactly one separator. Disabling removes this final
        # separator and flag, preserving any pre-existing trailing whitespace.
        new_value = value + ' ' + flag
    elif value.endswith(' ' + flag):
        new_value = value[:-(len(flag) + 1)]
    elif value == flag:
        # Compatibility with an older enable implementation for empty values.
        new_value = ''
    else:
        fail(f'{path}: {flag} is not at the end of the archive list; inspect edits manually')
    start, end = match.span(1)
    updated = text[:start] + new_value + text[end:]
    temporary = path.with_suffix(path.suffix + '.gpu-diag.tmp')
    temporary.write_text(updated)
    os.replace(temporary, path)
    return 'enabled' if enabled else 'disabled'


def compile_command(record: dict, source: Path, output: Path) -> list[str]:
    arguments = record['arguments']
    command = [arguments[0]]
    index = 1
    replaced_source = replaced_output = False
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
        fail('kernel compile record did not contain source and -o replacements')
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                '-Wno-missing-designated-field-initializers',
                '-Wno-c99-designator', '-Wno-reorder-init-list',
                '-Wno-deprecated-enum-enum-conversion',
                '-Wno-unnecessary-virtual-specifier', '-Wno-deprecated-declarations']
    return command


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path,
                        default=Path('/home/gaojie/work/out/yudi/ipados-17.7.11-21H461/yudi/tree'))
    parser.add_argument('--check', action='store_true')
    parser.add_argument('--enable-link', action='store_true',
                        help='append force_load to the generated active .config (candidate kernel only)')
    parser.add_argument('--disable-link', action='store_true',
                        help='remove this archive from the generated active .config')
    parser.add_argument('--config', type=Path, default=active_config())
    args = parser.parse_args()
    if args.enable_link and args.disable_link:
        fail('--enable-link and --disable-link are mutually exclusive')
    if args.enable_link or args.disable_link:
        if not args.config.is_file():
            fail(f'missing active config {args.config}; run unixnu defconfig yudi_defconfig first')
        state = set_linked(args.config, args.enable_link)
        print(f'{state}: {args.config}')
        if args.enable_link:
            print('Next: rebuild the kernel; the source defconfig and boot arguments are unchanged.')
        return 0
    source = ROOT / 'scripts/YudiGpuDiag.cpp'
    record_path = args.tree / RECORD
    if not source.is_file():
        fail(f'missing {source}')
    if not record_path.is_file():
        fail(f'missing {record_path}; build/prepare the kernel tree first')
    if args.check:
        record = json.loads(record_path.read_text().strip().rstrip(','))
        print(f'PASS: {source.name}; compile record {record_path}; record file {record["file"]}')
        return 0

    record = json.loads(record_path.read_text().strip().rstrip(','))
    OUT.mkdir(parents=True, exist_ok=True)
    output = OUT / 'YudiGpuDiag.o'
    command = compile_command(record, source, output)
    result = subprocess.run(command, cwd=record['directory'], capture_output=True, text=True)
    (OUT / 'compile.log').write_text(result.stdout + result.stderr, encoding='utf-8')
    if result.returncode:
        fail('compile failed:\n' + (result.stdout + result.stderr)[-5000:])
    check_macho(output)
    archive = OUT / 'libYudiGpuDiag.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', str(archive), str(output)], check=True)
    config_path = active_config()
    link_flag = '-Wl,-force_load,{tree}/build/yudi-gpu-diag/libYudiGpuDiag.a'
    active_linked = config_path.is_file() and link_flag in config_path.read_text()
    report = {
        'source': str(source), 'source_sha256': sha256(source),
        'object_sha256': sha256(output), 'archive_sha256': sha256(archive),
        'compile_record': str(record_path), 'record_directory': record['directory'],
        'built_by_board': True, 'source_defconfig_links_archive': False,
        'active_config': str(config_path), 'linked_in_active_config': active_linked,
        'default_boot_argument': False, 'default_hardware_access': False,
        'stage': 'yudi-gmu=1 GPUCC read-only snapshot; no GMU/SMMU/reset/firmware access',
        'runtime_qualified': False,
    }
    (OUT / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'PASS: {archive} ({archive.stat().st_size} B), arm64 Mach-O, gated by yudi-gmu boot arg')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
