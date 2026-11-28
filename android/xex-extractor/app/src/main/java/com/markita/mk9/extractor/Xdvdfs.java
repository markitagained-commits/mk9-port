// xex-extractor (2026-11-28): pure Java XDVDFS reader (no Android classes), so CI unit-tests it on the host JVM.
// Finds the game partition of an Xbox 360 disc image and default.xex in its root directory, and copies that file out
// with positional 1 MB reads. Ported from ../app/src/main/java/com/markita/mk9/IsoImage.java (android-port, 90191ce),
// trimmed to what this app needs.
package com.markita.mk9.extractor;

import java.io.IOException;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.HashSet;
import java.util.Set;

public final class Xdvdfs {
    public static final int SECTOR = 2048;
    public static final byte[] MAGIC = "MICROSOFT*XBOX*MEDIA".getBytes(StandardCharsets.US_ASCII);
    /** Game partition offsets: plain XDVDFS, XGD2, XGD3, XGD1. The volume descriptor is at partition + 0x10000. */
    public static final long[] PARTITIONS = { 0x00000000L, 0x0FD90000L, 0x02080000L, 0x18300000L };
    public static final long DESCRIPTOR_OFFSET = 0x10000L;
    public static final int COPY_BUFFER = 1 << 20;
    static final int ATTR_DIRECTORY = 0x10;
    static final int MAX_DIRECTORY_BYTES = 64 << 20;

    /** What went wrong, so the UI (and the tests) can tell the cases apart. */
    public enum Kind { NOT_XBOX_ISO, COMPRESSED, NOT_FOUND, DAMAGED }

    public static final class XdvdfsException extends Exception {
        public final Kind kind;
        public XdvdfsException(Kind kind, String message) { super(message); this.kind = kind; }
    }

    public static final class Entry {
        public final String name;
        public final long sector;
        public final long size;
        public final boolean isDirectory;
        Entry(String name, long sector, long size, boolean isDirectory) {
            this.name = name; this.sector = sector; this.size = size; this.isDirectory = isDirectory;
        }
    }

    public interface Progress { void update(long done, long total); }

    private final FileChannel ch;
    public final long partition;
    final long rootSector;
    final long rootSize;

    private Xdvdfs(FileChannel ch, long partition, long rootSector, long rootSize) {
        this.ch = ch; this.partition = partition; this.rootSector = rootSector; this.rootSize = rootSize;
    }

    /** Opens the image: rejects compressed/container formats, finds the partition, reads the root directory location. */
    public static Xdvdfs open(FileChannel ch) throws IOException, XdvdfsException {
        rejectContainers(ch);
        long partition = -1;
        for (long p : PARTITIONS) {
            if (magicAt(ch, p + DESCRIPTOR_OFFSET)) { partition = p; break; }
        }
        if (partition < 0) {
            throw new XdvdfsException(Kind.NOT_XBOX_ISO, "Not an Xbox 360 ISO: no \"MICROSOFT*XBOX*MEDIA\" volume "
                    + "descriptor at any known game partition offset (0x0, 0x0FD90000, 0x02080000, 0x18300000).");
        }
        byte[] vd = readAt(ch, partition + DESCRIPTOR_OFFSET, SECTOR);
        if (vd.length < 0x20) throw new XdvdfsException(Kind.DAMAGED, "The image ends inside its volume descriptor.");
        ByteBuffer bb = ByteBuffer.wrap(vd).order(ByteOrder.LITTLE_ENDIAN);
        long rootSector = bb.getInt(0x14) & 0xFFFFFFFFL;
        long rootSize = bb.getInt(0x18) & 0xFFFFFFFFL;
        if (rootSize == 0 || rootSize > MAX_DIRECTORY_BYTES
                || partition + rootSector * SECTOR + rootSize > ch.size()) {
            throw new XdvdfsException(Kind.DAMAGED, "The root directory points outside the image (truncated or "
                    + "damaged ISO?).");
        }
        return new Xdvdfs(ch, partition, rootSector, rootSize);
    }

