#!/usr/bin/env python3
"""Read the yudi persistent kernel log through the recovery image's adb shell.

This is the "recovery reader" of the upstream log-capture procedure
(docs/porting/log-capture.md, step 4): boot a rooted recovery with adb, confirm
the adb identity and the block device, copy the reserved region, decode it on
the host and keep one evidence directory per boot.

The kernel writes one 4 KiB header (YUDILOG1) followed by XNU's kernel message
ring into the ShengUfs log window: the last 32 MiB of the selected root
partition (boot argument log=1, scripts/YudiBootLog.cpp). The window starts at
partition_bytes - 32 MiB, so the reader asks the device for the partition size
and falls back to board.toml's [<partition>] geometry. The header records the
window LBA and length, so a geometry mismatch is reported instead of decoding
the wrong blocks. The dual-system board defaults to unixnu; pass
--partition userdata for the pre-split layout.

Usage:
  python3 scripts/read-yudi-log.py [--serial SERIAL] [--partition NAME] [--output DIR] [--wait-adb SECONDS]
"""
import argparse
import datetime
import json
import os
import re
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

BLOCK_BYTES = 4096
LOG_BYTES = 32 * 1024 * 1024
HEADER = struct.Struct('<8s9I4Q24s192s3804s')
# Header version 2 appends flags, window length, boot seconds and the boot
# session UUID inside the v1 reserved area.
EXTENSION = struct.Struct('<IIQ40s')
EXTENSION_AT = 292
MAGIC = b'YUDILOG1'
FLAG_DATA_COMPLETE = 1
FLAG_PANIC = 2
# The one-shot pre-init record lives at this fixed block of the window; the
# periodic mirror only uses blocks 0..33.
FLAG_SNAPSHOT = 4
FLAG_STREAM = 8
STREAM_HEADER_BLOCK = 8191
STREAM_CAPACITY = 8190 * BLOCK_BYTES
STREAM_HEADER = struct.Struct('<8s3I8I2Q40s24s')
SNAPSHOT_BLOCK = 4096
BOARD = Path(__file__).resolve().parent.parent / 'board.toml'
RECOVERY_REPORT = Path(__file__).resolve().parent.parent / 'build/recovery/build-report.json'
# The recovery adbd runs as root and native Linux reaches /dev/bus/usb through
# the udev rules, so plain "adb" is enough; ADB is still splittable for wrappers.
ADB = os.environ.get('ADB', 'adb').split()


def adb(serial, *args, capture=False, check=True):
    command = list(ADB)
    if serial:
        command += ['-s', serial]
    command += list(args)
    return subprocess.run(command, check=check, capture_output=capture, text=capture)


def wait_sleep(deadline):
    remaining = deadline - time.monotonic()
    seconds = min(2.0, max(0.1, remaining))
    time.sleep(seconds)


def resolve_serial(explicit, timeout=0.0):
    if explicit:
        return explicit
    deadline = time.monotonic() + max(0.0, timeout)
    while True:
        listing = adb(None, 'devices', capture=True).stdout.splitlines()[1:]
        serials = [line.split()[0] for line in listing
                   if len(line.split()) > 1 and line.split()[1] in ('device', 'recovery', 'sideload')]
        if len(serials) == 1:
            return serials[0]
        if len(serials) > 1:
            sys.exit('several adb devices; pass --serial: ' + ', '.join(serials))
        if time.monotonic() >= deadline:
            sys.exit('no adb device; boot the recovery image first (scripts/dev/read-log.sh)')
        print('waiting for recovery adb device (%d s left)...' %
              int(deadline - time.monotonic() + 0.999), file=sys.stderr, flush=True)
        wait_sleep(deadline)


