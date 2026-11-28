// xex-extractor (2026-11-28): host-JVM checks of the shader scanner (no game data).
//   java ShaderScanTest unit
//       LZO1X and container-scan unit tests on hand-made streams.
//   java ShaderScanTest iso <image> <out mk9_shaders.bin> <window bytes, 0 = default>
//       ShaderExtract over a synthetic image (make_ue3_test_iso.py); prints the scanner's summary line.
import com.markita.mk9.extractor.ShaderExtract;
import com.markita.mk9.extractor.Ue3ShaderScan;
import com.markita.mk9.extractor.Xdvdfs;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.channels.FileChannel;
import java.nio.file.Paths;
import java.nio.file.StandardOpenOption;
import java.util.Arrays;

public class ShaderScanTest {
    static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
        System.out.println("ok - " + what);
    }

    static Ue3ShaderScan.Source mem(byte[] d) {
        return new Ue3ShaderScan.Source() {
            public long size() { return d.length; }
            public void readFully(long pos, byte[] dst, int off, int len) { System.arraycopy(d, (int) pos, dst, off, len); }
        };
    }

    static byte[] container(int magicLow, int virt, int phys, int seed) {
        byte[] b = new byte[virt + phys];
        for (int i = 12; i < b.length; ++i) b[i] = (byte) (i * 7 + seed);
        put(b, 0, 0x102A1100 | magicLow); put(b, 4, virt); put(b, 8, phys);
        return b;
    }

    static void put(byte[] b, int o, int v) {
        b[o] = (byte) (v >>> 24); b[o + 1] = (byte) (v >>> 16); b[o + 2] = (byte) (v >>> 8); b[o + 3] = (byte) v;
    }

    /** A valid LZO1X stream of literals only: first-byte literal run, then the end marker (0x11 0 0). */
    static byte[] lzoLiterals(byte[] lit) {
        byte[] s = new byte[1 + lit.length + 3];
        s[0] = (byte) (17 + lit.length);              // lengths 4..238
        System.arraycopy(lit, 0, s, 1, lit.length);
        s[1 + lit.length] = 0x11;
        return s;
    }

    static void unit() throws IOException {
        // LZO: literal-only stream, exact output size required.
        byte[] lit = "hello, xenos shader world".getBytes();
        byte[] out = new byte[lit.length];
        check(Ue3ShaderScan.Lzo1x.decompress(lzoLiterals(lit), 0, lzoLiterals(lit).length, out, 0, out.length)
                && Arrays.equals(out, lit), "lzo: literal run + end marker");
        check(!Ue3ShaderScan.Lzo1x.decompress(lzoLiterals(lit), 0, lzoLiterals(lit).length, new byte[lit.length + 1], 0,
                lit.length + 1), "lzo: output shorter than declared is an error");
        byte[] s = lzoLiterals(lit);
        check(!Ue3ShaderScan.Lzo1x.decompress(s, 0, s.length - 2, out, 0, out.length), "lzo: truncated input is an error");
        check(!Ue3ShaderScan.Lzo1x.decompress(s, 0, s.length, new byte[4], 0, 4), "lzo: output overrun is an error");
        // A back-reference before the block start must fail: 4 literals, then an M2 match reaching 9 bytes back.
        byte[] back = { (byte) (17 + 4), 'a', 'b', 'c', 'd', (byte) ((1 << 5) | (0 << 2) | 0) , 2, 0x11, 0, 0 };
        check(!Ue3ShaderScan.Lzo1x.decompress(back, 0, back.length, new byte[64], 0, 64), "lzo: reference before the block");
        // An M1-style overlapping copy inside the block: "abcd" + copy(distance 1..) via M2 (t>=64) length 3 dist 1.
        // t = 0x40 | (dist-1 & 7) << 2 ; next byte = (dist-1) >> 3; length = (t >> 5) - 1 + 2 = 3 for t in 64..95.
        byte[] ov = { (byte) (17 + 4), 'a', 'b', 'c', 'd', (byte) (0x40 | (0 << 2)), 0, 0x11, 0, 0 };
        byte[] o2 = new byte[7];
        check(Ue3ShaderScan.Lzo1x.decompress(ov, 0, ov.length, o2, 0, 7) && new String(o2).equals("abcdddd"),
                "lzo: overlapping match");

        // Container scan on an uncompressed package (raw path): valid, duplicate, bad sizes, cut off at the end.
        byte[] a = container(1, 40, 100, 1), b = container(0, 24, 1, 2), bad = container(0, 23, 50, 3);
        byte[] pkg = new byte[5000];
        System.arraycopy(a, 0, pkg, 10, a.length);
        System.arraycopy(b, 0, pkg, 1000, b.length);
        System.arraycopy(a, 0, pkg, 2000, a.length);         // duplicate
        System.arraycopy(bad, 0, pkg, 3000, bad.length);
        byte[] cut = container(0, 100, 100, 4);
        System.arraycopy(cut, 0, pkg, 4900, 100);            // runs past the end
        byte[] exact = container(1, 30, 20, 5);
        System.arraycopy(exact, 0, pkg, 5000 - 50 - 200, 50); // fits
        for (int w : new int[] { 64, 100, 4096, 1 << 20 }) {
            Ue3ShaderScan sc = new Ue3ShaderScan(w);
            Ue3ShaderScan.Collect c = new Ue3ShaderScan.Collect();
            sc.scanPackage(mem(pkg), c, null);
            check(sc.found == 4 && sc.distinct() == 3 && sc.chunks == 0
                    && c.names.get(0).equals(Ue3ShaderScan.fileName(true, Ue3ShaderScan.fnv64(a, 0, a.length)))
                    && Arrays.equals(c.data.get(1), b), "raw scan, window " + w + ": " + sc.summary() + " " + c.names);
        }
        // FNV-1a 64 reference values.
        check(Ue3ShaderScan.fnv64(new byte[0], 0, 0) == 1469598103934665603L, "fnv64 of nothing: ue3_shader_scan's basis");
        check(Ue3ShaderScan.fnv64("a".getBytes(), 0, 1) == 0x44bd8ad473cd9906L, "fnv64(\"a\") as ue3_shader_scan computes it");
        // Two chunks of literal-only LZO (MK9 header, then Mass Effect's), a container across the chunk boundary.
        byte[] plainA = new byte[200], plainB = new byte[200];
        byte[] cc = container(1, 24, 150, 6);
        System.arraycopy(cc, 0, plainA, 150, 50);
        System.arraycopy(cc, 50, plainB, 0, cc.length - 50);
        byte[] c1 = chunkOf(plainA, Ue3ShaderScan.MK9_BLOCK), c2 = chunkOf(plainB, Ue3ShaderScan.TAG);
        byte[] pk = new byte[100 + c1.length + c2.length + 300];
        System.arraycopy(c1, 0, pk, 100, c1.length);
        System.arraycopy(c2, 0, pk, 100 + c1.length, c2.length);
        byte[] rawJunk = container(0, 30, 30, 7);
        System.arraycopy(rawJunk, 0, pk, 10, 60);           // raw: ignored, the package has a chunk
        for (int w : new int[] { 64, 4096 }) {
            Ue3ShaderScan sc = new Ue3ShaderScan(w);
            Ue3ShaderScan.Collect c = new Ue3ShaderScan.Collect();
            sc.scanPackage(mem(pk), c, null);
            check(sc.chunks == 2 && sc.badBlocks == 0 && sc.found == 1 && Arrays.equals(c.data.get(0), cc),
                    "chunk scan, window " + w + ": " + sc.summary());
        }
    }

    static byte[] chunkOf(byte[] plain, int second) {
        byte[] l = lzoLiterals(plain);
        byte[] c = new byte[24 + l.length];
        put(c, 0, Ue3ShaderScan.TAG); put(c, 4, second); put(c, 8, l.length); put(c, 12, plain.length);
        put(c, 16, l.length); put(c, 20, plain.length);
        System.arraycopy(l, 0, c, 24, l.length);
        return c;
    }

    public static void main(String[] a) throws Exception {
        if (a[0].equals("unit")) { unit(); System.out.println("ShaderScanTest unit: all OK"); return; }
        try (FileChannel ch = FileChannel.open(Paths.get(a[1]), StandardOpenOption.READ);
             OutputStream out = new FileOutputStream(a[2])) {
            Xdvdfs fs = Xdvdfs.open(ch);
            ShaderExtract.Result r = ShaderExtract.run(fs, out, null, "test", Integer.parseInt(a[3]));
            System.out.println(r.scan.summary() + ", " + r.packages + " package files in " + r.folder
                    + ", read " + r.scan.bytesRead + " of " + r.packageBytes + " bytes");
        }
    }
}
