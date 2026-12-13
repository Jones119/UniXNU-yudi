#!/usr/bin/env python3
"""Build the yudi crash-report exporter archive (spec 6.13.6).

scripts/YudiCrashLog.cpp is the consumer of the Data volume's CrashReporter
directory: it picks the newest SpringBoard*.ips and copies the interesting JSON
windows into XNU's message ring, which scripts/YudiBootLog.cpp mirrors into the
persistent window. It exists because the FrontBoardServices validator that
SpringBoard traps in (unslid 0x19f3d0500, +0x244) has a "<redacted>" local
symbol and unmapped format-string pages in the extracted cache (C101).

The object is compiled with the kernel's own compile record, the same rule
scripts/build-yudi-boot-log.py follows. board.toml lists this archive after
build-gop-legacy-display.py, because YudiDisplayProbe.o references
yudi_crash_log_scan().

Usage (run by the kernel step):
  build-yudi-crash-log.py [--tree TREE]
"""
import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/yudi-crash-log'
RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'


def fail(message):
    raise SystemExit('build-yudi-crash-log: ' + message)


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def run(command, **kwargs):
    return subprocess.run([str(value) for value in command], check=True, **kwargs)


def compile_source():
    from kernel_target import check_object
    source = ROOT / 'scripts/YudiCrashLog.cpp'
    if not source.is_file():
        fail(f'{source} missing')
    obj = OUT / 'YudiCrashLog.o'
    record_path = ROOT / RECORD
    if not record_path.is_file():
        fail(f'{record_path} missing; build the kernel once first')
    record = json.loads(record_path.read_text().strip().rstrip(','))
    command, index, arguments = [], 0, record['arguments']
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            command.append(str(source))
        elif value == '-o':
            command += ['-o', str(obj)]
            index += 1
        elif value == '-Xclang' and index + 1 < len(arguments) and arguments[index + 1].startswith('-W'):
            index += 1
        elif not value.startswith('-W'):
            command.append(value)
        index += 1
    command += ['-I', str(ROOT / 'scripts')]
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                '-Wno-c99-designator', '-Wno-reorder-init-list',
                '-Wno-deprecated-enum-enum-conversion',
                '-Wno-missing-designated-field-initializers',
                # Kernel containers and SMR headers trigger C++ warnings in
                # final classes and volatile assignments under this compiler.
                '-Wno-deprecated-volatile', '-Wno-unnecessary-virtual-specifier']
    result = subprocess.run(command, cwd=record['directory'], capture_output=True, text=True)
    (OUT / 'compile.log').write_text(result.stdout + result.stderr)
    if result.returncode != 0:
        fail('YudiCrashLog compile failed:\n' + (result.stdout + result.stderr)[-3000:])
    check_object(obj.read_bytes(), source.name)
    return obj


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=ROOT)
    args = parser.parse_args()
    tree = args.tree.resolve()
    if tree != ROOT:
        fail(f'this archive only builds in its own tree ({ROOT})')
    sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))
    sys.path.insert(0, str(ROOT / 'scripts'))
    OUT.mkdir(parents=True, exist_ok=True)
    obj = compile_source()
    archive = OUT / 'libYudiCrashLog.a'
    archive.unlink(missing_ok=True)
    run(['xcrun', 'ar', 'rcs', archive, obj])
    (OUT / 'build-report.json').write_text(json.dumps({
        'source_sha256': {
            'YudiCrashLog.cpp': digest(ROOT / 'scripts/YudiCrashLog.cpp'),
            'YudiCrashSelection.h': digest(ROOT / 'scripts/YudiCrashSelection.h'),
            'YudiGraphicsRegistry.h': digest(ROOT / 'scripts/YudiGraphicsRegistry.h'),
        },
        'archive_sha256': digest(archive),
        'symbols': ['yudi_crash_log_scan', 'yudi_graphics_registry_snapshot'],
        'reads': 'SpringBoard, newest iconservicesagent and newest other .ips (first 1 MiB); triggered-thread/register and usedImages windows; read-only IOService-plane graphics snapshot',
        'runtime_qualified': False,
    }, indent=2) + '\n')
    print(f'PASS: {archive} ({archive.stat().st_size} B)')


if __name__ == '__main__':
    main()