def reader_environment(serial, partition, timeout=0.0):
    """The identity and block-device checks the log-capture procedure lists.

    A freshly booted recovery image takes tens of seconds to bring adbd up, so
    wait up to timeout seconds for the root shell instead of failing at the
    first probe.
    """
    deadline = time.monotonic() + max(0.0, timeout)
    while True:
        result = adb(serial, 'shell', 'id', capture=True, check=False)
        identity = result.stdout.strip()
        if result.returncode or 'uid=0' not in identity:
            issue = ('recovery adbd is not a root shell (%s %s); boot build/recovery/recovery-boot.img'
                     % (identity or '(no output)', result.stderr.strip()))
        else:
            listing = adb(serial, 'shell', 'ls', '-l', '/dev/block/by-name', capture=True, check=False)
            if listing.returncode or partition not in listing.stdout.split():
                issue = ('/dev/block/by-name/%s is missing in the reader:\n%s%s' %
                         (partition, listing.stdout, listing.stderr))
            else:
                return identity
        if time.monotonic() >= deadline:
            sys.exit(issue)
        print('waiting for recovery adbd root shell on %s (%d s left)...' %
              (serial or 'default', int(deadline - time.monotonic() + 0.999)),
              file=sys.stderr, flush=True)
        wait_sleep(deadline)


def board_partition_geometry(partition):
    """(first_lba, last_lba, lba_bytes) from the named board GPT section."""
    first = last = lba = None
    section = ''
    for line in BOARD.read_text(encoding='utf-8').splitlines():
        line = line.split('#', 1)[0].strip()
        if line.startswith('['):
            section = line.strip('[]').strip()
            continue
        if section != partition or '=' not in line:
            continue
        key, value = (part.strip() for part in line.split('=', 1))
        if key == 'first_lba':
            first = int(value, 0)
        elif key == 'last_lba':
            last = int(value, 0)
        elif key == 'lba_bytes':
            lba = int(value, 0)
    if first is None or last is None or lba is None:
        return None
    return first, last, lba


def board_partition_bytes(partition):
    geometry = board_partition_geometry(partition)
    if not geometry:
        return None
    first, last, lba = geometry
    return (last - first + 1) * lba


def partition_bytes(serial, partition, override):
    if override:
        return override
    result = adb(serial, 'shell',
                 'blockdev --getsize64 /dev/block/by-name/' + partition, capture=True, check=False)
    try:
        value = int(result.stdout.strip())
        if value > 0:
            return value
    except ValueError:
        pass
    value = board_partition_bytes(partition)
    if value:
        return value
    sys.exit('cannot determine the %s partition size; pass --userdata-bytes' % partition)


def pull_region(serial, partition, skip_blocks, blocks, destination):
    remote = '/tmp/yudi-log.bin'
    command = ('dd if=/dev/block/by-name/%s of=%s bs=%d skip=%d count=%d' %
               (partition, remote, BLOCK_BYTES, skip_blocks, blocks))
    result = adb(serial, 'shell', *command.split(), capture=True, check=False)
    if result.returncode:
        sys.exit('dd failed (%s):\n%s' % (command, (result.stdout + result.stderr).strip()))
    pull = adb(serial, 'pull', remote, str(destination), capture=True, check=False)
    adb(serial, 'shell', 'rm', '-f', remote, check=False)
    if pull.returncode:
        sys.exit('adb pull failed:\n%s' % (pull.stdout + pull.stderr).strip())
    return command


def try_read_stream(serial, partition, skip_blocks, output, expected_session=''):
    """Read the v3 contiguous append stream when this boot wrote one."""
    scratch = output / '.yudi-stream-header.bin'
    try:
        pull_region(serial, partition, skip_blocks + STREAM_HEADER_BLOCK, 1, scratch)
        raw = scratch.read_bytes()
        if len(raw) < STREAM_HEADER.size or raw[:8] != b'YUDILOGS':
            return None
        values = STREAM_HEADER.unpack(raw[:STREAM_HEADER.size])
        (magic, version, header_bytes, sequence, data_bytes, write_offset,
         msg_size, msg_bufx, ring_overruns, dropped, overflow, flags,
         boot_seconds, log_lba, session_raw, reason_raw) = values
        if version != 3 or data_bytes > STREAM_CAPACITY or write_offset != data_bytes:
            return None
        session = session_raw.split(b'\0')[0].decode('utf-8', 'replace')
        if expected_session and session != expected_session:
            return None
        reason = reason_raw.split(b'\0')[0].decode('utf-8', 'replace')
        blocks = (data_bytes + BLOCK_BYTES - 1) // BLOCK_BYTES
        raw_path = output / 'stream-region.bin'
        command = pull_region(serial, partition, skip_blocks + 1, blocks, raw_path)
        text_bytes = raw_path.read_bytes()[:data_bytes]
        text = text_bytes.replace(b'\0', b'').decode('utf-8', 'replace')
        text_path = output / 'kmsg-stream.txt'
        text_path.write_text(text, encoding='utf-8')
        return {
            'session': session, 'boot_seconds': boot_seconds, 'sequence': sequence,
            'data_bytes': data_bytes, 'msg_size': msg_size, 'msg_bufx': msg_bufx,
            'ring_overruns': ring_overruns, 'streamDropped': dropped,
            'streamOverflow': overflow, 'flags': flags, 'log_lba': log_lba,
            'reason': reason, 'text': text, 'raw_path': raw_path,
            'text_path': text_path, 'command': command,
        }
    except (OSError, struct.error):
        return None
    finally:
        scratch.unlink(missing_ok=True)


