#!/usr/bin/env python3
"""Build the yudi KTZ8866 backlight archive (display/brightness step).

scripts/YudiBacklight.cpp publishes the two KTZ8866 controllers at I2C 0x11 on
QUPv3_0 SE1/SE5 through the event-driven GENI I2C core (scripts/GeniI2c.c, ported
from UniXNU-sheng, BSD-2-Clause-Patent). Both sources are compiled against the
kernel's own compile records, so the objects match the kernel target.

Usage (run by the kernel step):
  build-yudi-backlight.py [--tree TREE] [--check]
"""
import argparse
import hashlib
import json
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/yudi-backlight'
CPP_RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
C_RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json'


def fail(message):
    raise SystemExit('build-yudi-backlight: ' + message)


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
        elif value in ('-MF', '-MT', '-MQ', '-MJ'):
            index += 1
        elif value in ('-MD', '-MMD', '-MP'):
            pass
        elif value == '-Xclang' and index + 1 < len(arguments) and arguments[index + 1].startswith('-W'):
            index += 1
        elif not value.startswith('-W'):
            command.append(value)
        index += 1
    for directory in include:
        command += ['-I', str(directory)]
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                '-Wno-missing-designated-field-initializers']
    if source.suffix != '.c':
        command += ['-Wno-c99-designator', '-Wno-reorder-init-list',
                    '-Wno-deprecated-enum-enum-conversion',
                    '-Wno-unnecessary-virtual-specifier',
                    '-Wno-deprecated-declarations']
    return command


def compile_source(record, source, output, include):
    from kernel_target import check_object
    command = compile_command(record, source, output, include)
    result = subprocess.run(command, cwd=record['directory'], capture_output=True, text=True)
    (OUT / (source.stem + '.log')).write_text(result.stdout + result.stderr)
    if result.returncode:
        fail(f'{source.name} compile failed:\n' + (result.stdout + result.stderr)[-4000:])
    check_object(output.read_bytes(), source.name)
    return output


def defer_metaclass(obj):
    """Keep the class constructor out of the kernel's early static init.

    YudiDisplayProbe calls yudi_backlight_static_init() after OSMetaClass::preModLoad;
    an entry left in __DATA,__mod_init_func would run before IOKit exists and hang the
    kernel (the same reason build-yudi-touch.py defers its class).
    """
    late = OUT / 'YudiBacklight.late.o'
    subprocess.run(['llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
                    '--globalize-symbol=__GLOBAL__sub_I_YudiBacklight.cpp', str(obj), str(late)],
                   check=True)
    return late


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=ROOT)
    parser.add_argument('--check', action='store_true', help='only report the inputs')
    args = parser.parse_args()
    tree = args.tree.resolve()
    if tree != ROOT:
        fail(f'this archive only builds in its own tree ({ROOT})')
    cpp_record = load_record(ROOT / CPP_RECORD)
    c_record = load_record(ROOT / C_RECORD)
    driver = ROOT / 'scripts/YudiBacklight.cpp'
    core = ROOT / 'scripts/GeniI2c.c'
    for path in (driver, core, ROOT / 'scripts/GeniI2c.h'):
        if not path.is_file():
            fail(f'{path} missing')
    if args.check:
        print(f'PASS: {driver.name}, {core.name}, records '
              f'{Path(CPP_RECORD).name}/{Path(C_RECORD).name}')
        return
    OUT.mkdir(parents=True, exist_ok=True)
    include = [ROOT / 'scripts']
    objects = [
        defer_metaclass(compile_source(cpp_record, driver, OUT / 'YudiBacklight.o', include)),
        compile_source(c_record, core, OUT / 'GeniI2c.o', include),
    ]
    archive = OUT / 'libYudiBacklight.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', str(archive), *[str(o) for o in objects]], check=True)
    (OUT / 'build-report.json').write_text(json.dumps({
        'sources': {str(p.name): digest(p) for p in (driver, core, ROOT / 'scripts/GeniI2c.h')},
        'objects': {o.name: digest(o) for o in objects},
        'archive_sha256': digest(archive),
        'hardware': 'KTZ8866 at 0x11 on i2c@984000 (SE1, SPI 602) and i2c@994000 (SE5, SPI 606)',
        'runtime_qualified': False,
    }, indent=2) + '\n')
    print(f'PASS: {archive} ({archive.stat().st_size} B)')


if __name__ == '__main__':
    main()
