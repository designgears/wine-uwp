#!/usr/bin/env python3
"""The partial WIM reader's parsing, on made-up data; no network or Windows files."""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'packaging/harvest'))
import partial_wim  # noqa: E402


class Bytes:
    def __init__(self, data):
        self.data, self.size = data, len(data)

    def read(self, offset, size):
        return self.data[offset:offset + size]


def dentry(name, attributes=0, below=0, digest=bytes(20), streams=()):
    name = name.encode('utf-16-le')
    size = 102 + len(name)
    out = struct.pack('<QIIQ', size, attributes, 0, below).ljust(64, b'\0') + digest + bytes(12)
    out += struct.pack('<HHH', len(streams), 0, len(name)) + name
    out += bytes(-len(out) % 8)
    for stream, sha in streams:
        stream = stream.encode('utf-16-le')
        entry = struct.pack('<QQ', 38 + len(stream), 0) + sha + struct.pack('<H', len(stream)) + stream
        out += entry + bytes(-len(entry) % 8)
    return out


class PartialWim(unittest.TestCase):
    def test_extents_are_read_as_one_file(self):
        file = partial_wim.Extents(Bytes(b'..abc...defg'), [(2, 3), (8, 4)])
        self.assertEqual(file.read(0, 7), b'abcdefg')
        self.assertEqual(file.read(2, 3), b'cde')
        self.assertEqual(file.read(4, 2), b'ef')
        with self.assertRaises(partial_wim.Unsupported):
            file.read(5, 3)

    def test_directory_tree(self):
        a, b, c = (bytes([n]) * 20 for n in (1, 2, 3))
        security, end = struct.pack('<II', 8, 0), bytes(8)
        root_size = len(dentry('', 0x10)) + 8
        root = dentry('', 0x10, 8 + root_size) + end
        # a named stream is not the file's content; a link has none
        inside = dentry('x.dll', digest=a) + dentry('y.dll', streams=[('zone', c), ('', b)]) + \
            dentry('link', 0x400, digest=c) + end
        top_size = len(dentry('Windows', 0x10)) + 8
        top = dentry('Windows', 0x10, 8 + root_size + top_size) + end
        self.assertEqual(partial_wim.files_of(security + root + top + inside),
                         {'Windows/x.dll': a, 'Windows/y.dll': b})

    def test_not_an_iso(self):
        with self.assertRaises(partial_wim.Unsupported):
            partial_wim.open_in_udf(Bytes(bytes(600 * 1024)), 'sources/install.wim')


if __name__ == '__main__':
    unittest.main()