def read_snapshot(serial, partition, skip_blocks, window_blocks, output, session):
    """The pre-init record the kernel keeps above the periodic mirror.

    scripts/YudiBootLog.cpp writes the ring once from load_init_program(), at a
    fixed block the periodic checkpoints never touch, so the display and
    IOSurface start-up lines survive the 128 KiB ring wrapping. A record from an
    earlier boot keeps that boot's session UUID and is ignored.
    """
    if window_blocks <= SNAPSHOT_BLOCK + 1:
        return None
    scratch = output / '.yudi-log-snapshot-header.bin'
    pull_region(serial, partition, skip_blocks + SNAPSHOT_BLOCK, 1, scratch)
    head = scratch.read_bytes()[:HEADER.size]
    scratch.unlink()
    if len(head) < HEADER.size:
        return None
    (magic, version, _, data_bytes, bufx, bufr, msg_size, sequence,
     crc32, _, _, _, _, _, reason, _, _) = HEADER.unpack(head)
    flags = 0
    snapshot_session = b''
    snapshot_boot_seconds = 0
    if version >= 2:
        flags, _, snapshot_boot_seconds, snapshot_session = EXTENSION.unpack(
            head[EXTENSION_AT:EXTENSION_AT + EXTENSION.size])
    if magic != MAGIC or not flags & FLAG_SNAPSHOT:
        return None
    if session and snapshot_session and snapshot_session != session:
        return None
    blocks = 1 + (data_bytes + BLOCK_BYTES - 1) // BLOCK_BYTES
    raw_path = output / 'snapshot.bin'
    command = pull_region(serial, partition, skip_blocks + SNAPSHOT_BLOCK, blocks, raw_path)
    data = raw_path.read_bytes()[HEADER.size:HEADER.size + data_bytes]
    computed = zlib.crc32(data) & 0xffffffff
    # Same ordering as the live ring: oldest at bufx once it has wrapped.
    if msg_size and msg_size <= len(data) and bufx < msg_size:
        ordered = data[bufx:] + data[:bufx]
    else:
        ordered = data
    text = ordered.replace(b'\0', b'').decode('utf-8', 'replace')
    text_path = output / 'kmsg-early.txt'
    text_path.write_text(text, encoding='utf-8')
    keys = ('yudi-display:', 'IOSurface', 'yudi-log:', 'NativeUfs', 'UFS[', 'AMFI')
    matches = [line for line in text.splitlines() if any(key in line for key in keys)]
    return {
        'sequence': sequence,
        'reason': reason.split(b'\0')[0].decode('utf-8', 'replace'),
        'data_bytes': data_bytes, 'msg_size': msg_size, 'bufx': bufx, 'bufr': bufr,
        'flags': flags,
        'boot_seconds': snapshot_boot_seconds,
        'session': snapshot_session.split(b'\0')[0].decode('utf-8', 'replace'),
        'crc': {'header': crc32, 'computed': computed,
                'status': 'ok' if not crc32 or crc32 == computed else 'mismatch'},
        'blocks': blocks,
        'command': command,
        'record': str(raw_path),
        'text': str(text_path),
        'display_lines': [line for line in matches if 'yudi-display:' in line],
        'matches': matches,
    }


