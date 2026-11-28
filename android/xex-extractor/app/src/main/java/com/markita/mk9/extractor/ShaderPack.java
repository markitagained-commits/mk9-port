// xex-extractor (2026-11-28): writes mk9_shaders.bin, the one file the phone sends for building Renut's shader cache.
// Pure Java (no Android classes). Read back by tools/mk9_shaders_import.py, which writes the same
// {vs,ps}_<fnv64>.bin files as shaders/tools/ue3_shader_scan (the input of renut_shader_cache_gen).
//
// mk9_shaders.bin = gzip (RFC 1952) of:
//   header, 32 bytes, little-endian:
//     0  8  magic "MK9SHDR\0"
//     8  4  format version = 1
//    12  4  flags = 0
//    16  16 zero
//   entries, one per distinct container, in the order ue3_shader_scan writes them:
//     0  1  kind: 1 = vertex shader (vs_), 0 = pixel shader (ps_)   (bit 0 of the container magic)
//     1  3  zero
//     4  4  length n (u32 LE) = the container's virtual + physical size
//     8  8  hash of the n bytes (u64 LE): ue3_shader_scan's FNV-1a 64 (basis 1469598103934665603), as in its file name
//    16  n  the container, verbatim (big-endian, as in the package: virtual part, then physical part)
//   terminator: kind 0xFF, three zero bytes, length 0, hash 0 (16 bytes)
//   trailer: u32 LE length + that many bytes of UTF-8 JSON with the scan's counters
//     {"packages":..,"chunks":..,"bad_blocks":..,"seen":..,"distinct":..,"package_bytes":..,"app":".."}
package com.markita.mk9.extractor;

import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.zip.Deflater;
import java.util.zip.GZIPOutputStream;

public final class ShaderPack implements Ue3ShaderScan.Sink {
    public static final byte[] MAGIC = { 'M', 'K', '9', 'S', 'H', 'D', 'R', 0 };
    public static final int VERSION = 1;

    private final GZIPOutputStream gz;
    private final byte[] head = new byte[16];
    public long entries;
    public long payloadBytes;

    private long compressed;

    /** Bytes of mk9_shaders.bin written so far (gzip). */
    public long compressedBytes() { return compressed; }

    public ShaderPack(OutputStream out) throws IOException {
        OutputStream counting = new java.io.FilterOutputStream(out) {
            @Override public void write(int b) throws IOException { out.write(b); ++compressed; }
            @Override public void write(byte[] b, int off, int len) throws IOException { out.write(b, off, len); compressed += len; }
        };
        gz = new GZIPOutputStream(counting, 1 << 16) { { def.setLevel(Deflater.BEST_COMPRESSION); } };
        byte[] h = new byte[32];
        System.arraycopy(MAGIC, 0, h, 0, 8);
        le32(h, 8, VERSION);
        gz.write(h);
    }

    @Override
    public void shader(boolean vertex, long fnv64, byte[] buf, int off, int len) throws IOException {
        entry(vertex ? 1 : 0, len, fnv64);
        gz.write(buf, off, len);
        ++entries;
        payloadBytes += len;
    }

    private void entry(int kind, int len, long hash) throws IOException {
        java.util.Arrays.fill(head, (byte) 0);
        head[0] = (byte) kind;
        le32(head, 4, len);
        for (int i = 0; i < 8; ++i) head[8 + i] = (byte) (hash >>> (8 * i));
        gz.write(head);
    }

    /** Terminator, trailer, gzip footer. Does not close the underlying stream. */
    public void finish(Ue3ShaderScan s, long packageBytes, String app) throws IOException {
        entry(0xFF, 0, 0);
        String json = "{\"packages\":" + s.packages + ",\"chunks\":" + s.chunks + ",\"bad_blocks\":" + s.badBlocks
                + ",\"seen\":" + s.found + ",\"distinct\":" + s.distinct() + ",\"package_bytes\":" + packageBytes
                + ",\"app\":\"" + app.replace("\\", "").replace("\"", "") + "\"}";
        byte[] j = json.getBytes(StandardCharsets.UTF_8);
        byte[] n = new byte[4];
        le32(n, 0, j.length);
        gz.write(n);
        gz.write(j);
        gz.finish();
        gz.flush();
    }

    private static void le32(byte[] b, int o, int v) {
        b[o] = (byte) v; b[o + 1] = (byte) (v >>> 8); b[o + 2] = (byte) (v >>> 16); b[o + 3] = (byte) (v >>> 24);
    }
}
