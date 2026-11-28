// xex-extractor (2026-11-28): shaders/tools/ue3_shader_scan.cpp ported to plain Java (no Android classes, no NDK), so the
// phone can pull MK9's Xbox 360 shader containers out of the disc's Unreal packages (Asset/*.xxx) and CI can check it
// against the C++ scanner on the host JVM (android/xex-extractor/test/run_shader_tests.sh).
//
// Same results as the C++ tool, package by package and container by container:
//  1. Compressed chunks are found by their header pattern anywhere in the file: tag 0x9E2A83C1, then the tag again or
//     the block size 0x20000 (MK9), compressed size, uncompressed size (<= 64 MB), then (compressed, uncompressed) per
//     128 KB block; the sums must match and the data must fit in the file. Every block is LZO1X
//     (lzo1x_decompress_safe, bounds-checked; back-references only inside the block). A chunk with a bad block is
//     skipped (the search goes on at the next byte); a good one is appended to the package's "plain" stream and the
//     search resumes after its data.
//  2. The plain stream (all good chunks of the package, concatenated) is scanned at every byte for a 2008 shader
//     container: (BE u32 & 0xFFFFFF00) == 0x102A1100, virtual size in [24, 0x40000], physical size in [1, 0x40000],
//     container inside the stream. Each one counts as "seen"; it is kept when its FNV-1a-style 64-bit hash (ue3_shader_scan's basis, see fnv64) of (virtual + physical)
//     bytes is new. Bit 0 of the magic: 1 = vertex shader (vs_), 0 = pixel shader (ps_).
//  3. Only a package without any good chunk has its raw bytes scanned the same way (a compressed package's raw bytes
//     hold container magics among the LZO literals: junk).
//
// What differs is only how the bytes are read: positional reads through a sliding window (default 8 MB) instead of
// loading the whole file, so a 64 MB package costs a few MB of heap, and the plain stream is scanned as it grows
// (a container is at most 0x80000 bytes, so 512 KB of look-ahead is kept). Package files are read once, front to back,
// except a package with no good chunk at all, which is read a second time for step 3 (none of MK9's 1,184 packages:
// docs/mk9-notes.md, "Shaders from the game files").
package com.markita.mk9.extractor;

import java.io.IOException;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;

public final class Ue3ShaderScan {
    public static final int TAG = 0x9E2A83C1;
    public static final int MK9_BLOCK = 0x20000;
    public static final int MAX_CHUNK = 0x4000000;          // 64 MB: usize limit of the C++ tool
    public static final int MAX_PART = 0x40000;             // virtual / physical size limit
    static final int LOOKAHEAD = 2 * MAX_PART;              // longest possible container
    public static final int DEFAULT_WINDOW = 8 << 20;

    /** Positional reads of one package file (e.g. a file's extent inside the ISO). */
    public interface Source {
        long size();
        /** Reads exactly len bytes at pos (pos + len <= size()). */
        void readFully(long pos, byte[] dst, int off, int len) throws IOException;
    }

    /** Receives each distinct container once, in the order the C++ tool writes them. */
    public interface Sink {
        void shader(boolean vertex, long fnv64, byte[] buf, int off, int len) throws IOException;
    }

    /** Package bytes consumed so far (for a progress bar). */
    public interface Progress { void bytes(long consumedInThisPackage); }

    // Counters, as the C++ tool prints them.
    public int packages, chunks, badBlocks;
    public long found, written;
    public long bytesRead;
    private final HashSet<Long> seen = new HashSet<>();
    private final int windowSize;

    public Ue3ShaderScan() { this(DEFAULT_WINDOW); }

    /** windowSize: bytes per sequential read (tests use tiny windows to exercise every boundary). */
    public Ue3ShaderScan(int windowSize) { this.windowSize = Math.max(64, windowSize); }

    public int distinct() { return seen.size(); }

    /** The C++ tool's summary line, minus "new files" (the same as distinct here). */
    public String summary() {
        return String.format(Locale.ROOT, "%d packages, %d chunks, %d bad blocks, %d containers seen, %d distinct",
                packages, chunks, badBlocks, found, seen.size());
    }

    // ---------------------------------------------------------------------------------------------------------------
    // One package.

