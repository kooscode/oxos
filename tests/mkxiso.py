"""Build a small XDVDFS (XISO) test image: volume descriptor at sector 32, binary-tree directories."""
import os, struct

SECTOR = 2048
MAGIC = b"MICROSOFT*XBOX*MEDIA"


def pattern(n, seed):
    return bytes(((i * 7 + seed) ^ (i >> 9)) & 0xFF for i in range(n))


# name -> bytes (file) or dict (directory)
TREE = {
    "default.xbe": b"XBEH" + pattern(5000, 1),
    "AAA.txt": b"first entry\n",
    "zzz.dat": pattern(100, 3),
    "media": {"a.txt": b"hello dvd", "big.bin": pattern(300 * 1024 + 77, 5), "Sub": {"deep.txt": b"deep"}},
}


# The XBE image header's build timestamp (the trainer menu and Universal Trainers tell builds of a title apart by it).
XBE_TIMESTAMP = 0x114


def build(path, default_xbe=None, relaunch=False, redirect=False, other_build=False):
    tree = dict(TREE)
    if default_xbe is not None:
        tree["default.xbe"] = default_xbe
        second = default_xbe
        if other_build:  # media\\second.xbe as another build of the title: the same XBE with another timestamp
            second = bytearray(default_xbe)
            struct.pack_into("<I", second, XBE_TIMESTAMP, struct.unpack_from("<I", second, XBE_TIMESTAMP)[0] + 1)
            second = bytes(second)
        tree["media"] = dict(tree["media"], **{"second.xbe": second})
    if relaunch:  # the kernel test title relaunches itself as media\\second.xbe
        tree["relaunch.txt"] = b"quick reboot"
    if redirect:  # boot_test.py --redirect sends that relaunch here (spec/oxos_internal/33 §6)
        tree["redirected"] = dict(tree["media"])
    return write_image(path, tree)


def tree_from_dir(path):
    """name -> bytes or dict for every file under path (e.g. an XODK app's xbox/ folder)."""
    tree = {}
    for name in os.listdir(path):
        full = os.path.join(path, name)
        tree[name] = tree_from_dir(full) if os.path.isdir(full) else open(full, "rb").read()
    return tree


class High(bytes):
    """File data placed beyond 4 GB in the image (HIGH_SECTOR on), for the large-image read paths."""


HIGH_SECTOR = (4 << 30) // SECTOR + 64


class Sparse:
    """A large image held as pieces: len(), slices (zeros between the pieces) and bool, like bytes."""

    def __init__(self, size, pieces):
        self.size, self.pieces = size, sorted(pieces)  # [(offset, bytes)]

    def __len__(self):
        return self.size

    def __getitem__(self, k):
        start, stop, _ = k.indices(self.size)
        out = bytearray(max(0, stop - start))
        for off, data in self.pieces:
            lo, hi = max(start, off), min(stop, off + len(data))
            if lo < hi:
                out[lo - start:hi - start] = data[lo - off:hi - off]
        return bytes(out)


def listing_order(names):
    """The order in which write_image lays a folder's entries out in its table, which is the order a listing gives them in: the names sorted as the disc's
    file system compares them, made a balanced tree (the middle name is the root of each range), written root first, then its left side, then its right."""
    names = sorted(names, key=lambda n: n.upper().encode())
    order = []

    def pre(lo, hi):
        if lo < hi:
            mid = (lo + hi) // 2
            order.append(names[mid])
            pre(lo, mid)
            pre(mid + 1, hi)

    pre(0, len(names))
    return order


