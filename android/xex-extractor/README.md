# MK9 XEX Extractor (Android)

A tiny standalone APK (no NDK, no game data) that reads the player's own Xbox 360 `.iso` on the phone:

| Button | Output (Downloads) | What it is |
|---|---|---|
| Extract default.xex | `default.xex` | the executable, copied byte for byte |
| Extract shaders | `mk9_shaders.bin` | every shader container of the disc's Unreal packages (`Asset/**/*.xxx`) |
| Extract both | both files | one pick, one pass each |

Release APK (CI, debug-signed): https://github.com/markitagained-commits/mk9-port/releases/download/xex-extractor/mk9-xex-extractor.apk

## Shaders

`Ue3ShaderScan.java` is `shaders/tools/ue3_shader_scan.cpp` ported to Java: the same chunk search (tag 0x9E2A83C1 +
0x20000 or the tag again), LZO1X decoder, container rule (0x102A11xx, sizes 24..0x40000 / 1..0x40000), raw scan only for
packages without chunks, and the same hash (FNV-1a 64 with ue3_shader_scan's basis 1469598103934665603). It reads each
package front to back in 8 MB positional reads straight from the ISO (no temporary files, a few MB of heap).
CI (`test/run_shader_tests.sh`) builds the C++ tool and checks both on synthetic LZO packages: same summary line, same
files, byte for byte, with read windows from 64 bytes to the default.

`mk9_shaders.bin` = gzip of: 32-byte header (`MK9SHDR\0`, u32 LE version 1, u32 flags, 16 zero bytes); per distinct
container `{u8 kind (1 vs, 0 ps), 3 zero bytes, u32 LE length, u64 LE hash, the container verbatim (big-endian)}`;
terminator (kind 0xFF, length 0, hash 0); u32 LE length + JSON counters (packages, chunks, bad_blocks, seen, distinct,
package_bytes, app). Full description: `app/src/main/java/com/markita/mk9/extractor/ShaderPack.java`.

Turn it back into ue3_shader_scan's output (`{vs,ps}_<hash>.bin`, what `renut_shader_cache_gen` reads from
`out/renut_shader_dump`):

```sh
python3 tools/mk9_shaders_import.py mk9_shaders.bin --out out/renut_shader_dump
```

MK9 (Komplete Edition) expectations: 1,184 packages, 4,219,240,448 bytes; the C++ tool found 6,381 chunks, 0 bad
blocks, 73,170 containers seen, 19,005 distinct (docs/mk9-notes.md).

## Disclaimer

Unofficial fan tool, licensed GPL-3.0 like the rest of this repository. Not affiliated with, endorsed by, or connected
to Warner Bros. Entertainment, Warner Bros. Games, NetherRealm Studios, Microsoft, or any parent company or partner.
It contains no game content; it only reads a disc image you already own, on your own device, for your personal use.
All trademarks belong to their respective owners.
