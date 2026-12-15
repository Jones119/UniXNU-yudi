#!/usr/bin/env python3
"""Build the C191 yudi keyboard-cover raw-frame probe."""
import hashlib
import json
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/yudi-keyboard'
CPP_RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
C_RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json'


def fail(message):
    raise SystemExit('build-yudi-keyboard: ' + message)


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
    include = [ROOT / 'scripts']
    sources = [ROOT / 'scripts/YudiKeyboardProbe.cpp', ROOT / 'scripts/GeniI2c.c',
               ROOT / 'scripts/NanosicFrame.h',
               ROOT / 'scripts/yudi-gpu/yudi_icc_lease.c']
    # GeniI2c.c is already force-loaded by libYudiBacklight.a; a second copy in
    # this archive would produce duplicate global symbols at the kernel link.
    # The lease/runtime object is keyboard-only until other writers opt in.
    objects = [
        compile_source(cpp_record, sources[0], OUT / 'YudiKeyboardProbe.o',
                       include + [ROOT / 'scripts/yudi-gpu']),
        compile_source(c_record, sources[3], OUT / 'yudi_icc_lease.o',
                       include + [ROOT / 'scripts/yudi-gpu']),
    ]
    archive = OUT / 'libYudiKeyboard.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', str(archive), *[str(o) for o in objects]], check=True)
    (OUT / 'build-report.json').write_text(json.dumps({
        'sources': {p.name: digest(p) for p in sources},
        'archive_sha256': digest(archive),
        'hardware': 'nanosic,803 at 0x4c, i2c@a94000 wrap1 SE5, GPIO50 IRQ',
        'behavior': 'read-only 68-byte frames; no firmware, auth, reset or HID',
        'runtime_qualified': False,
    }, indent=2) + '\n')
    print(f'PASS: {archive} ({archive.stat().st_size} B)')


if __name__ == '__main__':
    main()
