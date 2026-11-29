#!/usr/bin/env python3
"""Build the yudi ApplePMGR bridge for AMFI (unverified power backend).

The pinned ipados-17.7.11-21H461 kernelcache has no Apple PMGR device on
SM8475, so com.apple.driver.ApplePMGR never publishes an ApplePMGRNub and the
unmodified AMFI kext panics with "AMFI: No PMGR?" (ConfigurationSettings.cpp:235).

This archive supplies a ShengPlatformPower provider with the exact original
ApplePMGR storage and vtable ABI, then publishes the original ApplePMGRNub
class over it when the kernel boots with yudi-pmgr=2. No hardware power
operation is implemented: every overridden power slot stops explicitly, and
the original AON read/write stubs are inherited unchanged.

Adapted from the yudi reference port (admin/Unixnu, yudi branch 4685bf62,
scripts/build-platform-power.py). The reference hardcodes the runtime
addresses; this script derives them from the pinned kernelcache plus the
prelink slide of the current build (kernel/kernel.json), the same rule
build-yudi-ufs.py uses for the storage bindings. Read-only analysis: the
original executable is never modified.

Usage (run by the kernel step):
  build-platform-power.py [--tree TREE] [--kernelcache FILE] [--slide N]
"""
import argparse
import hashlib
import json
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/sheng-platform-power'
KERNELCACHE_PIN = 'f18b4df865405f2a287b84977d7aca745e056d656d9fc9df1662970ce2969de7'

# Exact original-component addresses, in the pinned kernelcache address space.
# com.apple.driver.ApplePMGR __TEXT_EXEC starts at 0xfffffff0059f0000. The
# prelinker moves every original module by one global slide, so the runtime
# address of each symbol is kernelcache + slide (see the audit below, which
# re-checks the instruction contracts on every build).
KERNELCACHE = {
    'ctor': 0xfffffff0059f003c,
    'dtor': 0xfffffff0059f019c,
    'gMetaClass': 0xfffffff007adf490,
    'readAon': 0xfffffff005a20fbc,
    'writeAon': 0xfffffff005a20fc4,
    'nubCreate': 0xfffffff005a22568,
    'nubRead': 0xfffffff005a24adc,
    'nubWrite': 0xfffffff005a230ec,
    'vtable': 0xfffffff006ce26d8,
    'nubName': 0xfffffff0052dde02,
}
NAMES = {
    'ctor': '__ZN9ApplePMGRC2EPK11OSMetaClass',
    'dtor': '__ZN9ApplePMGRD2Ev',
    'gMetaClass': '__ZN9ApplePMGR10gMetaClassE',
    'readAon': '__ZN9ApplePMGR7readAonEv',
    'writeAon': '__ZN9ApplePMGR8writeAonEy',
    'nubCreate': '_sheng_original_pmgr_nub_create',
    'nubRead': '_sheng_original_pmgr_nub_read',
    'nubWrite': '_sheng_original_pmgr_nub_write',
}
BASE_IMPORTS = {NAMES[key] for key in ('ctor', 'dtor', 'gMetaClass', 'readAon', 'writeAon')}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def fail(message):
    raise SystemExit('build-platform-power: ' + message)


def run(command, **kwargs):
    return subprocess.check_output([str(value) for value in command], timeout=120, **kwargs)


def require(value, message):
    if not value:
        fail(message)


def locate_kernelcache(tree, explicit):
    if explicit:
        require(explicit.is_file(), f'kernelcache not found: {explicit}')
        return explicit
    rel = Path('ipsw/21H461/kernelcache.decompressed')
    for base in (tree, *tree.parents):
        if (base / rel).is_file():
            return base / rel
    fail('kernelcache.decompressed not found; pass --kernelcache')


def slide_of(tree, explicit):
    if explicit is not None:
        return explicit
    kernel_json = tree.parent / 'kernel/kernel.json'
    require(kernel_json.is_file(), f'{kernel_json} missing; build the kernel once first')
    return int(json.loads(kernel_json.read_text()).get('slide', -0x1000000))


