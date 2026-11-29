// android-port (2026-11-28): read-only provider for the crash report files in files/logs, so Share can attach them
// (a file:// Uri is refused on Android 7+). Minimal stand-in for androidx FileProvider (no Gradle here): a fixed
// list of files, not exported, readable only through the per-share read grant.
// fix/play-crash (2026-11-29): also serves logs/mk9_logs.zip (Share sends the zip instead of a huge EXTRA_TEXT).
// The authority is <package>.logs, so the game app (com.markita.mk9) and the launch tester
// (com.markita.mk9.tester) can be installed side by side.
package com.markita.mk9;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;

public class LogProvider extends ContentProvider {
    static final String[] FILES = { CrashReport.ZIP_NAME, "crash_report.txt" };
    // tester vc11: plus every timestamped export zip (CrashReport.isZipName: mk9_logs_<yyyyMMdd_HHmmss>.zip, no path).

    static String authority(Context c) { return c.getPackageName() + ".logs"; }

    static Uri uri(Context c, String name) { return Uri.parse("content://" + authority(c) + "/" + name); }

    /** Only the listed names, never a path: nothing else in the app's storage is reachable. */
    private File file(Uri uri) throws FileNotFoundException {
        String name = uri.getLastPathSegment();
        if (CrashReport.isZipName(name)) return new File(CrashReport.logsDir(getContext()), name);
        for (String n : FILES) {
            if (n.equals(name)) return new File(CrashReport.logsDir(getContext()), n);
        }
        throw new FileNotFoundException(String.valueOf(uri));
    }

    @Override public boolean onCreate() { return true; }

    @Override public String getType(Uri uri) {
        String n = uri.getLastPathSegment();
        return n != null && n.endsWith(".zip") ? "application/zip" : "text/plain";
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] args, String sort) {
        File f;
        try { f = file(uri); } catch (FileNotFoundException e) { return null; }
        String[] cols = { OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE };
        MatrixCursor c = new MatrixCursor(cols);
        String shown = f.getName().endsWith(".zip") ? f.getName() : "mk9_crash_report.txt";
        c.addRow(new Object[] { shown, f.length() });
        return c;
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!"r".equals(mode)) throw new FileNotFoundException("read only");
        return ParcelFileDescriptor.open(file(uri), ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override public Uri insert(Uri uri, ContentValues values) { throw new UnsupportedOperationException(); }
    @Override public int delete(Uri uri, String s, String[] a) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri uri, ContentValues v, String s, String[] a) { throw new UnsupportedOperationException(); }
}
