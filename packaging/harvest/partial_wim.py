"""Take a few files out of the Windows image in an ISO without reading the rest of it, from a file or a web server.

An ISO holds sources/install.wim as one uncompressed file, and a WIM that is not "solid" compresses each file on its own
and says in a table where it is. So the table, the directory tree and the wanted files are all that has to be read:
write_partial() puts them in a small WIM that 7-Zip opens like the whole one. Anything laid out otherwise (install.esd
is solid) raises Unsupported, and the whole ISO is needed.
"""

import concurrent.futures
import hashlib
import http.client
import os
import re
import struct
import subprocess
import threading
import time
import urllib.error
import urllib.request

SECTOR = 2048
JOBS = 6                # downloads at a time
GAP = 256 << 10         # reading over a gap this small beats another request
PIECE = 8 << 20
SIZE = (1 << 56) - 1    # a resource's size; its flags are in the byte above
METADATA, COMPRESSED, SOLID = 2 << 56, 4 << 56, 16 << 56


class Unsupported(Exception):
    """The image is not laid out in a way this can read in parts."""


class File:
    def __init__(self, path):
        self.fd = os.open(path, os.O_RDONLY)
        self.size = os.fstat(self.fd).st_size

    def read(self, offset, size):
        data = os.pread(self.fd, size, offset)
        if len(data) != size:
            raise Unsupported("the image ends early")
        return data


class Url:
    def __init__(self, url, agent):
        self.agent = agent
        self.url = url
        with self.open(0, 1) as resp:
            total = re.fullmatch(r"bytes 0-0/(\d+)", resp.headers.get("Content-Range", ""))
            if resp.status != 206 or not total:
                raise Unsupported("the server does not send parts of a file")
            self.url, self.size = resp.geturl(), int(total[1])

    def open(self, offset, size):
        headers = {"User-Agent": self.agent, "Range": f"bytes={offset}-{offset + size - 1}"}
        return urllib.request.urlopen(urllib.request.Request(self.url, headers=headers), timeout=60)

    def read(self, offset, size):
        for wait in (1, 3, 9, None):
            try:
                with self.open(offset, size) as resp:
                    data = resp.read()
                if resp.status == 206 and len(data) == size:
                    return data
                error = "incomplete answer"
            except (OSError, http.client.HTTPException) as e:
                error = e
            if wait is None:
                raise SystemExit(f"download failed: {error}")
            time.sleep(wait)


class Extents:
    """A file inside the ISO: [(offset in the ISO, size)]."""
    def __init__(self, source, extents):
        self.source, self.extents = source, extents
        self.size = sum(size for _, size in extents)

    def read(self, offset, size):
        out = []
        for start, length in self.extents:
            if size and offset < length:
                n = min(size, length - offset)
                out.append(self.source.read(start + offset, n))
                offset, size = 0, size - n
            else:
                offset -= min(offset, length)
        if size:
            raise Unsupported("the image ends early")
        return b"".join(out)