def verify_original(kernelcache, slide):
    """Read the original kext's ABI from the pinned cache and shift it by the slide."""
    original = kernelcache.read_bytes()
    require(digest(original) == KERNELCACHE_PIN,
            f'kernelcache sha256 {digest(original)[:16]} != board pin')
    import native_prelink as np
    meta = np.macho(original)

    def read(va, size):
        at = np.backed_offset(meta['segments'], va, size, len(original))
        return original[at:at + size]

    def words(va, expected):
        got = struct.unpack('<' + 'I' * len(expected), read(va, 4 * len(expected)))
        require(got == expected, f'instruction contract changed at {va:#x}: {[hex(v) for v in got]}')

    # The constructor forms the vtable pointer with ADRP/ADD and stores it at
    # this+0; that pointer must be the original vtable, and slots 320/321 of
    # that table must be the AON read/write stubs AMFI's read/OR/write imports.
    first, second, store = struct.unpack('<3I', read(KERNELCACHE['ctor'] + 0x1c, 12))
    require(first & 0x9f00001f == 0x90000008 and
            second & 0xffc003ff == 0x91000108 and store == 0xf9000008,
            'ApplePMGR constructor must form and store the vtable pointer')
    imm = ((first >> 5) & 0x7ffff) << 2 | ((first >> 29) & 3)
    if imm & (1 << 20):
        imm -= 1 << 21
    vtable = ((KERNELCACHE['ctor'] + 0x1c) & ~4095) + (imm << 12) + ((second >> 10) & 4095)
    require(vtable == KERNELCACHE['vtable'], 'ApplePMGR vtable address differs')
    slots = struct.unpack('<2Q', read(vtable + 320 * 8, 16))
    require(slots == (KERNELCACHE['readAon'], KERNELCACHE['writeAon']), 'AON vtable slots differ')
    words(KERNELCACHE['readAon'], (0x12800000, 0xd65f03c0))    # mov w0, #-1; ret
    words(KERNELCACHE['writeAon'], (0xd65f03c0,))              # ret
    require(read(KERNELCACHE['nubName'], 13) == b'ApplePMGRNub\0', 'nub class name differs')
    # AMFI imports these two helpers from the nub's provider field at +0x88.
    words(KERNELCACHE['nubRead'], (0xf9404400, 0xb4000080, 0xf9400008,
                                   0xf9450101, 0xd61f0020, 0x12800000, 0xd65f03c0))
    words(KERNELCACHE['nubWrite'], (0xf9404400, 0xb4000080, 0xf9400008,
                                    0xf9450502, 0xd61f0040, 0xd65f03c0))
    dtor = struct.unpack('<I', read(KERNELCACHE['dtor'], 4))[0]
    require(dtor != 0 and (dtor & 0xFC000000) == 0x14000000,
            'ApplePMGR destructor entry differs (expected a branch)')

    bindings = {}
    for key, name in NAMES.items():
        address = KERNELCACHE[key] + slide
        require(-(1 << 63) <= address < (1 << 64), f'{key} slides out of range')
        bindings[name] = address
    return bindings, slide, vtable + slide


def generate_abi():
    OUT.mkdir(parents=True, exist_ok=True)
    header = '''// Generated exact storage/slot ABI; private fields stay opaque.
#pragma once
#include <IOKit/IOPMGR.h>
class ApplePMGR : public IOPMGR {
 OSDeclareAbstractStructors(ApplePMGR)
 unsigned char originalPrivate[0x4b8a8-sizeof(IOPMGR)];
public:
'''
    guards = ''
    for index in range(177, 340):
        if index == 320:
            header += ' virtual uint32_t readAon();\n'
        elif index == 321:
            header += ' virtual void writeAon(uint64_t);\n'
        else:
            header += f' virtual void opaque{index}() = 0;\n'
            guards += f' void opaque{index}() override {{ unavailable({index}); }}\n'
    header += '};\nstatic_assert(sizeof(ApplePMGR)==0x4b8a8,"Original provider storage");\n'
    (OUT / 'OriginalPMGRABI.h').write_text(header)
    (OUT / 'GuardedPMGRSlots.inc').write_text(guards)


def compile_source():
    from kernel_target import check_object
    source = ROOT / 'scripts/ShengPlatformPower.cpp'
    obj = OUT / 'ShengPlatformPower.o'
    record = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/'
                         'IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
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
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-c99-designator',
                '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
                '-Wno-unnecessary-virtual-specifier', '-Wno-missing-designated-field-initializers',
                '-I', str(OUT), '-I', str(ROOT / '.cache/xnu-work/osfmk')]
    result = subprocess.run(command, cwd=record['directory'], capture_output=True, text=True)
    (OUT / 'compile.log').write_text(result.stdout + result.stderr)
    require(result.returncode == 0, 'ShengPlatformPower compile failed:\n' +
            (result.stdout + result.stderr)[-3000:])
    raw = obj.read_bytes()
    check_object(raw, source.name)
    return raw


