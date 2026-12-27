import argparse
import hashlib
import json
from pathlib import Path
import struct


FLASH_SIZE = 0x1000000
TABLE_OFFSET = 0x8000
TABLE_SIZE = 0xc00
APP_LIMIT = 0x3ef000
STOCK_LAYOUT = [
    ('nvs', 1, 2, 0x9000, 0x5000),
    ('otadata', 1, 0, 0xe000, 0x2000),
    ('factory', 0, 0, 0x10000, 0x400000),
    ('ffat', 1, 0x81, 0x410000, 0x700000),
    ('app0', 0, 0x10, 0xb10000, 0x400000),
    ('model', 1, 0x82, 0xf10000, 0xe0000),
    ('coredump', 1, 3, 0xff0000, 0x10000),
]


def partitions(data):
    if len(data) != FLASH_SIZE:
        raise ValueError('Expected a complete 16 MiB HU-086 Flash backup')
    table = data[TABLE_OFFSET:TABLE_OFFSET + TABLE_SIZE]
    result = []
    checked = False
    for pos in range(0, len(table), 32):
        row = table[pos:pos + 32]
        if row == b'\xff' * 32:
            break
        if row[:2] == b'\xeb\xeb':
            if row[16:] != hashlib.md5(table[:pos]).digest():
                raise ValueError('Partition table checksum mismatch')
            checked = True
            break
        magic, kind, subtype, offset, size, raw_label, flags = struct.unpack('<HBBII16sI', row)
        if magic != 0x50aa:
            raise ValueError('Invalid partition table entry')
        label = raw_label.split(b'\0', 1)[0].decode('ascii')
        if not label or size == 0 or offset < TABLE_OFFSET + 0x1000 or offset + size > len(data):
            raise ValueError('Partition outside Flash or reserved table region')
        if offset % 0x1000 or size % 0x1000 or (kind == 0 and offset % 0x10000):
            raise ValueError('Unaligned partition')
        if any(p['label'] == label or (offset < p['offset'] + p['size'] and p['offset'] < offset + size)
               for p in result):
            raise ValueError('Duplicate or overlapping partitions')
        result.append(dict(label=label, type=kind, subtype=subtype, offset=offset, size=size, flags=flags))
    if not checked or not result:
        raise ValueError('Missing partition table checksum or entries')
    return result


def app_metadata(data, part):
    offset = part['offset']
    if part['type'] != 0 or offset + 112 > len(data) or data[offset] != 0xe9:
        return None
    if struct.unpack_from('<I', data, offset + 32)[0] != 0xabcd5432:
        return None
    def text(start):
        return bytes(data[offset + start:offset + start + 32]).split(b'\0', 1)[0].decode('utf-8', errors='replace')
    return dict(project=text(80), version=text(48))


def replace_application(data, application):
    parts = partitions(data)
    actual = [tuple(p[k] for k in ('label', 'type', 'subtype', 'offset', 'size')) for p in parts]
    if actual != STOCK_LAYOUT or any(p['flags'] for p in parts):
        raise ValueError('Backup differs from the verified HU-086 stock partition layout')
    target = next(p for p in parts if p['label'] == 'app0')
    current = app_metadata(data, target)
    if not current or current['project'] not in ('xiaozhi', 'muse-gadget'):
        raise ValueError('app0 is not an identified XiaoZhi or Muse application')
    if len(application) < 112 or len(application) > APP_LIMIT:
        raise ValueError('Muse application is empty, truncated, or overlaps app0 tail reserved for isolated NVS and signature guard')
    info = app_metadata(application, dict(type=0, offset=0))
    if not info or info['project'] != 'muse-gadget' or struct.unpack_from('<H', application, 12)[0] != 9:
        raise ValueError('Replacement must be a Muse Gadget ESP32-S3 application')
    start, size = target['offset'], target['size']
    merged = bytearray(bytes(data[:start]) + bytes(application) + b'\xff' * (size - len(application)) + bytes(data[start + size:]))
    revised = list(STOCK_LAYOUT)
    revised[4] = ('app0', 0, 0x10, 0xb10000, 0x3f0000)
    revised.insert(5, ('muse_nvs', 1, 2, 0xf00000, 0x10000))
    table = b''.join(struct.pack('<HBBII16sI', 0x50aa, kind, subtype, offset, length, label.encode(), 0)
                     for label, kind, subtype, offset, length in revised)
    table += b'\xeb\xeb' + b'\xff' * 14 + hashlib.md5(table).digest()
    merged[TABLE_OFFSET:TABLE_OFFSET + TABLE_SIZE] = table.ljust(TABLE_SIZE, b'\xff')
    return bytes(merged)


def main():
    parser = argparse.ArgumentParser(description='Inspect HU-086 identities or assemble the approved table and former-app0 replacement; never prints NVS data or flashes hardware')
    parser.add_argument('backup', type=Path)
    parser.add_argument('--application', type=Path)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--slot-output', type=Path, help='Initial-install app0 image (4 MiB); initializes Muse NVS, so do not use for an update that must keep Muse settings')
    args = parser.parse_args()
    if bool(args.application) != bool(args.output) or (args.slot_output and not args.application):
        parser.error('--application and --output must be used together; --slot-output additionally exports the initial app0 image')
    try:
        data = args.backup.read_bytes()
        parts = partitions(data)
        if args.application:
            import os
            merged = replace_application(data, args.application.read_bytes())
            outputs = [(args.output, merged)]
            if args.slot_output:
                outputs.append((args.slot_output, merged[0xb10000:0xf10000]))
            for path, payload in outputs:
                with os.fdopen(os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), 'wb') as out:
                    out.write(payload)
            print('Candidate SHA256:', hashlib.sha256(merged).hexdigest())
            print('Only the partition table [0x8000, 0x8C00) and former app0 [0xB10000, 0xF10000) differ; all other bytes are preserved.')
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    print('Backup SHA256:', hashlib.sha256(data).hexdigest())
    for part in parts:
        print(json.dumps(dict(part, application=app_metadata(data, part)), ensure_ascii=True))


if __name__ == '__main__':
    main()
