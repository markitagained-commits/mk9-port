// android-port (2026-11-28): an Xbox 360 disc image's game partition (XDVDFS), read with positional reads so nothing
// but the directory tables is held in memory. Port of tools/extract_iso.py's find_partition / read_volume_descriptor /
// walk / _safe_destination.
package com.markita.mk9;

import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

final class IsoImage {
    static final int SECTOR = 2048;
    static final byte[] MAGIC = "MICROSOFT*XBOX*MEDIA".getBytes(StandardCharsets.US_ASCII);
    static final int ATTR_DIRECTORY = 0x10;
    static final int MAX_DIRECTORY_BYTES = 256 << 20;
    // Game partition offsets by disc type; the volume descriptor is 32 sectors further. XGD2 first: MK9 is XGD2.
    static final long[] KNOWN_BASES = { 0x0FD90000L, 0x00000000L, 0x02080000L, 0x18300000L };

    static final class Entry {
        final String path;
        final long sector;
        final long size;
        final boolean isDir;
        Entry(String path, long sector, long size, boolean isDir) {
            this.path = path; this.sector = sector; this.size = size; this.isDir = isDir;
        }
    }

    private final FileChannel ch;
    final long base;
    private final long rootSector;
    private final long rootSize;

    private IsoImage(FileChannel ch, long base, long rootSector, long rootSize) {
        this.ch = ch; this.base = base; this.rootSector = rootSector; this.rootSize = rootSize;
    }

    static IsoImage open(FileChannel ch) throws IOException, SetupActivity.SetupError {
        rejectContainers(ch);
        long base = -1;
        for (long b : KNOWN_BASES) {
            if (magicAt(ch, b)) { base = b; break; }
        }
        if (base < 0) base = scan(ch);
        if (base < 0) {
            throw new SetupActivity.SetupError("No Xbox 360 file system (XDVDFS) was found in this file. Is it an "
                    + "Xbox 360 disc image (.iso)? Compressed or container formats (CCI, CISO, GOD, ZAR) must be "
                    + "converted to a plain .iso first.");
        }
        byte[] vd = readAt(ch, base + 32L * SECTOR, SECTOR);
        if (vd.length < SECTOR) throw new SetupActivity.SetupError("The image ends inside its volume descriptor.");
        ByteBuffer bb = ByteBuffer.wrap(vd).order(ByteOrder.LITTLE_ENDIAN);
        long rootSector = bb.getInt(0x14) & 0xFFFFFFFFL;
        long rootSize = bb.getInt(0x18) & 0xFFFFFFFFL;
        return new IsoImage(ch, base, rootSector, rootSize);
    }

    /** Formats with their own header at offset 0 that are not plain images. */
    private static void rejectContainers(FileChannel ch) throws IOException, SetupActivity.SetupError {
        byte[] h = readAt(ch, 0, 4);
        String m = h.length == 4 ? new String(h, StandardCharsets.ISO_8859_1) : "";
        String what = null;
        if (m.equals("CCIM")) what = "a compressed CCI image";
        else if (m.equals("CISO")) what = "a compressed CISO image";
        else if (m.equals("LIVE") || m.equals("PIRS") || m.equals("CON ")) what = "an Xbox 360 package (GOD / STFS)";
        else if (m.equals("ZARC") || m.equals("ZARF")) what = "a ZAR archive";
        if (what != null) {
            throw new SetupActivity.SetupError("This file is " + what + ", not a plain .iso. Convert it to an "
                    + ".iso on a PC first (for example with extract-xiso or Xbox Backup Creator).");
        }
        if (ch.size() < 64L * SECTOR) throw new SetupActivity.SetupError("This file is too small to be a disc image.");
    }

    private static boolean magicAt(FileChannel ch, long base) throws IOException {
        long at = base + 32L * SECTOR;
        if (at + MAGIC.length > ch.size()) return false;
        byte[] b = readAt(ch, at, MAGIC.length);
        return java.util.Arrays.equals(b, MAGIC);
    }

