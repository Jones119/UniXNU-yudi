#!/usr/bin/env python3
"""Read a super.img's logical-partition metadata and dump one partition.

lpunpack/simg2img are not installed on this host, so this carries just enough of
liblp to (a) list the partitions with their extents and (b) dump one of them to a
plain image. Only linear extents are supported (zero extents are written as
zeroes), which is all the vendor partition of this board uses.

Usage:
  lp-extract.py super.img --list
  lp-extract.py super.img --dump vendor -o vendor.img
  lp-extract.py super.img --scan NT36532          # grep raw bytes for a tag
"""
import argparse
import struct
import sys
from pathlib import Path

GEOMETRY_MAGIC = 0x616C4467
HEADER_MAGIC = 0x414C5030
SPARSE_MAGIC = 0xED26FF3A
CHUNK_RAW = 0xCAC1
CHUNK_FILL = 0xCAC2
CHUNK_DONT_CARE = 0xCAC3
RESERVED = 4096
GEOMETRY_SIZE = 4096
BLOCK = 4096


class SparseReader:
    """seek/read over an Android sparse image without expanding it on disk."""

    def __init__(self, f):
        self.f = f
        self.spans = []          # (logical_start, length, file_offset | None, fill_byte)
        self.size = 0
        self._load()

    def _load(self):
        f = self.f
        f.seek(0)
        magic, major, minor, fhdr, chdr, blk = struct.unpack('<IHHHHI', f.read(16))
        if magic != SPARSE_MAGIC:
            sys.exit(f'lp-extract: not a sparse image (magic {magic:#x})')
        total_blks, total_chunks = struct.unpack('<II', f.read(8))
        pos = fhdr
        logical = 0
        for _ in range(total_chunks):
            f.seek(pos)
            ctype, _, cblk, csz = struct.unpack('<HHII', f.read(12))
            body = cblk * blk
            if ctype == CHUNK_RAW:
                start = pos + chdr
                self.spans.append((logical, body, start, 0))
                pos = start + body
            elif ctype == CHUNK_FILL:
                fill = f.read(4)[0]
                self.spans.append((logical, body, None, fill))
                pos += csz
            elif ctype == CHUNK_DONT_CARE:
                self.spans.append((logical, body, None, 0))
                pos += csz
            else:                # CRC32 or unknown: skip
                pos += csz
            logical += body
        self.size = total_blks * blk

    def read_at(self, offset, length):
        """Read up to length bytes at logical offset; short only at image end."""
        out = bytearray()
        if offset >= self.size:
            return bytes(out)
        length = min(length, self.size - offset)
        end = offset + length
        for start, span, foff, fill in self.spans:
            if start + span <= offset or start >= end:
                continue
            a = max(offset, start)
            b = min(end, start + span)
            n = b - a
            if foff is None:
                out += bytes([fill]) * n
            else:
                self.f.seek(foff + (a - start))
                out += self.f.read(n)
        return bytes(out)


class ImageFile:
    """Uniform seek/read over a raw or sparse image."""

    def __init__(self, path):
        self.raw = open(path, 'rb')
        magic = struct.unpack('<I', self.raw.read(4))[0]
        self.raw.seek(0)
        self.sparse = SparseReader(self.raw) if magic == SPARSE_MAGIC else None
        self.pos = 0

    def seek(self, offset):
        self.pos = offset

    def read(self, length):
        if self.sparse:
            data = self.sparse.read_at(self.pos, length)
        else:
            self.raw.seek(self.pos)
            data = self.raw.read(length)
        self.pos += len(data)
        return data

    def close(self):
        self.raw.close()


def read_chunks(f, offset, length, size=8 << 20):
    f.seek(offset)
    while length > 0:
        data = f.read(min(size, length))
        if not data:
            return
        yield data
        length -= len(data)


def geometry(f):
    f.seek(RESERVED)
    raw = f.read(52)
    magic, struct_size = struct.unpack_from('<II', raw, 0)
    if magic != GEOMETRY_MAGIC:
        sys.exit(f'lp-extract: no LP geometry at {RESERVED} (magic {magic:#x})')
    _, max_size, slot_count, block = struct.unpack_from('<IIII', raw, 36)
    return {'max_size': max_size, 'slots': slot_count, 'block': block or BLOCK}