    private byte[] win = new byte[0];
    private long winStart;
    private int winLen;
    private byte[] blockIn = new byte[0];
    private byte[] chunkOut = new byte[0];

    /** Makes [pos, pos + n) readable from win; returns its index in win. */
    private int window(Source src, long pos, int n) throws IOException {
        if (pos >= winStart && pos + n <= winStart + winLen) return (int) (pos - winStart);
        long left = src.size() - pos;
        int len = (int) Math.min(Math.max(windowSize, n), left);
        if (win.length < len) win = new byte[len];
        src.readFully(pos, win, 0, len);
        bytesRead += len;
        winStart = pos;
        winLen = len;
        return 0;
    }

    private static int be(byte[] b, int i) {
        return (b[i] & 0xFF) << 24 | (b[i + 1] & 0xFF) << 16 | (b[i + 2] & 0xFF) << 8 | (b[i + 3] & 0xFF);
    }

    public void scanPackage(Source src, Sink sink, Progress progress) throws IOException {
        ++packages;
        winStart = 0;
        winLen = 0;
        final long size = src.size();
        StreamScan plain = new StreamScan(sink);
        boolean anyChunk = false;
        long off = 0;
        long lastProgress = 0;
        while (off + 16 <= size) {
            int w = window(src, off, 16);
            // Fast search for the tag inside the current window.
            int end = winLen - 16;                         // last index whose 16 bytes are in the window
            int i = w;
            byte[] b = win;
            while (i <= end && !(b[i] == (byte) 0x9E && b[i + 1] == (byte) 0x2A && b[i + 2] == (byte) 0x83
                    && b[i + 3] == (byte) 0xC1)) ++i;
            if (i > end) {                                 // nothing here: continue at the first unchecked byte
                off = winStart + end + 1;
                continue;
            }
            off = winStart + i;
            if (progress != null && off - lastProgress >= (1 << 20)) { progress.bytes(off); lastProgress = off; }
            long next = tryChunk(src, off, size, plain);
            if (next < 0) { ++off; continue; }
            anyChunk = true;
            off = next;
        }
        plain.finish();
        if (!anyChunk) {                                   // step 3: the raw file, uncompressed packages only
            StreamScan raw = new StreamScan(sink);
            for (long pos = 0; pos < size; ) {
                int n = (int) Math.min(windowSize, size - pos);
                int w = window(src, pos, n);
                raw.feed(win, w, n);
                pos += n;
                if (progress != null) progress.bytes(pos);
            }
            raw.finish();
        }
        if (progress != null) progress.bytes(size);
    }

    /** Validates and decompresses the chunk whose header is at off; returns the offset after its data, or -1. */
    private long tryChunk(Source src, long off, long size, StreamScan plain) throws IOException {
        int w = window(src, off, 16);
        int second = be(win, w + 4);
        if (second != TAG && second != MK9_BLOCK) return -1;
        long csize = be(win, w + 8) & 0xFFFFFFFFL, usize = be(win, w + 12) & 0xFFFFFFFFL;
        if (usize == 0 || usize > MAX_CHUNK || csize == 0 || csize > size) return -1;
        int nblocks = (int) ((usize + 0x1FFFF) / 0x20000);
        long hdr = off + 16;
        long data = hdr + nblocks * 8L;
        if (data > size) return -1;
        int t = window(src, hdr, nblocks * 8);
        long sumC = 0, sumU = 0;
        long[] bc = new long[nblocks], bu = new long[nblocks];
        for (int k = 0; k < nblocks; ++k) {
            bc[k] = be(win, t + k * 8) & 0xFFFFFFFFL;
            bu[k] = be(win, t + k * 8 + 4) & 0xFFFFFFFFL;
            sumC += bc[k];
            sumU += bu[k];
        }
        if (sumC != csize || sumU != usize || data + csize > size) return -1;
        if (chunkOut.length < usize) chunkOut = new byte[(int) usize];
        int produced = 0;
        for (int k = 0; k < nblocks; ++k) {
            // bu[k] <= usize <= 64 MB; bc[k] <= csize <= file size. A block is read through the window when it fits.
            int inOff;
            byte[] in;
            if (bc[k] > Integer.MAX_VALUE - 8) { ++badBlocks; return -1; }
            int n = (int) bc[k];
            if (n <= windowSize) {
                inOff = window(src, data, n);
                in = win;
            } else {
                if (blockIn.length < n) blockIn = new byte[n];
                src.readFully(data, blockIn, 0, n);
                bytesRead += n;
                in = blockIn;
                inOff = 0;
            }
            if (!Lzo1x.decompress(in, inOff, n, chunkOut, produced, (int) bu[k])) {
                ++badBlocks;
                return -1;
            }
            produced += (int) bu[k];
            data += n;
        }
        ++chunks;
        plain.feed(chunkOut, 0, (int) usize);
        return data;
    }

