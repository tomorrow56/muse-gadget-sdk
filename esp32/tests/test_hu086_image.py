import hashlib
import importlib.util
from pathlib import Path
import struct
import unittest


TOOL = Path(__file__).resolve().parents[1] / 'tools/muse/hu086_image.py'
spec = importlib.util.spec_from_file_location('hu086_image', TOOL)
image = importlib.util.module_from_spec(spec)
spec.loader.exec_module(image)


def firmware(entries):
    data = bytearray(b'\xff' * 0x1000000)
    table = b''.join(struct.pack('<HBBII16sI', 0x50aa, *entry) for entry in entries)
    table += b'\xeb\xeb' + b'\xff' * 14 + hashlib.md5(table).digest()
    data[0x8000:0x8000 + len(table)] = table
    return data


ENTRIES = [
    (1, 2, 0x9000, 0x5000, b'nvs', 0),
    (0, 0, 0x10000, 0x400000, b'factory', 0),
    (0, 0x10, 0xb10000, 0x400000, b'app0', 0),
]


class Hu086Image(unittest.TestCase):
    def test_partition_layout(self):
        parts = image.partitions(firmware(ENTRIES))
        self.assertEqual(parts[2]['label'], 'app0')
        self.assertEqual(parts[2]['offset'], 0xb10000)
        self.assertEqual(parts[2]['size'], 0x400000)

    def test_reject_corrupt_table(self):
        data = firmware(ENTRIES)
        data[0x8008] ^= 1
        with self.assertRaises(ValueError):
            image.partitions(data)

    def test_reject_out_of_bounds_and_overlap(self):
        for entry in (
            (0, 0x10, 0xf10000, 0x400000, b'app0', 0),
            (0, 0x10, 0x10000, 0x400000, b'app0', 0),
        ):
            with self.subTest(entry=entry), self.assertRaises(ValueError):
                image.partitions(firmware(ENTRIES[:2] + [entry]))

    def test_read_only_app_metadata(self):
        data = firmware(ENTRIES)
        offset = 0xb10000
        data[offset] = 0xe9
        struct.pack_into('<I', data, offset + 32, 0xabcd5432)
        data[offset + 48:offset + 48 + 4] = b'v1.0'
        data[offset + 80:offset + 80 + 7] = b'xiaozhi'
        data[offset + 52:offset + 80] = b'\0' * 28
        data[offset + 87:offset + 112] = b'\0' * 25
        info = image.app_metadata(data, image.partitions(data)[2])
        self.assertEqual(info, {'project': 'xiaozhi', 'version': 'v1.0'})

    def test_absent_metadata(self):
        data = firmware(ENTRIES)
        self.assertIsNone(image.app_metadata(data, image.partitions(data)[2]))

    def stock(self):
        entries = [(kind, subtype, offset, size, label.encode(), 0)
                   for label, kind, subtype, offset, size in image.STOCK_LAYOUT]
        data = firmware(entries)
        data[0xb10000:0xb10000 + 112] = self.application(b'xiaozhi')
        return data

    def application(self, name=b'muse-gadget'):
        app = bytearray(112)
        app[0] = 0xe9
        struct.pack_into('<H', app, 12, 9)
        struct.pack_into('<I', app, 32, 0xabcd5432)
        app[80:80 + len(name)] = name
        return app

    def test_replacement_preserves_every_other_byte(self):
        data = self.stock()
        app = self.application()
        merged = image.replace_application(data, app)
        self.assertEqual(len(merged), len(data))
        self.assertEqual(merged[:0x8000], data[:0x8000])
        self.assertEqual(merged[0x8c00:0xb10000], data[0x8c00:0xb10000])
        self.assertEqual(image.partitions(merged)[5]['label'], 'muse_nvs')
        self.assertEqual(merged[0xf10000:], data[0xf10000:])
        self.assertEqual(merged[0xb10000:0xb10000 + len(app)], app)
        self.assertEqual(merged[0xb10000 + len(app):0xf10000], b'\xff' * (0x400000 - len(app)))

    def test_replacement_rejects_wrong_board_size_and_project(self):
        data = self.stock()
        wrong_chip = self.application()
        struct.pack_into('<H', wrong_chip, 12, 0)
        for app in (b'', self.application(b'wrong'), wrong_chip, b'\0' * (0x400000 + 1)):
            with self.subTest(size=len(app)), self.assertRaises(ValueError):
                image.replace_application(data, app)
        with self.assertRaises(ValueError):
            image.replace_application(firmware(ENTRIES), self.application())

    def test_build_partition_table_matches_stock(self):
        csv = (TOOL.parents[2] / 'partitions_hu086.csv').read_text()
        parsed = []
        types = {'app': 0, 'data': 1}
        subtypes = {'nvs': 2, 'ota': 0, 'factory': 0, 'fat': 0x81,
                    'ota_0': 0x10, 'spiffs': 0x82, 'coredump': 3}
        for row in csv.splitlines():
            label, kind, subtype, offset, size, flags = row.split(',')
            self.assertEqual(flags, '')
            parsed.append((label, types[kind], subtypes[subtype], int(offset, 0), int(size, 0)))
        expected = list(image.STOCK_LAYOUT)
        expected[4] = ('app0', 0, 0x10, 0xb10000, 0x3f0000)
        expected.insert(5, ('muse_nvs', 1, 2, 0xf00000, 0x10000))
        self.assertEqual(parsed, expected)


if __name__ == '__main__':
    unittest.main()