def audit_object(raw):
    import native_prelink as np
    info = np.macho(raw)
    sym_at = next(at for cmd, at, _ in info['commands'] if cmd == 2)
    at, count, strings, _ = struct.unpack_from('<4I', raw, sym_at + 8)
    symbols = []
    for index in range(count):
        ix, kind, _, _, address = struct.unpack_from('<IBBHQ', raw, at + index * 16)
        symbols.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), address, kind))
    vtable = next(va for name, va, _ in symbols if name == '__ZTV18ShengPlatformPower')
    relocations = {}
    for segment in info['segments']:
        for section in segment['sections']:
            if section['va'] <= vtable < section['va'] + section['size']:
                offset, entries = struct.unpack_from('<2I', raw, section['command_offset'] + 56)
                for index in range(entries):
                    where, bits = struct.unpack_from('<2I', raw, offset + index * 8)
                    if bits >> 27 & 1 and bits >> 28 == 0 and bits >> 25 & 3 == 3:
                        relocations[section['va'] + where] = symbols[bits & 0xffffff][0]
    entries = [relocations.get(vtable + 16 + index * 8) for index in range(340)]
    require(all(entries) and vtable + 16 + 340 * 8 not in relocations,
            'Exact 340-entry provider table')
    for slot, name in enumerate(entries):
        if slot in (0, 1, 7) or 168 <= slot < 340 and slot not in (320, 321):
            require('18ShengPlatformPower' in name, f'Own guard/lifecycle required at slot {slot}')
        elif slot in (320, 321):
            require(name in BASE_IMPORTS, f'Only the original AON implementations at slot {slot}')
        else:
            require(name, f'Inherited IOService entry missing at slot {slot}')
    undefined = {name for name, _, kind in symbols if kind == 1 and name in BASE_IMPORTS}
    require(undefined == BASE_IMPORTS, 'All and only audited ApplePMGR imports')
    return vtable, raw


def late_object(raw):
    """Drop the mod_init entry and globalize the initializer for sheng_pmgr_run()."""
    data = bytearray(raw)
    command_at = 32
    for _ in range(struct.unpack_from('<I', data, 16)[0]):
        command, length = struct.unpack_from('<II', data, command_at)
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, command_at + 64)[0]
            for index in range(nsects):
                section_at = command_at + 72 + index * 80
                if data[section_at:section_at + 16].rstrip(b'\0') == b'__mod_init_func':
                    struct.pack_into('<Q', data, section_at + 40, 0)
                    struct.pack_into('<I', data, section_at + 60, 0)
        elif command == 2:
            symoff, nsyms, stroff, _ = struct.unpack_from('<4I', data, command_at + 8)
            for index in range(nsyms):
                entry = symoff + index * 16
                strx, kind = struct.unpack_from('<IB', data, entry)
                name = data[stroff + strx:data.index(b'\0', stroff + strx)]
                if name == b'__GLOBAL__sub_I_ShengPlatformPower.cpp':
                    data[entry + 4] = (kind & ~0x10) | 0x01
        command_at += length
    return bytes(data)


def text_section(blob):
    import native_prelink as np
    section = next(s for seg in np.macho(blob)['segments'] for s in seg['sections']
                   if s['name'] == '__text')
    return blob[section['fileoff']:section['fileoff'] + section['size']]


def main():
    from kernel_target import TRIPLE
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=ROOT)
    parser.add_argument('--kernelcache', type=Path)
    parser.add_argument('--slide', type=lambda value: int(value, 0))
    args = parser.parse_args()
    tree = args.tree.resolve()
    OUT.mkdir(parents=True, exist_ok=True)
    sys.path.insert(0, str(tree / 'kits/XnuPrelink'))
    sys.path.insert(0, str(tree / 'scripts'))

    kernelcache = locate_kernelcache(tree, args.kernelcache)
    slide = slide_of(tree, args.slide)
    bindings, slide, vtable = verify_original(kernelcache, slide)
    print(f'kernelcache: {kernelcache} slide {slide:#x} vtable {vtable:#x}')

    generate_abi()
    raw = compile_source()
    audit_object(raw)
    late = late_object(raw)
    require(text_section(raw) == text_section(late), 'Late registration cannot change instructions')
    (OUT / 'ShengPlatformPower.late.o').write_bytes(late)

    asm = OUT / 'original-bindings.S'
    asm.write_text(''.join(f'.globl {name}\n.set {name}, {address:#x}\n'
                           for name, address in bindings.items()))
    run(['xcrun', 'clang', '-target', TRIPLE, '-c', asm, '-o', OUT / 'original-bindings.o'])

    archive = OUT / 'libShengPlatformPower.a'
    archive.unlink(missing_ok=True)
    run(['xcrun', 'ar', 'rcs', archive, OUT / 'ShengPlatformPower.late.o',
         OUT / 'original-bindings.o'])
    (OUT / 'build-report.json').write_text(json.dumps({
        'source_sha256': digest((tree / 'scripts/ShengPlatformPower.cpp').read_bytes()),
        'kernelcache_sha256': KERNELCACHE_PIN,
        'prelink_slide': slide,
        'archive_sha256': digest(archive.read_bytes()),
        'bindings': {name: hex(address) for name, address in bindings.items()},
        'virtual_entries': 340,
        'mode': 'opt-in publication/refusal bridge; not a functional power backend',
        'runtime_qualified': False,
        'original_executable_modified': False,
    }, indent=2) + '\n')
    print('PASS: original ApplePMGR ABI verified; exact 340-entry guarded provider')


if __name__ == '__main__':
    main()