    // ---------------------------------------------------------------------------------------------------------------
    // Container scan over a stream of bytes that grows (the plain stream, or the raw file).

    private final class StreamScan {
        private final Sink sink;
        private byte[] buf = new byte[1 << 16];
        private int len;     // valid bytes in buf
        private int pos;     // next index to test

        StreamScan(Sink sink) { this.sink = sink; }

        void feed(byte[] src, int off, int n) throws IOException {
            if (len + n > buf.length) {
                // Drop what is already scanned, then grow if still needed.
                System.arraycopy(buf, pos, buf, 0, len - pos);
                len -= pos;
                pos = 0;
                if (len + n > buf.length) {
                    byte[] nb = new byte[Math.max(len + n, buf.length * 2)];
                    System.arraycopy(buf, 0, nb, 0, len);
                    buf = nb;
                }
            }
            System.arraycopy(src, off, buf, len, n);
            len += n;
            scan(len - LOOKAHEAD);
        }

        void finish() throws IOException {
            scan(len - 24);
            len = pos = 0;
        }

        /** Tests every index pos..last (inclusive). */
        private void scan(int last) throws IOException {
            final byte[] b = buf;
            int i = pos;
            for (; i <= last; ++i) {
                if (b[i] != 0x10 || b[i + 1] != 0x2A || b[i + 2] != 0x11) continue;
                long vs = be(b, i + 4) & 0xFFFFFFFFL, ps = be(b, i + 8) & 0xFFFFFFFFL;
                if (vs < 24 || vs > MAX_PART || ps == 0 || ps > MAX_PART || i + vs + ps > len) continue;
                ++found;
                int n = (int) (vs + ps);
                long h = fnv64(b, i, n);
                if (!seen.add(h)) continue;
                ++written;
                sink.shader((b[i + 3] & 1) != 0, h, b, i, n);
            }
            if (i > pos) pos = i;
        }
    }

    public static long fnv64(byte[] b, int off, int n) {
        // ue3_shader_scan's basis is 1469598103934665603 (0x14650FB0739D0383): FNV-1a's 14695981039346656037 with its
        // last digit missing. Kept as it is, so the file names (and every hash already in the project) match.
        long h = 1469598103934665603L;
        for (int i = off, e = off + n; i < e; ++i) h = (h ^ (b[i] & 0xFF)) * 0x100000001b3L;
        return h;
    }

    public static String fileName(boolean vertex, long fnv64) {
        return (vertex ? "vs_" : "ps_") + String.format(Locale.ROOT, "%016x", fnv64) + ".bin";
    }

    /** For tests: collects (name, bytes) pairs. */
    public static final class Collect implements Sink {
        public final List<String> names = new ArrayList<>();
        public final List<byte[]> data = new ArrayList<>();
        @Override public void shader(boolean vertex, long h, byte[] buf, int off, int len) {
            names.add(fileName(vertex, h));
            data.add(java.util.Arrays.copyOfRange(buf, off, off + len));
        }
    }

    // ---------------------------------------------------------------------------------------------------------------

    /** The C++ tool's Lzo(): lzo1x_decompress_safe, bounds-checked, back-references only inside out[outOff..]. */
    public static final class Lzo1x {
        private Lzo1x() {}

