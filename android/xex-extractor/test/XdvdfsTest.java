// xex-extractor (2026-11-28): host-JVM test of Xdvdfs on synthetic images from tools/make_test_iso.py (no game data).
// java XdvdfsTest <image> <expect: ok|NOT_FOUND|NOT_XBOX_ISO|COMPRESSED> [expected default.xex bytes file]
import com.markita.mk9.extractor.Xdvdfs;
import java.io.ByteArrayOutputStream;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.nio.file.StandardOpenOption;

public class XdvdfsTest {
    public static void main(String[] a) throws Exception {
        String expect = a[1];
        try (FileChannel ch = FileChannel.open(Paths.get(a[0]), StandardOpenOption.READ)) {
            Xdvdfs fs = Xdvdfs.open(ch);
            Xdvdfs.Entry e = fs.findDefaultXex();
            if (!expect.equals("ok")) throw new AssertionError("expected " + expect + ", found " + e.name);
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            long n = fs.copy(e, out, null);
            byte[] want = Files.readAllBytes(Paths.get(a[2]));
            if (n != want.length || !java.util.Arrays.equals(out.toByteArray(), want))
                throw new AssertionError("copied bytes differ: " + n + " vs " + want.length);
            if (!Xdvdfs.isXex2(fs.head(e, 4))) throw new AssertionError("no XEX2 magic");
            System.out.println("OK " + a[0] + ": " + e.name + " " + n + " bytes, partition 0x" + Long.toHexString(fs.partition));
        } catch (Xdvdfs.XdvdfsException x) {
            if (!x.kind.name().equals(expect)) throw new AssertionError("expected " + expect + ", got " + x.kind + ": " + x.getMessage());
            System.out.println("OK " + a[0] + ": " + x.kind + " (" + x.getMessage() + ")");
        }
    }
}
