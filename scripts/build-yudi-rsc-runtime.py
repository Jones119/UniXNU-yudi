#!/usr/bin/env python3
"""Build the single shared apps RSC runtime archive for all device writers.

The archive contains the software lease model, the process-wide registry and
atomic singleton, and the XNU IORecursiveLock adapter.  It deliberately has no
keyboard/GPU policy, transport, MMIO sequence or host test platform stubs.
"""
import hashlib
import json
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/yudi-rsc-runtime'
CPP_RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
C_RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json'

# kind, source, object.  Each device translation unit appears exactly once.
SOURCES = [
    ('c', 'yudi-gpu/yudi_icc_lease.c', 'yudi_icc_lease.o'),
    ('c', 'yudi_rsc_runtime.c', 'yudi_rsc_runtime.o'),
    ('cpp', 'yudi_rsc_runtime_xnu.cpp', 'yudi_rsc_runtime_xnu.o'),
]


def fail(message):
    raise SystemExit('build-yudi-rsc-runtime: ' + message)


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def load_record(path):
    if not path.is_file():
        fail(f'{path} missing; build the kernel once first')
    return json.loads(path.read_text().strip().rstrip(','))


def compile_command(record, source, output, include):
    arguments, command, index = record['arguments'], [record['arguments'][0]], 1
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            command.append(str(source))
        elif value == '-o':
            command += ['-o', str(output)]
            index += 1
        elif value in ('-MF', '-MT', '-MQ', '-MJ', '-MD', '-MMD', '-MP'):
            if value in ('-MF', '-MT', '-MQ', '-MJ'):
                index += 1
        elif value == '-Xclang' and index + 1 < len(arguments) and arguments[index + 1].startswith('-W'):
            index += 1
        elif not value.startswith('-W'):
            command.append(value)
        index += 1
    for directory in include:
        command += ['-I', str(directory)]
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                '-Wno-missing-designated-field-initializers']
    if source.suffix == '.cpp':
        command += ['-Wno-c99-designator', '-Wno-reorder-init-list',
                    '-Wno-deprecated-enum-enum-conversion',
                    '-Wno-unnecessary-virtual-specifier',
                    '-Wno-deprecated-declarations']
    return command


def compile_source(record, source, output, include):
    from kernel_target import check_object
    result = subprocess.run(compile_command(record, source, output, include),
                            cwd=record['directory'], capture_output=True, text=True)
    (OUT / (source.stem + '.log')).write_text(result.stdout + result.stderr)
    if result.returncode:
        fail(f'{source.name} compile failed:\n' + (result.stdout + result.stderr)[-5000:])
    check_object(output.read_bytes(), source.name)
    return output


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    cpp_record = load_record(ROOT / CPP_RECORD)
    c_record = load_record(ROOT / C_RECORD)
    include = [ROOT / 'scripts', ROOT / 'scripts/yudi-gpu']
    objects = []
    for kind, relative, object_name in SOURCES:
        source = ROOT / 'scripts' / relative
        if not source.is_file():
            fail(f'{source} missing')
        objects.append(compile_source(cpp_record if kind == 'cpp' else c_record,
                                      source, OUT / object_name, include))
    archive = OUT / 'libYudiRscRuntime.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', str(archive), *[str(o) for o in objects]],
                   check=True)
    (OUT / 'build-report.json').write_text(json.dumps({
        'sources': {relative: digest(ROOT / 'scripts' / relative)
                    for _, relative, _ in SOURCES},
        'objects': [object_name for _, _, object_name in SOURCES],
        'archive_sha256': digest(archive),
        'singleton': 'yudi_rsc_runtime',
        'hardware_rsc_generation': 'UNKNOWN',
        'runtime_qualified': False,
    }, indent=2) + '\n')
    print(f'PASS: {archive} ({archive.stat().st_size} B)')


if __name__ == '__main__':
    main()