    private static void rejectContainers(FileChannel ch) throws IOException, XdvdfsException {
        byte[] h = readAt(ch, 0, 4);
        String m = h.length == 4 ? new String(h, StandardCharsets.ISO_8859_1) : "";
        String what = null;
        if (m.equals("CISO")) what = "a compressed CISO image";
        else if (m.equals("CCIM")) what = "a compressed CCI image";
        else if (m.equals("ZARC") || m.equals("ZARF")) what = "a ZAR archive";
        else if (m.startsWith("PK\u0003\u0004")) what = "a ZIP archive";
        else if (m.startsWith("7z\u00BC\u00AF")) what = "a 7z archive";
        else if (m.startsWith("Rar!")) what = "a RAR archive";
        else if ((h.length >= 2) && (h[0] & 0xFF) == 0x1F && (h[1] & 0xFF) == 0x8B) what = "a gzip archive";
        else if (m.equals("LIVE") || m.equals("PIRS") || m.equals("CON ")) what = "an Xbox 360 package (GOD / STFS)";
        if (what != null) {
            throw new XdvdfsException(Kind.COMPRESSED, "This file is " + what + ", not a plain .iso. Unpack or "
                    + "convert it to a plain Xbox 360 .iso first.");
        }
        if (ch.size() < DESCRIPTOR_OFFSET + SECTOR) {
            throw new XdvdfsException(Kind.NOT_XBOX_ISO, "Not an Xbox 360 ISO: the file is too small.");
        }
    }

    private static boolean magicAt(FileChannel ch, long at) throws IOException {
        if (at + MAGIC.length > ch.size()) return false;
        return java.util.Arrays.equals(readAt(ch, at, MAGIC.length), MAGIC);
    }

    static byte[] readAt(FileChannel ch, long pos, int len) throws IOException {
        ByteBuffer b = ByteBuffer.allocate(len);
        while (b.hasRemaining()) {
            int n = ch.read(b, pos + b.position());
            if (n <= 0) break;
        }
        byte[] out = new byte[b.position()];
        System.arraycopy(b.array(), 0, out, 0, out.length);
        return out;
    }

    /**
     * Reads one directory table. Entries form a binary tree: each holds the offsets (in 4-byte units) of its left and
     * right subtrees; the whole tree is walked (no reliance on its sort order).
     */
    public java.util.List<Entry> listDirectory(long sector, long size) throws IOException, XdvdfsException {
        if (size == 0) return new java.util.ArrayList<>();
        if (size > MAX_DIRECTORY_BYTES || partition + sector * SECTOR + size > ch.size()) {
            throw new XdvdfsException(Kind.DAMAGED, "A directory points outside the image (truncated or damaged ISO?).");
        }
        byte[] table = readAt(ch, partition + sector * SECTOR, (int) size);
        java.util.List<Entry> out = new java.util.ArrayList<>();
        if (table.length < 14) return out;
        ByteBuffer t = ByteBuffer.wrap(table).order(ByteOrder.LITTLE_ENDIAN);
        Set<Integer> seen = new HashSet<>();
        ArrayDeque<Integer> stack = new ArrayDeque<>();
        stack.push(0);
        while (!stack.isEmpty()) {
            int off = stack.pop();
            if (!seen.add(off) || off + 14 > table.length) continue;
            int left = t.getShort(off) & 0xFFFF;
            int right = t.getShort(off + 2) & 0xFFFF;
            if (left == 0xFFFF && right == 0xFFFF) continue;   // padding, not an entry
            long esector = t.getInt(off + 4) & 0xFFFFFFFFL;
            long esize = t.getInt(off + 8) & 0xFFFFFFFFL;
            int attrs = table[off + 12] & 0xFF;
            int nameLen = table[off + 13] & 0xFF;
            if (left != 0 && left != 0xFFFF) stack.push(left * 4);
            if (right != 0 && right != 0xFFFF) stack.push(right * 4);
            if (nameLen == 0 || off + 14 + nameLen > table.length) continue;
            String name = new String(table, off + 14, nameLen, StandardCharsets.ISO_8859_1);
            out.add(new Entry(name, esector, esize, (attrs & ATTR_DIRECTORY) != 0));
        }
        out.sort((a, b) -> a.name.compareToIgnoreCase(b.name));
        return out;
    }

    public java.util.List<Entry> listRoot() throws IOException, XdvdfsException {
        if (rootSize < 14) throw new XdvdfsException(Kind.DAMAGED, "The root directory is truncated.");
        return listDirectory(rootSector, rootSize);
    }

    /** Looks up a file name in the root directory, case-insensitively. */
    public Entry findInRoot(String wanted) throws IOException, XdvdfsException {
        for (Entry e : listRoot()) {
            if (e.isDirectory || !e.name.equalsIgnoreCase(wanted)) continue;
            if (offsetOf(e) + e.size > ch.size()) {
                throw new XdvdfsException(Kind.DAMAGED, e.name + " runs past the end of the image (truncated ISO?).");
            }
            return e;
        }
        throw new XdvdfsException(Kind.NOT_FOUND, wanted + " was not found in the disc's root directory.");
    }

