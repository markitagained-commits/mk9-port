// fix/play-crash (2026-11-28): where the game files are, remembered across launches.
// The game reads game_root from its own files folder (sdk/src/ui/windowed_app_main_sdl.cpp sets the working directory
// to Android/data/<package>/files; the game opens game_root/ under it), so that path is checked first on every launch.
// Then the old app's folder (Android/data/com.markita.mk9/files/game_root, for the side-by-side tester; Android 11+
// usually blocks reading another app's folder, so this is only used when it is really readable), then a folder the
// player picked with the system picker (SAF tree, persisted permission, copied into game_root by SetupActivity since
// native code cannot open content:// URIs). No all-files access.
package com.markita.mk9;

import android.content.Context;
import android.content.SharedPreferences;
import android.content.UriPermission;
import android.net.Uri;

import java.io.File;

final class GameFiles {
    private GameFiles() {}
    static final String PREFS = "mk9_game_files";
    static final String OLD_APP_ROOT = "/storage/emulated/0/Android/data/com.markita.mk9/files/game_root";

    static File ownRoot(Context c) { return new File(c.getExternalFilesDir(null), "game_root"); }

    static boolean hasXex(File root) {
        return new File(root, "default.xex").isFile() || new File(root, "Default.xex").isFile();
    }

    /** The old app's game_root when this is another package (the tester) and the folder is readable. */
    static File oldAppRoot(Context c) {
        if ("com.markita.mk9".equals(c.getPackageName())) return null;
        File f = new File(OLD_APP_ROOT);
        try { return f.canRead() && hasXex(f) ? f : null; } catch (SecurityException e) { return null; }
    }

    /** A SAF tree the player picked earlier whose read permission is still held, or null. */
    static Uri savedTree(Context c) {
        String s = c.getSharedPreferences(SetupActivity.PREFS, Context.MODE_PRIVATE).getString("source", null);
        boolean folder = c.getSharedPreferences(SetupActivity.PREFS, Context.MODE_PRIVATE).getBoolean("folder", false);
        if (s == null || !folder) return null;
        Uri u = Uri.parse(s);
        for (UriPermission p : c.getContentResolver().getPersistedUriPermissions()) {
            if (p.getUri().equals(u) && p.isReadPermission()) return u;
        }
        return null;
    }

    /** Records which location is in use (prefs + stage log). */
    static void remember(Context c, String kind, String where) {
        SharedPreferences p = c.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        p.edit().putString("kind", kind).putString("path", where).putLong("at", System.currentTimeMillis()).apply();
        Guard.stage(c, "iso_check", "game files: " + kind + " " + where);
    }

    static String describe(Context c) {
        SharedPreferences p = c.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        File own = ownRoot(c);
        return own.getPath() + (hasXex(own) ? " (default.xex present)" : " (no default.xex)")
                + "; last used: " + p.getString("kind", "?") + " " + p.getString("path", "");
    }
}
