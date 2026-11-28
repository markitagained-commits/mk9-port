#!/usr/bin/env python3
"""xex-extractor (2026-11-28): unpacks mk9_shaders.bin (the "MK9 XEX Extractor" app's "Extract shaders" output, made on
the phone from the player's own disc) into the same loose files shaders/tools/ue3_shader_scan writes:
<out>/{vs,ps}_<fnv64>.bin, each one complete Xbox 360 shader container (big-endian, virtual part then physical part).
That folder is what renut_shader_cache_gen reads (as out/renut_shader_dump, docs/mk9-renut-census.md).

Format (android/xex-extractor/app/src/main/java/com/markita/mk9/extractor/ShaderPack.java): gzip of a 32-byte header
("MK9SHDR\\0", u32 LE version 1, u32 flags, 16 zero bytes), then per container {u8 kind (1 vs, 0 ps), 3 zero bytes,
u32 LE length, u64 LE hash (ue3_shader_scan's FNV-1a variant), the bytes}, a terminator (kind 0xFF, length 0), then u32 LE length + JSON counters.
Every entry is checked (hash, container magic and sizes) before anything is written.

  python3 tools/mk9_shaders_import.py mk9_shaders.bin --out out/ue3scan
  python3 tools/mk9_shaders_import.py mk9_shaders.bin --check            # verify only, write nothing
"""
import argparse
import gzip
import json
import os
import struct
import sys

MAGIC = b"MK9SHDR\0"


def fnv64(data):
    # ue3_shader_scan's hash: FNV-1a 64 with the basis 1469598103934665603 (the standard one minus its last digit).
    h = 1469598103934665603
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def read_pack(path):
    raw = open(path, "rb").read()
    data = gzip.decompress(raw) if raw[:2] == b"\x1f\x8b" else raw
    if data[:8] != MAGIC:
        sys.exit("%s: not an mk9_shaders.bin (magic %r)" % (path, data[:8]))
    version, flags = struct.unpack_from("<II", data, 8)
    if version != 1:
        sys.exit("%s: format version %d, this tool reads 1" % (path, version))
    off = 32
    entries = []
    while True:
        if off + 16 > len(data):
            sys.exit("%s: truncated (no terminator)" % path)
        kind, n, h = data[off], struct.unpack_from("<I", data, off + 4)[0], struct.unpack_from("<Q", data, off + 8)[0]
        off += 16
        if kind == 0xFF:
            break
        if kind not in (0, 1) or off + n > len(data):
            sys.exit("%s: bad entry at byte %d (kind %d, length %d)" % (path, off - 16, kind, n))
        blob = data[off:off + n]
        off += n
        magic, virt, phys = struct.unpack_from(">III", blob, 0)
        if (magic & 0xFFFFFF00) != 0x102A1100 or virt + phys != n or (magic & 1) != kind:
            sys.exit("%s: entry %d is not a consistent shader container" % (path, len(entries)))
        entries.append((kind, h, blob))
    (jl,) = struct.unpack_from("<I", data, off)
    stats = json.loads(data[off + 4:off + 4 + jl].decode("utf-8"))
    return entries, stats


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pack", help="mk9_shaders.bin")
    ap.add_argument("--out", help="folder for {vs,ps}_<fnv64>.bin (created; existing files are kept)")
    ap.add_argument("--check", action="store_true", help="verify the file only")
    ap.add_argument("--no-hash-check", action="store_true", help="skip the FNV recomputation (faster)")
    a = ap.parse_args()
    if not a.out and not a.check:
        ap.error("--out or --check")
    entries, stats = read_pack(a.pack)
    seen = set()
    for kind, h, blob in entries:
        if h in seen:
            sys.exit("duplicate entry %016x" % h)
        seen.add(h)
        if not a.no_hash_check and fnv64(blob) != h:
            sys.exit("hash mismatch in entry %016x" % h)
    vs = sum(1 for k, _, _ in entries if k == 1)
    total = sum(len(b) for _, _, b in entries)
    if stats.get("distinct") != len(entries):
        sys.exit("trailer says %s distinct, the file holds %d" % (stats.get("distinct"), len(entries)))
    written = 0
    if a.out:
        os.makedirs(a.out, exist_ok=True)
        for kind, h, blob in entries:
            p = os.path.join(a.out, "%s_%016x.bin" % ("vs" if kind else "ps", h))
            if not os.path.exists(p):
                with open(p, "wb") as f:
                    f.write(blob)
                written += 1
    # Same counters as ue3_shader_scan's summary line.
    print("%d packages, %d chunks, %d bad blocks, %d containers seen, %d distinct, %d new files"
          % (stats["packages"], stats["chunks"], stats["bad_blocks"], stats["seen"], len(entries), written))
    print("%d VS, %d PS, %.1f MB of containers; from %.2f GB of packages (app %s)"
          % (vs, len(entries) - vs, total / 1048576.0, stats.get("package_bytes", 0) / 1e9, stats.get("app", "?")))


if __name__ == "__main__":
    main()
