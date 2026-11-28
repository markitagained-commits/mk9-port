// android-port (2026-11-28): entry for CI's host test (android/test/IsoImageTest.java): IsoImage and XexInfo are
// package-private. Not used by the app.
package com.markita.mk9;

import java.io.RandomAccessFile;
import java.nio.channels.FileChannel;
import java.util.List;

public final class TestAccess {
    private TestAccess() {}

    public static void run(String isoPath) throws Exception {
        try (RandomAccessFile raf = new RandomAccessFile(isoPath, "r"); FileChannel ch = raf.getChannel()) {
            IsoImage iso = IsoImage.open(ch);
            check(iso.base == 0x0FD90000L, "XGD2 base, got " + Long.toHexString(iso.base));
            List<IsoImage.Entry> entries = iso.walk();
            String[] want = { "Asset", "Asset/BGND_Test.xxx", "Asset/Sub", "Asset/Sub/Deep.bin", "default.xex",
                    "Movies", "Movies/Intro.bik" };
            check(entries.size() == want.length, "entry count " + entries.size());
            IsoImage.Entry xex = null, test = null;
            for (IsoImage.Entry e : entries) {
                boolean found = false;
                for (String w : want) found |= w.equals(e.path);
                check(found, "unexpected entry " + e.path);
                if (e.path.equals("default.xex")) xex = e;
                if (e.path.equals("Asset/BGND_Test.xxx")) test = e;
            }
            XexInfo info = XexInfo.parse(iso.read(iso.offsetOf(xex), (int) xex.size));
            check(info != null && info.titleId == SetupActivity.TITLE_ID, "title id");
            check(info.version == SetupActivity.XEX_VERSION && info.versionText().equals("0.0.0.8"), "version");
            check(test.size == 3 * 2048 + 123, "size");
            byte[] buf = new byte[(int) test.size];
            int got = 0;
            while (got < buf.length) got += readSome(iso, test, got, buf);
            for (int i = 0; i < buf.length; i++) check((buf[i] & 0xFF) == ((i * 31 + 1) & 0xFF), "byte " + i);
            boolean refused = false;
            try { IsoImage.checkSafeName("Asset/../../x"); } catch (SetupActivity.SetupError e) { refused = true; }
            check(refused, "unsafe name accepted");
        }
    }

    private static int readSome(IsoImage iso, IsoImage.Entry e, int at, byte[] dst) throws Exception {
        byte[] chunk = new byte[Math.min(1000, dst.length - at)];
        int n = iso.readInto(iso.offsetOf(e) + at, chunk, chunk.length);
        System.arraycopy(chunk, 0, dst, at, n);
        return n;
    }

    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }
}
