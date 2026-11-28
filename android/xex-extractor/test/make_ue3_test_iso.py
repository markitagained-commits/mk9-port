#!/usr/bin/env python3
"""xex-extractor (2026-11-28): synthetic Unreal Engine 3 packages (MK9's layout) inside a synthetic Xbox 360 image, to
check the app's Java shader scanner against shaders/tools/ue3_shader_scan.cpp. No game data: every byte is generated
here from a fixed seed. Compression is real LZO1X (liblzo2 through ctypes: lzo1x_1 and lzo1x_999), so the decoders
see every kind of match.

  python3 make_ue3_test_iso.py <out.iso> <packages dir> [--big]

Writes the image (game partition at 0x0FD90000, XGD2), and the same .xxx files loose in <packages dir> (for the C++
tool), plus <packages dir>/list.txt (their paths). What the packages hold:
  - Asset/BGND_Mixed.xxx: a plain summary (with a container magic in it: raw junk, must be ignored) and four chunks,
    MK9 header (tag, 0x20000) and Mass Effect header (tag, tag); containers across a block boundary and across a chunk
    boundary, duplicates, invalid sizes; one chunk with a corrupt block (a bad block, skipped).
  - Asset/Engine.xxx: fully compressed (chunks from offset 0), lzo1x_999, multi-block chunks of ~1.5 MB, the largest
    legal container (0x40000 + 0x40000), one ending exactly at the end of the plain stream, one cut off by it.
  - Asset/Sub/Raw_Uncompressed.xxx: no chunks (raw scan), a tag pattern that fails validation.
  - Asset/Sub/Deeper/UPPER.XXX, Asset/Empty.xxx (0 bytes), Asset/Notes.bin (containers, not a package: ignored).
"""
import ctypes
import ctypes.util
import os
import random
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "tools"))
import make_test_iso as iso  # noqa: E402  (dir_table, fake_xex, SECTOR, MAGIC)

TAG = 0x9E2A83C1
BLOCK = 0x20000


def load_lzo():
    for name in (os.environ.get("LZO_LIB"), ctypes.util.find_library("lzo2"), "liblzo2.so.2", "liblzo2.so"):
        if not name:
            continue
        try:
            return ctypes.CDLL(name)
        except OSError:
            pass
    sys.exit("liblzo2 not found (apt install liblzo2-2, or set LZO_LIB)")


LZO = load_lzo()
WRK = ctypes.create_string_buffer(1 << 20)


