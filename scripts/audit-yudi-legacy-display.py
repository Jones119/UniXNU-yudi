#!/usr/bin/env python3
"""Qualify the original IOMobileFramebufferLegacy layout in the prelinked yudi kernel.

The display archive (scripts/build-gop-legacy-display.py) lays out its owned
IOMobileFramebufferLegacy at the original class's exact extent and binds the
untouched original dispatch targets by absolute address, so it needs the
original IOMobileGraphicsFamily image that this board actually boots.

This board boots a prelinked kernel: the prelink step copies the original
components named in the profile (IOMobileGraphicsFamily and IOSurface are part
of the yudi component set) into the native kernel at their original virtual
addresses, so the addresses read here are the addresses the running kernel
uses. The inputs are kernel/kernel.macho and its prelink report next to the
build tree; they are copied to build/xnu-prelink/ for the archive build.

The checks are the ones scripts/audit-mobile-graphics-legacy.py applies to the
reference candidate: the constructor chain, the 358-entry vtable, the nine
abstract leaves and the 103 original overrides.

The reference port additionally pins a QEMU/HVF observation of the original
class (identity string, parent metaclass 0xfffffff006b31400, object size
0x18a0). This host has no QEMU/HVF and that observation describes the unchanged
original kernelcache, so this board verifies the same facts from the image
itself: the family executable is byte-identical to the qualified 21H461 image
whose layout the observation recorded, and the class identity string is
present. The report states which evidence was used and keeps
runtime_qualified false.

Usage (run by scripts/build-gop-legacy-display.py):
  audit-yudi-legacy-display.py [--tree TREE]
"""
import argparse
import hashlib
import json
import shutil
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FAMILY = 'com.apple.iokit.IOMobileGraphicsFamily'
FAMILY_TEXT_SHA = '2e044ee68c1650397e1435234ca6459206262e4c7ed709cb7131c6f664f9bd9b'
CANDIDATE = 'build/xnu-prelink/native-owner-mobile-graphics-candidate'
ORIGINAL_PARENT_METACLASS = 0xfffffff006b31400
ORIGINAL_GLOBAL_METACLASS = 0xfffffff006b35940
ORIGINAL_INSTANCE_BYTES = 0x18a0


def fail(message):
    raise SystemExit('audit-yudi-legacy-display: ' + message)