def open_in_udf(iso, path):
    """A file of the ISO's UDF file system (ECMA-167), the one Windows images use."""
    def tag(data):
        return struct.unpack_from("<H", data)[0]

    anchor = iso.read(256 * SECTOR, SECTOR)
    if tag(anchor) != 2:
        raise Unsupported("no UDF file system in this ISO")
    length, start = struct.unpack_from("<II", anchor, 16)
    volume = iso.read(start * SECTOR, min(length, 64 * SECTOR))
    partition = root = None
    for at in range(0, len(volume), SECTOR):
        kind = tag(volume[at:])
        if kind == 5:
            partition = struct.unpack_from("<I", volume, at + 188)[0]
        elif kind == 6:
            block, = struct.unpack_from("<I", volume, at + 212)
            maps, = struct.unpack_from("<I", volume, at + 268)
            if block != SECTOR or maps != 1 or volume[at + 440] != 1:
                raise Unsupported("a UDF layout this does not know")
            root = struct.unpack_from("<I", volume, at + 252)[0]
        elif kind == 8:
            break
    if partition is None or root is None:
        raise Unsupported("no UDF volume in this ISO")

    def block(n):
        return (partition + n) * SECTOR

    def entry(n):
        data = iso.read(block(n), SECTOR)
        if tag(data) not in (261, 266):
            raise Unsupported("a UDF file entry this does not know")
        at = 168 if tag(data) == 261 else 208
        form = struct.unpack_from("<H", data, 34)[0] & 7
        size, = struct.unpack_from("<Q", data, 56)
        attributes, length = struct.unpack_from("<II", data, at)
        at += 8 + attributes
        if form == 3:       # the content is in the entry itself
            return Extents(iso, [(block(n) + at, size)])
        if form > 1 or at + length > SECTOR:
            raise Unsupported("a UDF allocation this does not know")
        extents = []
        for k in range(at, at + length, 8 if form == 0 else 16):
            n_bytes, where = struct.unpack_from("<II", data, k)
            if n_bytes >> 30:
                raise Unsupported("a UDF allocation this does not know")
            if n_bytes:
                extents.append((block(where), n_bytes))
        if sum(length for _, length in extents) < size:
            raise Unsupported("a UDF allocation this does not know")
        return Extents(iso, extents)

    at = struct.unpack_from("<I", iso.read(block(root), SECTOR), 404)[0]
    for name in path.lower().split("/"):
        directory = entry(at)
        data, at, k = directory.read(0, directory.size), None, 0
        while k + 38 <= len(data) and tag(data[k:]) == 257:
            length, skip = data[k + 19], struct.unpack_from("<H", data, k + 36)[0]
            raw = data[k + 38 + skip:k + 38 + skip + length]
            if raw and raw[1:].decode("utf-16-be" if raw[0] == 16 else "latin-1").lower() == name:
                at = struct.unpack_from("<I", data, k + 24)[0]
            k += (38 + skip + length + 3) & ~3
        if at is None:
            raise Unsupported(f"no {path} in this ISO")
    return entry(at)


def files_of(tree):
    """{path: SHA-1 of its content} from a WIM image's directory tree."""
    files = {}
    todo = [((struct.unpack_from("<I", tree)[0] + 7) & ~7, "")]
    while todo:
        at, parent = todo.pop()
        while (length := struct.unpack_from("<Q", tree, at)[0]) > 8:
            attributes, _, below = struct.unpack_from("<IIQ", tree, at + 8)
            digest = tree[at + 64:at + 84]
            streams, _, size = struct.unpack_from("<HHH", tree, at + 96)
            path = parent + tree[at + 102:at + 102 + size].decode("utf-16-le")
            at += (length + 7) & ~7
            for _ in range(streams):
                n, = struct.unpack_from("<Q", tree, at)
                if not struct.unpack_from("<H", tree, at + 36)[0] and any(tree[at + 16:at + 36]):
                    digest = tree[at + 16:at + 36]
                at += (n + 7) & ~7
            if attributes & 0x10:
                if below:
                    todo.append((below, path + "/" if path else ""))
            elif not attributes & 0x400:
                files[path] = digest
    return files