def lzo_compress(data, best):
    out = ctypes.create_string_buffer(len(data) + len(data) // 16 + 64 + 3)
    n = ctypes.c_size_t(0)
    fn = LZO.lzo1x_999_compress if best else LZO.lzo1x_1_compress
    r = fn(data, ctypes.c_size_t(len(data)), out, ctypes.byref(n), WRK)
    assert r == 0, r
    return out.raw[:n.value]


def lzo_ok(comp, ulen):
    out = ctypes.create_string_buffer(ulen)
    n = ctypes.c_size_t(ulen)
    r = LZO.lzo1x_decompress_safe(comp, ctypes.c_size_t(len(comp)), out, ctypes.byref(n), None)
    return r == 0 and n.value == ulen


def chunk(plain, best=False, mk9=True, corrupt_block=None):
    blocks = [plain[i:i + BLOCK] for i in range(0, len(plain), BLOCK)]
    comp = [lzo_compress(b, best) for b in blocks]
    if corrupt_block is not None:
        c = bytearray(comp[corrupt_block])
        for i in range(len(c) // 3, len(c) - 3):
            c[i] ^= 0x5A
        assert not lzo_ok(bytes(c), len(blocks[corrupt_block])), "corruption did not break the block"
        comp[corrupt_block] = bytes(c)
    out = struct.pack(">IIII", TAG, BLOCK if mk9 else TAG, sum(map(len, comp)), len(plain))
    for c, b in zip(comp, blocks):
        out += struct.pack(">II", len(c), len(b))
    return out + b"".join(comp)


class Gen:
    def __init__(self, seed):
        self.r = random.Random(seed)

    def noise(self, n):
        return bytes(self.r.getrandbits(8) for _ in range(n))

    def text(self, n):  # compressible: words, repeats, runs of zeros (all LZO match kinds)
        words = [b"Material", b"Texture2D", b"StaticMesh", b"\x00" * 9, b"Scorpion", b"Package", b"\xff\xff\xff\xff",
                 b"ShaderCache", b"\x00" * 300, b"Kombat"]
        out = bytearray()
        while len(out) < n:
            if self.r.random() < 0.15:
                out += self.noise(self.r.randint(1, 40))
            elif self.r.random() < 0.05 and len(out) > 50000:
                s = self.r.randint(0, len(out) - 40000)   # far back-reference (M4 matches)
                out += out[s:s + self.r.randint(20, 3000)]
            else:
                out += self.r.choice(words)
        return bytes(out[:n])

    def container(self, vertex, virt, phys):
        body = bytearray(self.noise(virt + phys))
        struct.pack_into(">III", body, 0, 0x102A1100 | (1 if vertex else 0), virt, phys)
        return bytes(body)


def build_packages(big):
    g = Gen(9)
    shaders = [g.container(i % 3 == 0, g.r.randint(24, 3000), g.r.randint(4, 6000)) for i in range(40)]
    files = {}

    # --- BGND_Mixed.xxx: summary + chunks ---------------------------------------------------------------------
    summary = bytearray(g.text(5000))
    junk = g.container(False, 100, 100)
    summary[1000:1000 + len(junk)] = junk                    # raw junk: ignored (the package has chunks)
    p1 = bytearray(g.text(300000))
    p1[1000:1000 + len(shaders[0])] = shaders[0]
    s = BLOCK - 50                                            # across the first block boundary
    p1[s:s + len(shaders[1])] = shaders[1]
    p1 += shaders[2][:700]                                    # starts at the end of chunk 1 ...
    p2 = bytearray(shaders[2][700:]) + g.text(200000)         # ... and ends in chunk 2
    p2[50000:50000 + len(shaders[3])] = shaders[3]
    p2[90000:90000 + len(shaders[0])] = shaders[0]            # duplicate
    bad = bytearray(g.container(True, 23, 100))               # virtual size below 24: not a container
    p2[120000:120000 + len(bad)] = bad
    bad2 = bytearray(g.container(False, 100, 0))              # physical size 0
    p2[130000:130000 + len(bad2)] = bad2
    p3 = bytearray(g.text(150000))                            # corrupt block 1: the whole chunk is skipped
    p3[140000:140000 + len(shaders[4])] = shaders[4]
    p4 = bytearray(g.text(70000))                             # Mass Effect header (tag twice)
    p4[100:100 + len(shaders[5])] = shaders[5]
    data = bytes(summary) + chunk(bytes(p1)) + g.text(77) + chunk(bytes(p2), best=True) + \
        chunk(bytes(p3), corrupt_block=1) + chunk(bytes(p4), mk9=False) + g.noise(3000)
    files["Asset/BGND_Mixed.xxx"] = data

    # --- Engine.xxx: fully compressed ------------------------------------------------------------------------
    parts = []
    n_chunks = 6 if big else 3
    for c in range(n_chunks):
        p = bytearray(g.text(1_500_000 if big else 400_000))
        for k in range(6):
            sh = shaders[6 + (c * 6 + k) % 30]
            at = g.r.randint(0, len(p) - len(sh))
            p[at:at + len(sh)] = sh
        if c == 1:
            biggest = g.container(True, 0x40000, 0x40000)
            p[1000:1000 + len(biggest)] = biggest
            over = bytearray(g.container(False, 0x40001, 10))  # virtual size over the limit
            p[len(biggest) + 5000:len(biggest) + 5000 + len(over)] = over
        if c == n_chunks - 1:
            p += shaders[36]                                   # ends exactly at the end of the plain stream
            p += g.container(False, 500, 500)[:600]            # cut off: not a container
        parts.append(chunk(bytes(p), best=(c % 2 == 0)))
    files["Asset/Engine.xxx"] = b"".join(parts)

    # --- uncompressed package: raw scan --------------------------------------------------------------------------
    raw = bytearray(g.text(400000))
    raw[10:26] = struct.pack(">IIII", TAG, BLOCK, 999999, 5)  # fails validation
    for k, at in enumerate((100, 50000, 200000, 399000 - len(shaders[37]))):
        sh = shaders[37 + k % 3]
        raw[at:at + len(sh)] = sh
    files["Asset/Sub/Raw_Uncompressed.xxx"] = bytes(raw)
    files["Asset/Sub/Deeper/UPPER.XXX"] = g.text(1000) + chunk(bytes(bytearray(shaders[38]) + g.text(5000)))
    files["Asset/Empty.xxx"] = b""
    files["Asset/Notes.bin"] = shaders[39] * 2                # not a package: never read
    return files


def write_iso(path, files):
    sector_of = {}
    nxt = 40
    for name, data in files.items():
        sector_of[name] = nxt
        nxt += max(1, (len(data) + iso.SECTOR - 1) // iso.SECTOR)
    tables = {}

    def build(prefix):
        nonlocal nxt
        names = sorted({p[len(prefix):].split("/")[0] for p in files if p.startswith(prefix)}, key=str.lower)
        rows = []
        for n in names:
            full = prefix + n
            if full in files:
                rows.append((n, sector_of[full], len(files[full]), False))
            else:
                ss, sz = build(full + "/")
                rows.append((n, ss, sz, True))
        table = iso.dir_table(rows)
        sec = nxt
        nxt += len(table) // iso.SECTOR
        tables[sec] = table
        return sec, len(table)

    root_sector, root_size = build("")
    with open(path, "wb") as f:
        f.truncate(iso.BASE + nxt * iso.SECTOR + iso.SECTOR)
        vd = bytearray(iso.SECTOR)
        vd[0:20] = iso.MAGIC
        struct.pack_into("<II", vd, 0x14, root_sector, root_size)
        vd[0x7EC:0x7EC + 20] = iso.MAGIC
        f.seek(iso.BASE + 32 * iso.SECTOR)
        f.write(vd)
        for name, data in files.items():
            f.seek(iso.BASE + sector_of[name] * iso.SECTOR)
            f.write(data)
        for sec, table in tables.items():
            f.seek(iso.BASE + sec * iso.SECTOR)
            f.write(table)


def main():
    out_iso, pkg_dir = sys.argv[1], sys.argv[2]
    files = build_packages("--big" in sys.argv)
    files = {"default.xex": iso.fake_xex(), **files}
    write_iso(out_iso, files)
    os.makedirs(pkg_dir, exist_ok=True)
    listed = []
    for name, data in files.items():
        if not name.lower().endswith(".xxx"):
            continue
        p = os.path.join(pkg_dir, name.replace("/", "__"))
        with open(p, "wb") as f:
            f.write(data)
        listed.append(p)
    with open(os.path.join(pkg_dir, "list.txt"), "w") as f:
        f.write("\n".join(sorted(listed, key=str.lower)) + "\n")
    print("wrote %s: %d files, %d packages (%d bytes)" % (out_iso, len(files), len(listed),
                                                          sum(len(files[n]) for n in files if n.lower().endswith(".xxx"))))


if __name__ == "__main__":
    main()
