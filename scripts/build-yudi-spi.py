#!/usr/bin/env python3
"""Build the yudi GENI SPI / Novatek archive (spec 7.3.5, C113).

scripts/YudiSpi.cpp brings SE13 up in three boot-arg gated steps; the bus is
UniXNU's QcomGeniSpi library and the identification is the pinned
ShengNovatekTouch protocol (Apache-2.0). Both are compiled here against the
kernel's own compile records, so the objects match the kernel target exactly.

The protocol is a vendored, hash-pinned copy of ShengNovatekTouch
(scripts/nvt, Apache-2.0): a kernel update cannot silently change the
bootloader sequence and the build needs no network.

The controller is flashless, so the firmware image the bootloader downloads is
compiled into the archive as a byte array (build/yudi-spi/NvtFirmware.c). The
image path is looked up once, its hash is recorded in the build report, and the
partition table is re-derived here so the log can be checked against it. When
no image is found the archive still builds and stage 9 reports the omission.

Usage (run by the kernel step):
  build-yudi-spi.py [--tree TREE] [--check] [--firmware PATH]
"""
import argparse
import hashlib
import json
import os
import struct
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/yudi-spi'
CPP_RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
C_RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json'
NVT_DIR = 'scripts/nvt'
NVT_SOURCES = {'NvtProtocol.c': '6977754228df878ef6c708111495f808c7cc25607dd82ac9023e231a37434191',  # C167/C169/C177 yudi point slots
               'NvtProtocol.h': '4d6f44f47dbafaf69f464b855296af2516738a6a6db8eb041f34d1f54451dcca'}
FW_NAME = 'novatek_nt36532_m80_fw_csot.bin'
FW_SHA256 = '3a1e294219570984698211b9c0d3e7cda736848ff2aef5d8d4d5d9619381634d'
FW_CANDIDATES = ('build/fw', str(Path.home() / 'yudi-rom/fw'))


def fail(message):
    raise SystemExit('build-yudi-spi: ' + message)


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def unixnu_tree():
    """The UniXNU checkout that carries drivers/QcomGeniSpi."""
    candidates = []
    if os.environ.get('UNIXNU'):
        candidates.append(Path(os.environ['UNIXNU']))
    device = os.environ.get('UNIXNU_DEVICE')
    if device:
        candidates.append(Path(device).parent / 'UniXNU')
    candidates.append(ROOT.parent / 'UniXNU')
    candidates.append(Path(__file__).resolve().parents[2] / 'UniXNU')
    for candidate in candidates:
        if (candidate / 'drivers/QcomGeniSpi/GeniSpi.c').is_file():
            return candidate.resolve()
    fail('drivers/QcomGeniSpi/GeniSpi.c not found; set UNIXNU to the core checkout')


def load_record(path):
    if not path.is_file():
        fail(f'{path} missing; build the kernel once first')
    return json.loads(path.read_text().strip().rstrip(','))


def compile_command(record, source, output, include, defines):
    """The kernel's own arguments, minus warnings and dependency plumbing."""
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
    for name in defines:
        command += ['-D', name]
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                '-Wno-missing-designated-field-initializers']
    if source.suffix != '.c':
        command += ['-Wno-c99-designator', '-Wno-reorder-init-list',
                    '-Wno-deprecated-enum-enum-conversion',
                    '-Wno-unnecessary-virtual-specifier',
                    '-Wno-deprecated-declarations']
    return command


def compile_source(record, source, output, include, defines):
    from kernel_target import check_object
    command = compile_command(record, source, output, include, defines)
    result = subprocess.run(command, cwd=record['directory'], capture_output=True, text=True)
    (OUT / (source.stem + '.log')).write_text(result.stdout + result.stderr)
    if result.returncode:
        fail(f'{source.name} compile failed:\n' + (result.stdout + result.stderr)[-4000:])
    check_object(output.read_bytes(), source.name)
    return output


def protocol_sources():
    """The vendored protocol pair, checked against the pinned hashes."""
    pairs = [(ROOT / NVT_DIR / name, expected) for name, expected in NVT_SOURCES.items()]
    for path, expected in pairs:
        if not path.is_file():
            fail(f'{path} missing; scripts/nvt must carry the pinned protocol')
        actual = digest(path)
        if actual != expected:
            fail(f'{path} hash {actual} is not the pinned {expected}')
    return pairs[0][0]


def firmware_crc(data, length, avail):
    """nvt_crc32_words: word-wise CRC-32 (0x04c11db7, init 0xffffffff) over (length+4)/4 words."""
    checksum, words = 0xffffffff, (length + 4) // 4
    for i in range(words):
        word = 0
        for byte in range(4):
            at = i * 4 + byte
            if at < avail:
                word |= data[at] << (8 * byte)
        checksum ^= word
        for _ in range(32):
            checksum = ((checksum << 1) ^ 0x04c11db7) & 0xffffffff if checksum & 0x80000000 \
                else (checksum << 1) & 0xffffffff
    return checksum