def write_image(path, tree):
    """An XISO of tree (name -> bytes, High or dict) at path. Returns the image: bytes, or a Sparse one when a High
    file puts it beyond 4 GB (the file on disk is then sparse)."""
    sectors = {}  # sector -> bytes
    next_sector = [33]
    high_sector = [HIGH_SECTOR]

    def alloc(nbytes, high=False):
        at = high_sector if high else next_sector
        s = at[0]
        at[0] += max(1, (nbytes + SECTOR - 1) // SECTOR)
        return s

    def write_dir(d):
        names = sorted(d, key=lambda n: n.upper().encode())
        # place children first so their sectors are known
        info = {}
        for n in names:
            v = d[n]
            if isinstance(v, dict):
                s, size = write_dir(v)
                info[n] = (s, size, 0x10)
            else:
                s = alloc(len(v), isinstance(v, High))
                sectors[s] = bytes(v)
                info[n] = (s, len(v), 0x00)
        # balanced tree: middle element is the root of each range; lay entries out in pre-order
        order = []

        def pre(lo, hi):
            if lo >= hi:
                return None
            mid = (lo + hi) // 2
            node = {"name": names[mid]}
            order.append(node)
            node["left"] = pre(lo, mid)
            node["right"] = pre(mid + 1, hi)
            return node

        pre(0, len(names))
        offs, pos = {}, 0
        for node in order:
            size = (14 + len(node["name"]) + 3) & ~3
            if pos // SECTOR != (pos + size - 1) // SECTOR:
                pos = (pos + SECTOR - 1) & ~(SECTOR - 1)
            offs[id(node)] = pos
            pos += size
        table = bytearray(b"\xff" * ((pos + SECTOR - 1) & ~(SECTOR - 1) or SECTOR))
        for node in order:
            o = offs[id(node)]
            s, size, attr = info[node["name"]]
            left = offs[id(node["left"])] // 4 if node["left"] else 0
            right = offs[id(node["right"])] // 4 if node["right"] else 0
            name = node["name"].encode()
            entry = struct.pack("<HHIIBB", left, right, s, size, attr, len(name)) + name
            entry += b"\xff" * (((len(entry) + 3) & ~3) - len(entry))
            table[o:o + len(entry)] = entry
        s = alloc(len(table))
        sectors[s] = bytes(table)
        return s, len(table)

    root_sector, root_size = write_dir(tree)
    total = next_sector[0] + 16
    if high_sector[0] > HIGH_SECTOR:
        total = high_sector[0] + 16
    low = min(total, next_sector[0] + 16)
    img = bytearray(low * SECTOR)
    vd = bytearray(SECTOR)
    vd[0:20] = MAGIC
    vd[20:28] = struct.pack("<II", root_sector, root_size)
    vd[28:36] = struct.pack("<Q", 0x01C0000000000000)
    vd[0x7EC:0x800] = MAGIC
    img[32 * SECTOR:33 * SECTOR] = vd
    high = {}
    for s, data in sectors.items():
        if s >= HIGH_SECTOR:
            high[s] = data
        else:
            img[s * SECTOR:s * SECTOR + len(data)] = data
    with open(path, "wb") as f:
        f.write(img)
        for s, data in high.items():
            f.seek(s * SECTOR)
            f.write(data)
        f.truncate(total * SECTOR)
    if not high:
        return img
    return Sparse(total * SECTOR, [(0, bytes(img))] + [(s * SECTOR, d) for s, d in high.items()])


def checksum(data):
    s = 0
    for b in data:
        s = (s * 31 + b) & 0xFFFFFFFF
    return s


if __name__ == "__main__":
    # mkxiso.py OUT.iso                                the test image above
    # mkxiso.py OUT.iso --add NAME=FILE --text NAME=TEXT ...   an image of just those files (e.g. make run_xbe)
    import sys
    if len(sys.argv) < 2 or sys.argv[1].startswith("-"):  # no OUT.iso (a "--help" would otherwise become the image's file name)
        sys.exit("usage: mkxiso.py OUT.iso [--add NAME=FILE] [--text NAME=TEXT] ...  (no options: the test image)")
    args = sys.argv[2:]
    if not args:
        build(sys.argv[1])
        sys.exit(0)
    tree = {}
    for flag, spec in zip(args[::2], args[1::2]):
        name, value = spec.split("=", 1)
        if flag == "--add":
            tree[name] = open(value, "rb").read()
        elif flag == "--text":
            tree[name] = value.encode() + b"\r\n"
        else:
            sys.exit(f"unknown option {flag}")
    write_image(sys.argv[1], tree)