def require(value, reason):
    if not value:
        fail(reason)


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def stage_candidate(tree):
    """Copy the prelinked kernel next to the archive inputs; refresh a stale copy."""
    base = tree / CANDIDATE
    base.parent.mkdir(parents=True, exist_ok=True)
    kernel = tree.parent / 'kernel/kernel.macho'
    report = tree.parent / 'kernel/kernel.json'
    require(kernel.is_file() and report.is_file(), f'{kernel} and {report} missing; build the prelinked kernel first')
    if not base.with_suffix('.macho').exists() or digest(base.with_suffix('.macho')) != digest(kernel):
        shutil.copyfile(kernel, base.with_suffix('.macho'))
        shutil.copyfile(report, base.with_suffix('.json'))
    plan = json.loads(base.with_suffix('.json').read_text())
    blob = base.with_suffix('.macho').read_bytes()
    require(hashlib.sha256(blob).hexdigest() == plan['candidate_sha256'],
            'copied candidate differs from the prelink report it carries')
    require(plan['original_executable_sha256'].get(FAMILY) == FAMILY_TEXT_SHA,
            'the prelinked kernel does not carry the qualified 21H461 IOMobileGraphicsFamily')
    return base.with_suffix('.macho'), plan, blob


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=ROOT)
    args = parser.parse_args()
    tree = args.tree.resolve()
    sys.path.insert(0, str(tree / 'kits/XnuPrelink'))
    from native_prelink import macho, backed_offset, exports

    path, plan, blob = stage_candidate(tree)
    image = macho(blob)

    def read(va, count):
        at = backed_offset(image['segments'], va, count, len(blob))
        return blob[at:at + count]

    names = {name: value for value, group in exports(blob, image).items() for name in group}
    text = next((entry for entry in plan['extents'] if entry['module'] == FAMILY and entry['segment'] == '__TEXT_EXEC'), None)
    strings = next((entry for entry in plan['extents'] if entry['module'] == FAMILY and entry['segment'] == '__TEXT'), None)
    data = next((entry for entry in plan['extents'] if entry['module'] == FAMILY and entry['segment'] == '__DATA'), None)
    require(text and strings and data, 'the prelink report lacks the family text/data extents')
    require(hashlib.sha256(read(text['va'], text['size'])).hexdigest() == FAMILY_TEXT_SHA,
            'the complete original executable changed')

    def inside(extent, address):
        return extent['va'] <= address < extent['va'] + extent['size']

    # The addresses below are only meaningful inside the qualified image, so pin
    # them to that extent before reading instructions through them.
    for anchor in (0xfffffff00577b324, 0xfffffff00577b51c, 0xfffffff0057865d8,
                   ORIGINAL_PARENT_METACLASS, ORIGINAL_GLOBAL_METACLASS):
        require(inside(text, anchor) or inside(data, anchor), f'anchor {anchor:#x} lies outside the family image')

    def vptr(pc):
        first, second, third = struct.unpack('<3I', read(pc, 12))
        require(first & 0x9f00001f == 0x90000008 and second & 0xffc003ff == 0x91000108 and third == 0x91004108,
                'constructor does not start with the ADRP/ADD/vptr header')
        immediate = ((first >> 5) & 0x7ffff) * 4 + ((first >> 29) & 3)
        if immediate & (1 << 20):
            immediate -= 1 << 21
        return (pc & ~4095) + (immediate << 12) + ((second >> 10) & 4095) + 16

    def branch(pc):
        word = struct.unpack('<I', read(pc, 4))[0]
        require(word & 0xfc000000 == 0x94000000, 'expected a direct constructor call')
        value = word & 0x3ffffff
        return pc + 4 * (value - (1 << 26) if value & (1 << 25) else value)

    base_vptr = vptr(0xfffffff00577b324)
    service_vptr = vptr(0xfffffff00577b51c)
    legacy_vptr = vptr(0xfffffff0057865d8)
    require(branch(0xfffffff0057865fc) == 0xfffffff00577b510 and branch(0xfffffff00577b540) == 0xfffffff00577b318,
            'the original Legacy -> Service -> Framebuffer constructor chain moved')
    base = struct.unpack('<262Q', read(base_vptr, 262 * 8))
    service = struct.unpack('<262Q', read(service_vptr, 262 * 8))
    require([i for i, (left, right) in enumerate(zip(base, service)) if left != right] == [0, 1, 7],
            'the Service layer adds operational overrides')
    legacy = struct.unpack('<358Q', read(legacy_vptr, 358 * 8))
    require(all(legacy) and read(legacy_vptr + 358 * 8, 24) == bytes(24),
            'the vtable is not 358 nonnull entries followed by an aligned boundary')
    pure = [i for i, value in enumerate(legacy) if value == names['___cxa_pure_virtual']]
    require(pure == [211, 213, 245, 246, 306, 307, 337, 338, 345], 'the abstract leaves moved')
    changed = [i for i, (left, right) in enumerate(zip(base, legacy)) if left != right]
    require(len(changed) == 103 and [i for i in changed if i < 168] == [0, 1, 7, 14, 21, 44, 79, 85, 86, 87, 111, 141, 155],
            'the original generic overrides moved')
    require(names['__ZN9IOService13newUserClientEP4taskPvjPP12IOUserClient'] == base[141],
            'the newUserClient override is not in the native four-argument slot')
    for index, address in enumerate(legacy):
        if index >= 168 and index not in pure:
            require(inside(text, address), 'an inherited generic method left the family executable')

    # Static identity evidence in place of the reference's QEMU observation.
    identity = b'IOMobileFramebufferLegacy\0'
    require(identity in read(strings['va'], strings['size']) or identity in read(data['va'], data['size']),
            'the family image does not carry the IOMobileFramebufferLegacy identity string')
    require(inside(data, ORIGINAL_PARENT_METACLASS) and inside(data, ORIGINAL_GLOBAL_METACLASS),
            'the original metaclasses are not in the family data')

    out = tree / 'build/display-analysis/mobile-graphics-legacy-abi.json'
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(dict(
        candidate_sha256=plan['candidate_sha256'],
        original_sha256=plan['original_sha256'],
        original_family_text_sha256=FAMILY_TEXT_SHA,
        evidence='static: qualified 21H461 family image plus unique class identity; no QEMU/HVF observation on this host',
        runtime_metadata_checkpoint_sha256=None,
        expected_parent_metaclass=hex(ORIGINAL_PARENT_METACLASS),
        expected_instance_bytes=ORIGINAL_INSTANCE_BYTES,
        base_vptr=hex(base_vptr), service_vptr=hex(service_vptr), legacy_vptr=hex(legacy_vptr),
        legacy_instance_bytes=ORIGINAL_INSTANCE_BYTES, legacy_virtual_entries=358,
        abstract_slots=pure, inherited_generic_changes=changed, source_service_operation_overrides=0,
        original_new_user_client=hex(legacy[141]), original_init=hex(legacy[21]), original_start=hex(legacy[86]),
        new_user_client_abi='IOService::newUserClient(task_t,void*,UInt32,IOUserClient**)',
        original_stop=hex(legacy[87]), original_client_initializer=hex(0xfffffff005776810),
        methods=[dict(slot=i, address=hex(value), abstract=i in pure, prototype_qualified=False) for i, value in enumerate(legacy)],
        static_dispatch_audit=True, legacy_runtime_instance_created=False, backend_contract_complete=False,
        original_instructions_modified=False, desktop=False), indent=2) + '\n')
    print(f'PASS: original Legacy has 358 slots with nine abstract leaves at {legacy_vptr:#x} in the prelinked yudi kernel')


if __name__ == '__main__':
    main()