    /** Not one of the known layouts: the first gigabyte, sector by sector (as extract_iso.py's scan). */
    private static long scan(FileChannel ch) throws IOException {
        long limit = Math.min(ch.size(), 1L << 30);
        ByteBuffer buf = ByteBuffer.allocate(4 << 20);
        for (long pos = 0; pos < limit; pos += buf.capacity()) {
            buf.clear();
            int n = ch.read(buf, pos);
            if (n <= 0) break;
            byte[] a = buf.array();
            for (int off = 0; off + MAGIC.length <= n; off += SECTOR) {
                boolean hit = true;
                for (int i = 0; i < MAGIC.length; i++) {
                    if (a[off + i] != MAGIC[i]) { hit = false; break; }
                }
                long abs = pos + off;
                if (hit && abs >= 32L * SECTOR && magicAt(ch, abs - 32L * SECTOR)) return abs - 32L * SECTOR;
            }
        }
        return -1;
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

    byte[] read(long pos, int len) throws IOException { return readAt(ch, pos, len); }

    int readInto(long pos, byte[] buf, int len) throws IOException {
        return ch.read(ByteBuffer.wrap(buf, 0, len), pos);
    }

    long offsetOf(Entry e) { return base + e.sector * SECTOR; }

    /** Every file and directory, depth first, names in the disc's case. */
    List<Entry> walk() throws IOException, SetupActivity.SetupError {
        List<Entry> out = new ArrayList<>();
        walk(rootSector, rootSize, "", out, new HashSet<>(), 0);
        if (out.isEmpty()) throw new SetupActivity.SetupError("The disc's file system is empty. Damaged image?");
        return out;
    }

    private void walk(long sector, long size, String prefix, List<Entry> out, Set<Long> seenTables, int depth)
            throws IOException, SetupActivity.SetupError {
        if (size == 0 || size > MAX_DIRECTORY_BYTES || depth > 32 || !seenTables.add(sector)) return;
        byte[] table = readAt(ch, base + sector * SECTOR, (int) size);
        ByteBuffer t = ByteBuffer.wrap(table).order(ByteOrder.LITTLE_ENDIAN);
        List<Entry> here = new ArrayList<>();
        Set<Integer> seen = new HashSet<>();
        ArrayDeque<Integer> stack = new ArrayDeque<>();
        stack.push(0);
        while (!stack.isEmpty()) {
            int off = stack.pop();
            if (!seen.add(off) || off + 14 > table.length) continue;
            int left = t.getShort(off) & 0xFFFF;
            int right = t.getShort(off + 2) & 0xFFFF;
            long sec = t.getInt(off + 4) & 0xFFFFFFFFL;
            long sz = t.getInt(off + 8) & 0xFFFFFFFFL;
            int attrs = table[off + 12] & 0xFF;
            int nameLen = table[off + 13] & 0xFF;
            for (int child : new int[] { left, right }) {
                if (child != 0 && child != 0xFFFF) stack.push(child * 4);
            }
            if (nameLen == 0 || off + 14 + nameLen > table.length) continue;
            String name = new String(table, off + 14, nameLen, StandardCharsets.ISO_8859_1);
            String path = prefix.isEmpty() ? name : prefix + "/" + name;
            checkSafeName(path);
            here.add(new Entry(path, sec, sz, (attrs & ATTR_DIRECTORY) != 0));
        }
        Collections.sort(here, (a, b) -> a.path.toLowerCase(Locale.ROOT).compareTo(b.path.toLowerCase(Locale.ROOT)));
        for (Entry e : here) {
            out.add(e);
            if (e.isDir) walk(e.sector, e.size, e.path, out, seenTables, depth + 1);
        }
    }

    /** Refuses names that would leave game_root. */
    static void checkSafeName(String relPath) throws SetupActivity.SetupError {
        for (String p : relPath.split("/", -1)) {
            if (p.isEmpty() || p.equals(".") || p.equals("..") || p.contains("\\") || p.contains(":")
                    || p.indexOf('\0') >= 0) {
                throw new SetupActivity.SetupError("Unsafe file name in the source: " + relPath);
            }
        }
    }

    static File destination(File root, String relPath) throws SetupActivity.SetupError, IOException {
        checkSafeName(relPath);
        File dest = new File(root, relPath);
        String r = root.getCanonicalPath() + File.separator;
        if (!dest.getCanonicalPath().startsWith(r)) throw new SetupActivity.SetupError("Unsafe file name: " + relPath);
        return dest;
    }
}