def firmware_image(explicit):
    """The extracted Novatek image, its partition table, or None."""
    candidates = [Path(explicit)] if explicit else \
        [ROOT / directory / FW_NAME for directory in FW_CANDIDATES]
    for path in candidates:
        if path.is_file():
            break
    else:
        print('build-yudi-spi: no ' + FW_NAME + '; stage 9 will report the missing image')
        return None, None
    data = path.read_bytes()
    if digest(path) != FW_SHA256:
        print(f'build-yudi-spi: {path} is not the image this probe was written for '
              f'({digest(path)}); compiling it anyway')
    end, = struct.unpack_from('<I', data, 0)
    if len(data) < 0x40 or end < 0x30 or end > len(data):
        fail(f'{path}: header end {end:#x} outside the image')
    parts = []
    for index in range(2):
        bin_addr, sram_addr, size = struct.unpack_from('<III', data, index * 12)
        if bin_addr + size > len(data):
            fail(f'{path}: partition {index} runs past the image')
        parts.append({'name': 'ILM' if index == 0 else 'DLM', 'bin': bin_addr,
                      'sram': sram_addr, 'size': size,
                      'crc': firmware_crc(data[bin_addr:], size, len(data) - bin_addr)})
    return path, {'bytes': len(data), 'cascade_2nd_header': (data[0x20] >> 1) & 1,
                  'partitions': parts, 'sha256': digest(path)}


def write_firmware_source(path, data):
    """A C array, so the image travels with the kernel instead of a filesystem."""
    body = ','.join(f'{byte:#04x}' for byte in data)
    (OUT / 'NvtFirmware.c').write_text(
        '// Generated by build-yudi-spi.py from the vendor image; do not edit.\n'
        '#include <stddef.h>\n'
        'const unsigned char yudi_nvt_fw[] __attribute__((aligned(64))) = {' + body + '};\n'
        'const unsigned long yudi_nvt_fw_size = sizeof yudi_nvt_fw;\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=ROOT)
    parser.add_argument('--check', action='store_true',
                        help='only report the inputs and records')
    parser.add_argument('--firmware', type=Path,
                        help=f'the extracted {FW_NAME} (default: build/fw or ~/yudi-rom/fw)')
    args = parser.parse_args()
    tree = args.tree.resolve()
    if tree != ROOT:
        fail(f'this archive only builds in its own tree ({ROOT})')
    unixnu = unixnu_tree()
    cpp_record = load_record(ROOT / CPP_RECORD)
    c_record = load_record(ROOT / C_RECORD)
    spi_source = ROOT / 'scripts/YudiSpi.cpp'
    if not spi_source.is_file():
        fail(f'{spi_source} missing')
    nvt = protocol_sources()
    image_path, image = firmware_image(args.firmware)
    if args.check:
        print(f'PASS: {unixnu}/drivers/QcomGeniSpi, records {Path(CPP_RECORD).name}/'
              f'{Path(C_RECORD).name}, protocol {nvt.name}, image '
              f'{image_path or "-"}')
        return
    OUT.mkdir(parents=True, exist_ok=True)
    gcc = unixnu / 'drivers/QcomGeniSpi'
    include = [gcc, nvt.parent]
    defines = ['YUDI_SPI_WITH_NVT'] + (['YUDI_SPI_WITH_FW'] if image else [])
    objects = [
        compile_source(cpp_record, spi_source, OUT / 'YudiSpi.o', include, defines),
        compile_source(c_record, gcc / 'GeniSpi.c', OUT / 'GeniSpi.o', include, defines),
        compile_source(c_record, nvt, OUT / 'NvtProtocol.o', include, defines),
    ]
    if image:
        write_firmware_source(OUT / 'NvtFirmware.c', image_path.read_bytes())
        objects.append(compile_source(c_record, OUT / 'NvtFirmware.c',
                                      OUT / 'NvtFirmware.o', include, defines))
    archive = OUT / 'libYudiSpi.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', str(archive), *[str(o) for o in objects]], check=True)
    (OUT / 'build-report.json').write_text(json.dumps({
        'geni_spi_source': 'drivers/QcomGeniSpi',
        'protocol_source': f'{NVT_DIR}/NvtProtocol.c (ShengNovatekTouch 4d6133c3)',
        'firmware': dict(image or {}, source=str(image_path) if image_path else None),
        'objects': {o.name: digest(o) for o in objects},
        'sources': {str(p.name): digest(p) for p in
                    [spi_source, ROOT / 'scripts/YudiLogConfig.h', gcc / 'GeniSpi.c', nvt] +
                    ([image_path] if image else [])},
        'archive_sha256': digest(archive),
        'runtime_qualified': False,
    }, indent=2) + '\n')
    print(f'PASS: {archive} ({archive.stat().st_size} B, protocol=True, '
          f'image={image["bytes"] if image else 0} B)')


if __name__ == '__main__':
    main()