def recovery_image_record():
    if not RECOVERY_REPORT.is_file():
        return None
    report = json.loads(RECOVERY_REPORT.read_text())
    return {'path': str(RECOVERY_REPORT.parent / 'recovery-boot.img'),
            'sha256': report.get('image_sha256'), 'patches': report.get('patches')}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--serial', help='adb serial (default: the only device)')
    parser.add_argument('--partition', default='unixnu',
                        help='GPT partition carrying the log (default: unixnu; also: userdata)')
    parser.add_argument('--userdata-bytes', type=int,
                        help='partition size override (default: query the device, then board.toml)')
    parser.add_argument('--output', type=Path, default=Path('logs'),
                        help='directory for the evidence directories (default: logs)')
    parser.add_argument('--wait-adb', type=float, default=240.0, metavar='SECONDS',
                        help='wait up to SECONDS for the recovery adbd root shell (default: 240; 0 no wait)')
    args = parser.parse_args()
    if not re.fullmatch(r'[A-Za-z0-9_-]{1,36}', args.partition):
        sys.exit('invalid partition name')

    serial = resolve_serial(args.serial, args.wait_adb)
    identity = reader_environment(serial, args.partition, args.wait_adb)
    partition_bytes_value = partition_bytes(serial, args.partition, args.userdata_bytes)
    start = partition_bytes_value - LOG_BYTES
    if start <= 0 or start % BLOCK_BYTES:
        sys.exit('%s partition too small for the 32 MiB log window: %d bytes' %
                 (args.partition, partition_bytes_value))
    skip_blocks = start // BLOCK_BYTES

    args.output.mkdir(parents=True, exist_ok=True)
    scratch = args.output / '.yudi-log-header.bin'
    command = pull_region(serial, args.partition, skip_blocks, 1, scratch)
    head = scratch.read_bytes()[:HEADER.size]
    if len(head) < HEADER.size:
        sys.exit('short log header: %d bytes' % len(head))
    (magic, version, header_bytes, data_bytes, bufx, bufr, msg_size, sequence,
     crc32, block_size, log_lba, data_lba, userdata_first, caller, reason,
     panic, _) = HEADER.unpack(head)
    if magic != MAGIC:
        sys.exit('no yudi kernel log in the last 32 MiB of %s (magic %r); '
                 'boot a kernel with log=1 first' % (args.partition, magic))
    # The kernel records an absolute device LBA; the reader's skip is relative
    # to the selected partition, so subtract that board geometry's first LBA.
    geometry = board_partition_geometry(args.partition)
    first_lba = geometry[0] if geometry else None
    relative_lba = log_lba - first_lba if first_lba is not None else log_lba
    if relative_lba != skip_blocks:
        sys.exit('log window mismatch: header lba %#x (partition relative %#x), '
                 'reader computed %#x; check the partition size' %
                 (log_lba, relative_lba, skip_blocks))
    flags = window_blocks = boot_seconds = 0
    session = b''
    if version >= 2:
        flags, window_blocks, boot_seconds, session = EXTENSION.unpack(
            head[EXTENSION_AT:EXTENSION_AT + EXTENSION.size])
    session_text = session.split(b'\0')[0].decode('utf-8', 'replace')
    tag = session_text[:8] or (str(boot_seconds) if boot_seconds else
                               datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
    output = args.output / ('yudi-log-' + tag)
    output.mkdir(parents=True, exist_ok=True)
    scratch.replace(output / 'header.bin')
    print('recovery id %s, boot %s' % (identity, session_text or boot_seconds or 'unknown'))
    print('partition %s, %u bytes, log window +%#x (%u blocks of %u)' %
          (args.partition, partition_bytes_value, start,
           window_blocks or LOG_BYTES // BLOCK_BYTES, block_size))
    print('magic %s version %u sequence %u reason %s' %
          (magic.decode('ascii'), version, sequence,
           reason.split(b'\0')[0].decode('utf-8', 'replace')))
    print('data %u bytes, msgbuf %u bytes (bufx %u bufr %u)' %
          (data_bytes, msg_size, bufx, bufr))
    print('write status %s%s' %
          ('complete' if flags & FLAG_DATA_COMPLETE else 'incomplete (mirrored ring)',
           ', panic record' if flags & FLAG_PANIC else ''))
    if panic.split(b'\0')[0]:
        print('panic: %s' % panic.split(b'\0')[0].decode('utf-8', 'replace'))

    blocks = 1 + (data_bytes + BLOCK_BYTES - 1) // BLOCK_BYTES
    raw_path = output / 'region.bin'
    data_command = pull_region(serial, args.partition, skip_blocks, blocks, raw_path)
    raw = raw_path.read_bytes()
    data = raw[HEADER.size:HEADER.size + data_bytes]
    computed = zlib.crc32(data) & 0xffffffff
    crc_ok = not crc32 or crc32 == computed
    if not crc_ok:
        print('warning: log CRC mismatch (header %#x, data %#x)' % (crc32, computed),
              file=sys.stderr)

    # The kernel ring is oldest-at-bufx when it has wrapped, and starts at zero
    # before the first wrap. Printing from bufx puts the newest lines last.
    if msg_size and msg_size <= len(data) and bufx < msg_size:
        ordered = data[bufx:] + data[:bufx]
    else:
        ordered = data
    text = ordered.replace(b'\0', b'').decode('utf-8', 'replace')
    text_path = output / 'kmsg.txt'
    text_path.write_text(text, encoding='utf-8')

    stream = try_read_stream(serial, args.partition, skip_blocks, output, session_text)
    if stream:
        (output / 'ring.txt').write_text(text, encoding='utf-8')
        text = stream['text']
        text_path = stream['text_path']
        raw_path = stream['raw_path']
        data_bytes = stream['data_bytes']
        msg_size = stream['msg_size']
        bufx = stream['msg_bufx']
        print('stream %u bytes, ring_overruns=%u dropped=%u overflow=%u reason=%s' %
              (data_bytes, stream['ring_overruns'], stream['streamDropped'],
               stream['streamOverflow'], stream['reason']))
        if stream['ring_overruns'] or stream['streamDropped'] or stream['streamOverflow']:
            print('warning: append stream is truncated; see ring_overruns/streamDropped/streamOverflow',
                  file=sys.stderr)
        else:
            print('stream status: no detected loss or persistent overflow')

    snapshot = read_snapshot(serial, args.partition, skip_blocks,
                             window_blocks or LOG_BYTES // BLOCK_BYTES, output, session)
    if snapshot:
        print('snapshot %u bytes at block %u, %u yudi-display lines, %s' %
              (snapshot['data_bytes'], SNAPSHOT_BLOCK, len(snapshot['display_lines']),
               snapshot['text']))

    keys = ('yudi-log:', 'yudi-exit:', 'yudi-volume', 'yudi-systemos', 'yudi-sysos',
            'yudi-root', 'load_init_program', 'launchd', 'watchdog', 'panic',
            'AMFI', 'trustcache', 'apfs_vfsop_mountroot', 'Root Volume',
            'exited', 'UFS', 'NativeUfs', 'DriverKit', 'yudi-display:', 'IOSurface',
            'yudi-spi:', 'yudi-smmu:', 'yudi-gmu:', 'yudi-cmddb:', 'yudi-gpupwr:', 'yudi-gpuclk:')
    milestones = [line for line in text.splitlines() if any(key in line for key in keys)]
    report_path = output / 'report.md'
    report = [
        '# yudi 持久内核日志',
        '',
        '- 采集时间：%s' % datetime.datetime.now().strftime('%Y-%m-%d %H:%M:%S'),
        '- adb：%s（%s）' % (serial, identity),
        '- boot session：%s，boot seconds：%u' % (session_text or '(none)', boot_seconds),
        '- %s：%u bytes，日志窗口偏移 +%#x（%u 块）' %
        (args.partition, partition_bytes_value, start,
         window_blocks or LOG_BYTES // BLOCK_BYTES),
        '- 记录：magic %s，version %u，sequence %u，reason %s' %
        (magic.decode('ascii'), version, sequence,
         reason.split(b'\0')[0].decode('utf-8', 'replace')),
        '- 数据：%u bytes（msgbuf %u bytes，bufx %u，bufr %u）' %
        (data_bytes, msg_size, bufx, bufr),
        '- 写入状态：%s%s' %
        ('完整（CRC 覆盖整环）' if flags & FLAG_DATA_COMPLETE else '镜像更新（无整环 CRC）',
         '，panic 记录' if flags & FLAG_PANIC else ''),
    ]
    if stream:
        report += [
        '- 连续流：%u bytes；ring_overruns=%u，streamDropped=%u，streamOverflow=%u' %
        (data_bytes, stream['ring_overruns'], stream['streamDropped'],
         stream['streamOverflow']),
        '- 完整性：%s' % ('truncated（存在丢失或持久区溢出）' if
            stream['ring_overruns'] or stream['streamDropped'] or stream['streamOverflow']
            else '未检测到丢失或溢出'),
    ]
    report += [
        '- UFS：block size %u，log LBA 0x%x，data LBA 0x%x' %
        (block_size, log_lba, data_lba),
        '- 调用者：0x%x；panic：%s' %
        (caller, panic.split(b'\0')[0].decode('utf-8', 'replace') or '(none)'),
        '- CRC：header 0x%08x / computed 0x%08x（%s）' %
        (crc32, computed, 'OK' if crc_ok else 'MISMATCH'),
        '',
        '## 关键节点',
        '',
    ]
    report += ['- `%s`' % line for line in milestones] if milestones else ['- (无匹配行)']
    report += ['', '## 早期启动快照（pre-init，launchd 之前）', '']
    if snapshot:
        report += [
            '- 记录：reason %s，data %u bytes（msgbuf %u，bufx %u，bufr %u），sequence %u' %
            (snapshot['reason'], snapshot['data_bytes'], snapshot['msg_size'],
             snapshot['bufx'], snapshot['bufr'], snapshot['sequence']),
            '- CRC：header 0x%08x / computed 0x%08x（%s）' %
            (snapshot['crc']['header'], snapshot['crc']['computed'],
             'OK' if snapshot['crc']['status'] == 'ok' else 'MISMATCH'),
            '- yudi-display 行：%u 条；全文 %s' %
            (len(snapshot['display_lines']), snapshot['text']),
        ]
        if snapshot['display_lines']:
            report += ['  - `%s`' % line for line in snapshot['display_lines']]
        else:
            report += ['  - (快照存在但没有 `yudi-display:` 行：钩子未执行或家族未加载)']
    else:
        report += ['- (窗口内没有本 boot 的 pre-init 快照：内核早于这次改动，或首刷写盘失败)']
    report += ['', '## 完整 kmsg', '', '````text', text.rstrip('\n'), '````', '']
    report_path.write_text('\n'.join(report), encoding='utf-8')

    cycle_path = output / 'cycle.json'
    outputs = {'region': str(raw_path), 'text': str(text_path), 'report': str(report_path)}
    if snapshot:
        outputs['snapshot'] = snapshot['record']
        outputs['text_early'] = snapshot['text']
    cycle_path.write_text(json.dumps({
        'collected': datetime.datetime.now().isoformat(timespec='seconds'),
        'serial': serial,
        'adb_identity': identity,
        'recovery_image': recovery_image_record(),
        'partition': args.partition,
        'partition_bytes': partition_bytes_value,
        'window_offset': start,
        'window_blocks': window_blocks or LOG_BYTES // BLOCK_BYTES,
        'commands': {'header': command, 'data': data_command},
        'header': {
            'magic': magic.decode('ascii'), 'version': version, 'sequence': sequence,
            'reason': reason.split(b'\0')[0].decode('utf-8', 'replace'),
            'data_bytes': data_bytes, 'msg_size': msg_size, 'bufx': bufx, 'bufr': bufr,
            'log_lba': log_lba, 'data_lba': data_lba, 'caller': caller,
            'panic': panic.split(b'\0')[0].decode('utf-8', 'replace'),
            'flags': flags, 'boot_seconds': boot_seconds,
            'boot_session': session_text,
        },
        'crc': {'header': crc32, 'computed': computed, 'status': 'ok' if crc_ok else 'mismatch'},
        'write_status': 'complete' if flags & FLAG_DATA_COMPLETE else 'incomplete',
        'snapshot': snapshot,
        'outputs': outputs,
    }, indent=2) + '\n')

    print('raw     %s' % raw_path)
    print('decoded %s' % text_path)
    if snapshot:
        print('early   %s' % snapshot['text'])
    print('report  %s' % report_path)
    print('cycle   %s' % cycle_path)
    print('--- tail ---')
    lines = [line for line in text.splitlines() if line.strip()]
    print('\n'.join(lines[-40:]))


if __name__ == '__main__':
    main()