def header(f, geom, slot):
    offset = RESERVED + GEOMETRY_SIZE * (slot + 1)
    f.seek(offset)
    raw = f.read(256)
    magic, major, minor = struct.unpack_from('<IHH', raw, 0)
    if magic != HEADER_MAGIC:
        return None
    header_size = struct.unpack_from('<I', raw, 8)[0] or 128

    # Descriptor block sits at +80 on LP 10.2+ (v1.2 header) and at +24 before.
    def candidate(at):
        try:
            parts = struct.unpack_from('<III', raw, at)
            exts = struct.unpack_from('<III', raw, at + 12)
        except struct.error:
            return None
        if not (0 < parts[1] < 4096 and parts[2] == 52):
            return None
        if not (0 <= exts[1] < 65536 and exts[2] == 24):
            return None
        return parts, exts

    desc = candidate(80) or candidate(24)
    if desc is None:
        return None
    parts, extents = desc
    tables_at = offset + header_size
    tables_size = max(parts[0] + parts[1] * parts[2],
                      extents[0] + extents[1] * extents[2])
    f.seek(tables_at)
    tables = f.read(tables_size)
    return {'slot': slot, 'major': major, 'minor': minor, 'tables': tables,
            'parts': parts, 'extents': extents, 'tables_at': tables_at}


def entries(hdr, desc, fmt):
    off, num, size = desc
    out = []
    for i in range(num):
        base = hdr['tables_at'] + off + i * size
        out.append(fmt(hdr['tables'], off + i * size))
    return out


def partition_table(hdr):
    def part(buf, at):
        name = buf[at:at + 36].split(b'\0')[0].decode()
        attrs, first, count, group = struct.unpack_from('<IIII', buf, at + 36)
        return {'name': name, 'attributes': attrs, 'first': first, 'count': count,
                'group': group}

    def extent(buf, at):
        sectors, target_type, target_data, source = struct.unpack_from('<QIQI', buf, at)
        return {'sectors': sectors, 'type': target_type, 'at': target_data,
                'source': source}

    parts = entries(hdr, hdr['parts'], part)
    exts = entries(hdr, hdr['extents'], extent)
    for p in parts:
        p['extents'] = exts[p['first']:p['first'] + p['count']]
        p['bytes'] = sum(e['sectors'] for e in p['extents']) * 512
    return parts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('image')
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--dump', metavar='NAME')
    ap.add_argument('-o', '--output')
    ap.add_argument('--scan', metavar='TAG')
    args = ap.parse_args()

    path = Path(args.image)
    f = ImageFile(path)
    try:
        geom = geometry(f)
        hdr = None
        for slot in range(geom['slots']):
            hdr = header(f, geom, slot)
            if hdr:
                break
        if not hdr:
            sys.exit('lp-extract: no LP metadata header in any slot')
        parts = partition_table(hdr)
        if args.list or not (args.dump or args.scan):
            print(f'slot={hdr["slot"]} lp={hdr["major"]}.{hdr["minor"]} '
                  f'partitions={len(parts)}')
            for p in parts:
                print(f'{p["name"]:20s} {p["bytes"] / (1 << 20):9.1f} MiB '
                      f'extents={len(p["extents"])}')
            return
        if args.scan:
            tag = args.scan.encode()
            for p in parts:
                for e in p['extents']:
                    if e['type'] != 0:
                        continue
                    base = e['at'] * 512
                    total = e['sectors'] * 512
                    done = 0
                    for data in read_chunks(f, base, total):
                        pos = 0
                        while True:
                            pos = data.find(tag, pos)
                            if pos < 0:
                                break
                            print(f'{p["name"]} +{done + pos:#x} '
                                  f'(sector {(base + done + pos) // 512}) '
                                  f'{data[max(0, pos - 16):pos + 48]!r}')
                            pos += 1
                        done += len(data)
            return
        found = next((p for p in parts if p['name'] == args.dump), None)
        if not found:
            sys.exit(f'lp-extract: no partition named {args.dump}')
        out = Path(args.output or f'{args.dump}.img').open('wb')
        for e in found['extents']:
            if e['type'] != 0:
                out.write(b'\0' * (e['sectors'] * 512))
                continue
            for data in read_chunks(f, e['at'] * 512, e['sectors'] * 512):
                out.write(data)
        out.close()
        print(f'{args.dump}: {found["bytes"]} bytes -> {out.name}')
    finally:
        f.close()


if __name__ == '__main__':
    main()
