// android-port (2026-11-28): read-only provider for the crash report file (files/logs/crash_report.txt), so Share can
// attach it (a file:// Uri is refused on Android 7+). Minimal stand-in for androidx FileProvider (no Gradle here):
// one fixed file, not exported, readable only through the per-share read grant.
package com.markita.mk9;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;

public class LogProvider extends ContentProvider {
    static final String AUTHORITY = "com.markita.mk9.logs";

    private File file() {
        String name = "crash_report.txt";
        return new File(CrashReport.logsDir(getContext()), name);
    }

    @Override public boolean onCreate() { return true; }

    @Override public String getType(Uri uri) { return "text/plain"; }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] args, String sort) {
        File f = file();
        String[] cols = { OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE };
        MatrixCursor c = new MatrixCursor(cols);
        c.addRow(new Object[] { "mk9_crash_report.txt", f.length() });
        return c;
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!"r".equals(mode)) throw new FileNotFoundException("read only");
        return ParcelFileDescriptor.open(file(), ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override public Uri insert(Uri uri, ContentValues values) { throw new UnsupportedOperationException(); }
    @Override public int delete(Uri uri, String s, String[] a) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri uri, ContentValues v, String s, String[] a) { throw new UnsupportedOperationException(); }
}