        public static boolean decompress(byte[] in, int inOff, int inLen, byte[] out, int outOff, int outLen) {
            final int ie = inOff + inLen, oe = outOff + outLen;
            int ip = inOff, op = outOff;
            int t;
            int m;
            if (ip >= ie) return false;
            boolean first = false;
            int entry = 0;                                 // 0: top of the loop, 2: match_next
            t = 0;
            if ((in[ip] & 0xFF) > 17) {
                t = (in[ip++] & 0xFF) - 17;
                if (t < 4) {
                    entry = 2;
                } else {
                    if (ie - ip < t || oe - op < t) return false;
                    System.arraycopy(in, ip, out, op, t); ip += t; op += t;
                    first = true;
                }
            }
            for (;;) {
                int state;                                 // 0: match, 1: match_done, 2: match_next
                if (entry == 2) {
                    entry = 0;
                    state = 2;
                } else {
                    state = -1;
                    if (!first) {
                        if (ip >= ie) return false;
                        t = in[ip++] & 0xFF;
                        if (t >= 16) {
                            state = 0;
                        } else {
                            if (t == 0) {
                                int v = 15;
                                while (ip < ie && in[ip] == 0) { v += 255; ++ip; }
                                if (ip >= ie) return false;
                                t = v + (in[ip++] & 0xFF);
                            }
                            int n = t + 3;
                            if (ie - ip < n || oe - op < n) return false;
                            System.arraycopy(in, ip, out, op, n); ip += n; op += n;
                        }
                    }
                    first = false;
                    if (state == -1) {
                        if (ip >= ie) return false;
                        t = in[ip++] & 0xFF;
                        if (t < 16) {
                            if (ip >= ie) return false;
                            m = op - (1 + 0x0800) - (t >> 2) - ((in[ip++] & 0xFF) << 2);
                            if (m < outOff || oe - op < 3) return false;
                            for (int k = 0; k < 3; ++k) out[op + k] = out[m + k];
                            op += 3;
                            state = 1;
                        } else {
                            state = 0;
                        }
                    }
                }
                for (;;) {
                    if (state == 0) {
                        if (t >= 64) {
                            if (ip >= ie) return false;
                            m = op - 1 - ((t >> 2) & 7) - ((in[ip++] & 0xFF) << 3);
                            t = (t >> 5) - 1;
                            if (!copy(out, outOff, oe, m, op, t + 2)) return false;
                            op += t + 2;
                        } else if (t >= 32) {
                            t &= 31;
                            if (t == 0) {
                                int v = 31;
                                while (ip < ie && in[ip] == 0) { v += 255; ++ip; }
                                if (ip >= ie) return false;
                                t = v + (in[ip++] & 0xFF);
                            }
                            if (ie - ip < 2) return false;
                            m = op - 1 - (((in[ip] & 0xFF) >> 2) + ((in[ip + 1] & 0xFF) << 6));
                            ip += 2;
                            if (!copy(out, outOff, oe, m, op, t + 2)) return false;
                            op += t + 2;
                        } else if (t >= 16) {
                            m = op - ((t & 8) << 11);
                            t &= 7;
                            if (t == 0) {
                                int v = 7;
                                while (ip < ie && in[ip] == 0) { v += 255; ++ip; }
                                if (ip >= ie) return false;
                                t = v + (in[ip++] & 0xFF);
                            }
                            if (ie - ip < 2) return false;
                            m -= ((in[ip] & 0xFF) >> 2) + ((in[ip + 1] & 0xFF) << 6);
                            ip += 2;
                            if (m == op) return op == oe;  // end of stream
                            m -= 0x4000;
                            if (!copy(out, outOff, oe, m, op, t + 2)) return false;
                            op += t + 2;
                        } else {
                            if (ip >= ie) return false;
                            m = op - 1 - (t >> 2) - ((in[ip++] & 0xFF) << 2);
                            if (!copy(out, outOff, oe, m, op, 2)) return false;
                            op += 2;
                        }
                        state = 1;
                    }
                    if (state == 1) {                      // match_done
                        t = in[ip - 2] & 3;
                        if (t == 0) break;
                    }
                    // match_next
                    if (ie - ip < t || oe - op < t) return false;
                    System.arraycopy(in, ip, out, op, t); ip += t; op += t;
                    if (ip >= ie) return false;
                    t = in[ip++] & 0xFF;
                    state = 0;
                }
            }
        }

        /** Overlapping forward copy (LZ77 semantics), from must not precede the block. */
        private static boolean copy(byte[] out, int outStart, int oe, int from, int op, int n) {
            if (from < outStart || oe - op < n || n < 0) return false;
            for (int i = 0; i < n; ++i) out[op + i] = out[from + i];
            return true;
        }
    }
}
