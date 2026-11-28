// android-port (2026-11-28): the game module, libmk9game.so (docs/android-game-module.md).
//
// The APK holds no game code. The player builds libmk9game.so from their own default.xex on their own machine
// (tools/build_game_module.sh) and imports it here: the file is copied into the app's private files folder
// (files/game/libmk9game.so), checked, and made read-only (Android 14+ wants dynamically loaded code read-only; the
// SELinux policy lets an app map its own data files executable, only exec() of them is refused since API 29).
// libmain.so dlopens it at start (src/android_game/mk9_game_loader.cpp), which repeats the checks precisely.
//
// The checks here are byte-level, without loading the library: an arm64 ELF shared object, the C ABI's entry symbol,
// this APK's ABI id, and the SHA-256 of the player's default.xex, all of which the module carries as strings.
package com.markita.mk9;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

final class GameModule {
    static final String FILE_NAME = "libmk9game.so";
    static final String ENTRY = "mk9game_get_module";
    private static final int EM_AARCH64 = 183;
    // Intent extras from the launcher to MK9Activity, which turns them into MK9_GAME_MODULE / MK9_GAME_XEX_SHA256.
    static final String EXTRA_MODULE = "com.markita.mk9.GAME_MODULE";
    static final String EXTRA_XEX_SHA256 = "com.markita.mk9.XEX_SHA256";

    private GameModule() {}

    static File moduleFile(File filesDir) {
        return new File(new File(filesDir, "game"), FILE_NAME);
    }

    /** What check() found. ok = Play may start the game with this module. */
    static final class Status {
        boolean present;
        boolean ok;
        final List<String> problems = new ArrayList<>();
        String xexSha256;   // of game_root/default.xex, for the native loader's own check

        String describe() {
            if (!present) return "No game module yet. Build libmk9game.so from your own disc and import it.";
            if (ok) return "Game module ready.";
            return "Game module: " + String.join(" ", problems);
        }
    }

    /** Copies `in` to files/game/libmk9game.so after checking it. Returns the problems found (empty = installed). */
    static List<String> install(InputStream in, File filesDir, String abiId, File xex) throws IOException {
        File dir = new File(filesDir, "game");
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
        File tmp = new File(dir, FILE_NAME + ".part");
        tmp.delete();
        try (OutputStream out = new FileOutputStream(tmp)) {
            byte[] buf = new byte[1 << 20];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            out.flush();
        }
        List<String> problems = checkFile(tmp, abiId, xex == null ? null : sha256(xex));
        if (!problems.isEmpty()) {
            tmp.delete();
            return problems;
        }
        File dest = new File(dir, FILE_NAME);
        if (dest.exists()) {
            dest.setWritable(true, true);
            if (!dest.delete()) throw new IOException("cannot replace " + dest);
        }
        if (!tmp.renameTo(dest)) throw new IOException("cannot rename " + tmp);
        dest.setReadOnly();
        return problems;
    }

    static Status check(File filesDir, String abiId, File xex) {
        Status s = new Status();
        File f = moduleFile(filesDir);
        s.present = f.isFile();
        try {
            s.xexSha256 = xex != null && xex.isFile() ? sha256(xex) : null;
        } catch (IOException e) {
            s.problems.add("default.xex cannot be read (" + e.getMessage() + ").");
        }
        if (!s.present) return s;
        if (f.canWrite()) f.setReadOnly();
        try {
            s.problems.addAll(checkFile(f, abiId, s.xexSha256));
        } catch (IOException e) {
            s.problems.add("cannot be read (" + e.getMessage() + ").");
        }
        s.ok = s.problems.isEmpty();
        return s;
    }

    static List<String> checkFile(File f, String abiId, String xexSha256) throws IOException {
        List<String> problems = new ArrayList<>();
        try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
            byte[] h = new byte[64];
            if (r.length() < 64) {
                problems.add("not an ELF file.");
                return problems;
            }
            r.readFully(h);
            boolean elf = h[0] == 0x7F && h[1] == 'E' && h[2] == 'L' && h[3] == 'F';
            int type = (h[16] & 0xFF) | (h[17] & 0xFF) << 8;
            int machine = (h[18] & 0xFF) | (h[19] & 0xFF) << 8;
            if (!elf || h[4] != 2 || h[5] != 1 || type != 3 || machine != EM_AARCH64) {
                problems.add("not an arm64 (aarch64) shared library.");
                return problems;
            }
        }
        List<byte[]> needles = new ArrayList<>();
        needles.add(ENTRY.getBytes(StandardCharsets.US_ASCII));
        if (abiId != null && !abiId.isEmpty()) needles.add(abiId.getBytes(StandardCharsets.US_ASCII));
        if (xexSha256 != null) needles.add(xexSha256.getBytes(StandardCharsets.US_ASCII));
        boolean[] found = contains(f, needles);
        if (!found[0]) problems.add("has no " + ENTRY + " (not a game module).");
        int i = 1;
        if (abiId != null && !abiId.isEmpty()) {
            if (!found[i]) problems.add("was built for another version of this app (ABI id " + shortId(abiId)
                    + " not found): rebuild it from the same mk9-port commit as this APK.");
            i++;
        }
        if (xexSha256 != null && !found[i]) {
            problems.add("was built from another default.xex than the one in your game files: rebuild it.");
        }
        return problems;
    }

    private static String shortId(String id) {
        return id.length() > 12 ? id.substring(0, 12) : id;
    }

    /** Whether each needle occurs in the file (streamed, overlapping windows). */
    static boolean[] contains(File f, List<byte[]> needles) throws IOException {
        boolean[] found = new boolean[needles.size()];
        int maxLen = 1;
        for (byte[] n : needles) maxLen = Math.max(maxLen, n.length);
        byte[] buf = new byte[(1 << 20) + maxLen];
        int carry = 0;
        try (InputStream in = new FileInputStream(f)) {
            int n;
            while ((n = in.read(buf, carry, buf.length - carry)) > 0) {
                int len = carry + n;
                for (int k = 0; k < needles.size(); k++) {
                    if (!found[k] && indexOf(buf, len, needles.get(k)) >= 0) found[k] = true;
                }
                carry = Math.min(maxLen - 1, len);
                System.arraycopy(buf, len - carry, buf, 0, carry);
            }
        }
        return found;
    }

    private static int indexOf(byte[] hay, int len, byte[] needle) {
        outer:
        for (int i = 0; i + needle.length <= len; i++) {
            for (int j = 0; j < needle.length; j++) {
                if (hay[i + j] != needle[j]) continue outer;
            }
            return i;
        }
        return -1;
    }

    static String sha256(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] buf = new byte[1 << 20];
            int n;
            while ((n = in.read(buf)) > 0) md.update(buf, 0, n);
            StringBuilder sb = new StringBuilder();
            for (byte b : md.digest()) sb.append(String.format(Locale.ROOT, "%02x", b));
            return sb.toString();
        } catch (NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
    }
}
