#!/usr/bin/env python3
"""android-port (2026-11-28): writes a small synthetic Xbox 360 XGD2 image (sparse file, game partition at 0x0FD90000,
XDVDFS) for CI's extractor tests: a fake default.xex (an XEX2 header with title 575207FD, version 0.0.0.8, nothing
else) and two folders of patterned files. No game data.

    python3 tools/make_test_iso.py out/test.iso
"""
import struct
import sys

SECTOR = 2048
BASE = 0x0FD90000
MAGIC = b"MICROSOFT*XBOX*MEDIA"


def fake_xex(title=0x575207FD, version=8):
    head = bytearray(0x200)
    head[0:4] = b"XEX2"
    struct.pack_into(">IIIII", head, 4, 0, 0x200, 0, 0x100, 1)   # flags, pe offset, reserved, security, 1 header
    struct.pack_into(">II", head, 0x18, 0x00040006, 0x40)         # execution info at 0x40
    struct.pack_into(">IIII", head, 0x40, 0x12345678, version, version, title)
    return bytes(head) + bytes(range(256)) * 8


def pattern(n, seed):
    return bytes((i * 31 + seed) & 0xFF for i in range(n))


def dir_table(entries):
    """entries: [(name, sector, size, is_dir)]; a chain through the right-child links (a valid, if lopsided, tree)."""
    out = bytearray()
    offsets = []
    for name, sector, size, is_dir in entries:
        offsets.append(len(out))
        rec = struct.pack("<HHIIBB", 0, 0, sector, size, 0x10 if is_dir else 0x20, len(name)) + name.encode()
        rec += b"\xff" * (-len(rec) % 4)
        out += rec
    for i in range(len(entries) - 1):
        struct.pack_into("<H", out, offsets[i] + 2, offsets[i + 1] // 4)
    out += b"\xff" * (-len(out) % SECTOR)
    return bytes(out)


def main(path):
    files = {
        "default.xex": fake_xex(),
        "Asset/BGND_Test.xxx": pattern(3 * SECTOR + 123, 1),
        "Asset/Sub/Deep.bin": pattern(5000, 2),
        "Movies/Intro.bik": pattern(70000, 3),
    }
    next_sector = 40
    placed = {}
    for name, data in files.items():
        placed[name] = next_sector
        next_sector += (len(data) + SECTOR - 1) // SECTOR

    def make_dir(prefix):
        names = sorted({p[len(prefix):].split("/")[0] for p in files if p.startswith(prefix)}, key=str.lower)
        return names

    tables = {}

    def build(prefix):
        nonlocal next_sector
        rows = []
        for n in make_dir(prefix):
            full = prefix + n
            if full in files:
                rows.append((n, placed[full], len(files[full]), False))
            else:
                sub_sector, sub_size = build(full + "/")
                rows.append((n, sub_sector, sub_size, True))
        table = dir_table(rows)
        sector = next_sector
        next_sector += len(table) // SECTOR
        tables[sector] = table
        return sector, len(table)

    root_sector, root_size = build("")
    with open(path, "wb") as f:
        f.truncate(BASE + next_sector * SECTOR + SECTOR)
        vd = bytearray(SECTOR)
        vd[0:20] = MAGIC
        struct.pack_into("<II", vd, 0x14, root_sector, root_size)
        vd[0x7EC:0x7EC + 20] = MAGIC
        f.seek(BASE + 32 * SECTOR)
        f.write(vd)
        for name, data in files.items():
            f.seek(BASE + placed[name] * SECTOR)
            f.write(data)
        for sector, table in tables.items():
            f.seek(BASE + sector * SECTOR)
            f.write(table)
    print("wrote %s: %d files" % (path, len(files)))


if __name__ == "__main__":
    main(sys.argv[1])
