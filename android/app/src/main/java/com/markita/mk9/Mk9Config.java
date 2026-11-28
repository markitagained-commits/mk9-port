// android-port (2026-11-28): reads and edits the player's mk9.toml (files/mk9.toml) line by line, keeping its comments.
// A key set here is written as "key = value" in place of its line (or a commented "# key = ..." example), else
// appended; "unset" comments the line out so the quality preset fills that key again (mk9_android_presets.cpp: keys
// set in mk9.toml win over the preset). Missing file: the template (assets/mk9_android.toml = app/mk9_android.toml,
// the same text the game would write on first start) is written first.
package com.markita.mk9;

import android.content.Context;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

final class Mk9Config {
    private final File file;
    private final List<String> lines = new ArrayList<>();

    Mk9Config(Context context) {
        file = new File(context.getExternalFilesDir(null), "mk9.toml");
        String text = null;
        try {
            if (file.isFile()) {
                text = readAll(new FileInputStream(file));
            } else {
                text = readAll(context.getAssets().open("mk9_android.toml"));
            }
        } catch (IOException e) {
            text = "";
        }
        lines.addAll(Arrays.asList(text.split("\n", -1)));
    }

    private static String readAll(InputStream in) throws IOException {
        try (InputStream s = in) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int n;
            while ((n = s.read(buf)) > 0) out.write(buf, 0, n);
            return out.toString("UTF-8");
        }
    }

    private static String keyOf(String line, boolean allowComment) {
        String t = line.trim();
        if (allowComment && t.startsWith("#")) t = t.substring(1).trim();
        int eq = t.indexOf('=');
        if (eq <= 0 || t.startsWith("[") || t.startsWith("#")) return null;
        String k = t.substring(0, eq).trim();
        return k.matches("[A-Za-z0-9_]+") ? k : null;
    }

    /** The value as written (strings without quotes), or null when the key is not set. */
    String get(String key) {
        for (String line : lines) {
            if (key.equals(keyOf(line, false))) {
                String v = line.substring(line.indexOf('=') + 1);
                int hash = v.indexOf(" #");
                if (hash >= 0 && !v.trim().startsWith("\"")) v = v.substring(0, hash);
                v = v.trim();
                if (v.length() >= 2 && v.startsWith("\"")) {
                    int end = v.indexOf('"', 1);
                    v = end > 0 ? v.substring(1, end) : v.substring(1);
                }
                return v;
            }
        }
        return null;
    }

    /** value: a TOML literal (30, true, "720p"); null comments the key out. */
    void set(String key, String value) {
        int active = -1, example = -1;
        for (int i = 0; i < lines.size(); i++) {
            if (key.equals(keyOf(lines.get(i), false))) { active = i; break; }
            if (example < 0 && key.equals(keyOf(lines.get(i), true))) example = i;
        }
        if (value == null) {
            if (active >= 0) lines.set(active, "# " + lines.get(active).trim());
            return;
        }
        String line = key + " = " + value;
        if (active >= 0) lines.set(active, line);
        else if (example >= 0) lines.add(example + 1, line);
        else {
            if (!lines.isEmpty() && lines.get(lines.size() - 1).isEmpty()) lines.add(lines.size() - 1, line);
            else lines.add(line);
        }
    }

    void save() throws IOException {
        File tmp = new File(file.getPath() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write(String.join("\n", lines).getBytes(StandardCharsets.UTF_8));
            out.getFD().sync();
        }
        if (!tmp.renameTo(file)) throw new IOException("cannot replace mk9.toml");
    }

    static String quote(String s) { return "\"" + s + "\""; }
}