def write_partial(source, choose, out, sz, known, say):
    """Write to out a WIM with only the files choose(paths) returns. known: {SHA-256 of an index: what it is}."""
    wim = open_in_udf(source, "sources/install.wim")
    header = bytearray(wim.read(0, 208))
    images, = struct.unpack_from("<I", header, 44)
    if header[:8] != b"MSWIM\0\0\0" or images != 1:
        raise Unsupported("not a WIM with one image")
    table_size, table_at = struct.unpack_from("<QQ", header, 48)
    xml_size, xml_at = struct.unpack_from("<QQ", header, 72)
    if (table_size | xml_size) & COMPRESSED:
        raise Unsupported("a WIM layout this does not know")
    table = wim.read(table_at, table_size & SIZE)
    xml = wim.read(xml_at, xml_size & SIZE)
    streams, tree_entry = {}, None
    for k in range(0, len(table) - 49, 50):
        flags, = struct.unpack_from("<Q", table, k)
        if flags & SOLID:
            raise Unsupported("a solid WIM")
        if flags & METADATA:
            tree_entry = table[k:k + 50]
        else:
            streams[table[k + 30:k + 50]] = table[k:k + 50]
    if not tree_entry:
        raise Unsupported("a WIM layout this does not know")
    flags, at, size = struct.unpack_from("<QQQ", tree_entry)
    packed_tree = wim.read(at, flags & SIZE)

    def write(f, entries, tail_images):
        """The table, and the header that points to it. Offsets in entries are already those in f."""
        at = f.tell()
        f.write(b"".join(entries))
        head = bytearray(header)
        n = 50 * len(entries)
        struct.pack_into("<QQQ", head, 48, n | METADATA, at, n)
        struct.pack_into("<QQQ", head, 72, *((len(xml) | METADATA, f.tell(), len(xml)) if tail_images else (0, 0, 0)))
        if tail_images:
            f.write(xml)
        struct.pack_into("<I", head, 44, tail_images)
        head[96:148] = bytes(52)    # no boot image, no integrity table
        f.seek(0)
        f.write(head)

    # 7-Zip unpacks the directory tree when it is an ordinary file of a WIM without images
    with open(out, "wb") as f:
        f.write(header + packed_tree)
        write(f, [struct.pack("<QQQ", flags & ~METADATA, 208, size) + tree_entry[24:]], 0)
    tree = subprocess.run([sz, "x", "-so", out], check=True, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL).stdout
    if hashlib.sha1(tree).digest() != tree_entry[30:]:
        raise SystemExit("the image's directory is corrupt; please try again")

    # every file is checked against the table (7-Zip compares the SHA-1), so checking the index covers them all
    digest = hashlib.sha256(table + tree).hexdigest()
    say(f"VERIFIED {known[digest]}" if digest in known else
        f"UNVERIFIED index sha256 {digest}: not an image this setup has been tested with")

    files = files_of(tree)
    chosen = sorted({streams[files[path]] for path in choose(list(files)) if any(files[path])},
                    key=lambda e: struct.unpack_from("<Q", e, 8))
    runs = []       # [start, end, entries], each read at once
    for entry in chosen:
        flags, at = struct.unpack_from("<QQ", entry)
        end = at + (flags & SIZE)
        if runs and at - runs[-1][1] <= GAP and end - runs[-1][0] <= PIECE:
            runs[-1][1] = max(end, runs[-1][1])
            runs[-1][2].append(entry)
        else:
            runs.append([at, end, [entry]])
    total = sum(end - start for start, end, _ in runs)
    lock, begun, done, entries = threading.Lock(), time.monotonic(), 0, []

    with open(out, "wb") as f, concurrent.futures.ThreadPoolExecutor(JOBS) as pool:
        def take(run):
            nonlocal done
            start, end, group = run
            for at in range(start, end, PIECE):
                data = wim.read(at, min(PIECE, end - at))
                os.pwrite(f.fileno(), data, 208 + place[start] + at - start)
                with lock:
                    done += len(data)
                    say(f"PROGRESS {done} {total}")
                    say(f"RATE {int(done / max(time.monotonic() - begun, 1e-3))}")

        place, at = {}, 0
        for start, end, group in runs:
            place[start] = at
            for entry in group:
                flags, where, size = struct.unpack_from("<QQQ", entry)
                entries.append(struct.pack("<QQQ", flags, 208 + at + where - start, size) + entry[24:])
            at += end - start
        try:
            for _ in pool.map(take, runs):
                pass
        except BaseException:
            pool.shutdown(cancel_futures=True)
            raise
        f.seek(208 + total)
        entries.append(struct.pack("<QQQ", flags_of(tree_entry), f.tell(), len(tree)) + tree_entry[24:])
        f.write(packed_tree)
        write(f, entries, 1)
    say(f"{total / 1e6:.0f} MB read out of {source.size / 1e6:.0f}")


def flags_of(entry):
    return struct.unpack_from("<Q", entry)[0]