    /** A file with its path from the root ("Asset/Engine.xxx"). */
    public static final class PathEntry {
        public final String path;
        public final Entry entry;
        PathEntry(String path, Entry entry) { this.path = path; this.entry = entry; }
    }

    /**
     * Every file under the directory dirPath ("" = root; case-insensitive, '/'-separated), subdirectories included,
     * whose name ends with suffix (case-insensitive). Ordered by path, case-insensitively, as a sorted glob would be
     * close to; the order does not change which containers are found, only which duplicate is kept (all are equal).
     * Returns null when dirPath does not exist.
     */
    public java.util.List<PathEntry> findFiles(String dirPath, String suffix) throws IOException, XdvdfsException {
        long sec = rootSector, sz = rootSize;
        String prefix = "";
        if (!dirPath.isEmpty()) {
            for (String part : dirPath.split("/")) {
                Entry hit = null;
                for (Entry e : listDirectory(sec, sz)) if (e.isDirectory && e.name.equalsIgnoreCase(part)) hit = e;
                if (hit == null) return null;
                sec = hit.sector; sz = hit.size;
                prefix += hit.name + "/";
            }
        }
        java.util.List<PathEntry> out = new java.util.ArrayList<>();
        walk(sec, sz, prefix, suffix.toLowerCase(java.util.Locale.ROOT), out, 0, new HashSet<>());
        out.sort((a, b) -> a.path.compareToIgnoreCase(b.path));
        return out;
    }

    private void walk(long sec, long sz, String prefix, String suffix, java.util.List<PathEntry> out, int depth,
                      Set<Long> visited) throws IOException, XdvdfsException {
        if (depth > 32 || !visited.add(sec)) return;       // damaged images: no loops
        for (Entry e : listDirectory(sec, sz)) {
            if (e.isDirectory) {
                walk(e.sector, e.size, prefix + e.name + "/", suffix, out, depth + 1, visited);
            } else if (e.name.toLowerCase(java.util.Locale.ROOT).endsWith(suffix)) {
                if (offsetOf(e) + e.size > ch.size()) {
                    throw new XdvdfsException(Kind.DAMAGED, prefix + e.name + " runs past the end of the image "
                            + "(truncated ISO?).");
                }
                out.add(new PathEntry(prefix + e.name, e));
            }
        }
    }

    /** Positional reads of one file of the image, for Ue3ShaderScan (files are contiguous in XDVDFS). */
    public Ue3ShaderScan.Source source(Entry e) {
        final long base = offsetOf(e), size = e.size;
        return new Ue3ShaderScan.Source() {
            @Override public long size() { return size; }
            @Override public void readFully(long pos, byte[] dst, int off, int len) throws IOException {
                ByteBuffer b = ByteBuffer.wrap(dst, off, len);
                while (b.hasRemaining()) {
                    int n = ch.read(b, base + pos + (b.position() - off));
                    if (n <= 0) throw new IOException("Unexpected end of image inside " + e.name);
                }
            }
        };
    }

    public Entry findDefaultXex() throws IOException, XdvdfsException { return findInRoot("default.xex"); }

    public long offsetOf(Entry e) { return partition + e.sector * SECTOR; }

    /** The first bytes of a file (for the "XEX2" check). */
    public byte[] head(Entry e, int n) throws IOException {
        return readAt(ch, offsetOf(e), (int) Math.min(n, e.size));
    }

    /** Copies the file with positional 1 MB reads. Returns the number of bytes written. */
    public long copy(Entry e, OutputStream out, Progress progress) throws IOException {
        ByteBuffer buf = ByteBuffer.allocate(COPY_BUFFER);
        long base = offsetOf(e);
        long done = 0;
        if (progress != null) progress.update(0, e.size);
        while (done < e.size) {
            buf.clear();
            buf.limit((int) Math.min(buf.capacity(), e.size - done));
            int n = ch.read(buf, base + done);
            if (n <= 0) throw new IOException("Unexpected end of image after " + done + " bytes of " + e.name);
            out.write(buf.array(), 0, n);
            done += n;
            if (progress != null) progress.update(done, e.size);
        }
        out.flush();
        return done;
    }

    public static boolean isXex2(byte[] head) {
        return head.length >= 4 && head[0] == 'X' && head[1] == 'E' && head[2] == 'X' && head[3] == '2';
    }
}
