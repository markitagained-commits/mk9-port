// xex-extractor (2026-11-28): one screen. "Pick ISO" (SAF), then default.xex is copied out of the image to
// Downloads/default.xex (MediaStore on API 29+, the public Downloads folder on 26-28).
package com.markita.mk9.extractor;

import android.Manifest;
import android.app.Activity;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.provider.MediaStore;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.OutputStream;
import java.nio.channels.FileChannel;
import java.util.Locale;

public class MainActivity extends Activity {
    private static final int REQ_PICK = 1;
    private static final int REQ_PERM = 2;

    private Button pick;
    private ProgressBar bar;
    private TextView status;
    private Uri pendingIso;
    private volatile boolean busy;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        int pad = (int) (24 * getResources().getDisplayMetrics().density);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER_HORIZONTAL);
        root.setPadding(pad, pad * 2, pad, pad);

        TextView title = new TextView(this);
        title.setText("MK9 XEX Extractor");
        title.setTextSize(22);
        title.setGravity(Gravity.CENTER);
        root.addView(title);

        TextView hint = new TextView(this);
        hint.setText("Pick your Xbox 360 .iso. default.xex is copied to Downloads/default.xex.");
        hint.setGravity(Gravity.CENTER);
        hint.setPadding(0, pad / 2, 0, pad);
        root.addView(hint);

        pick = new Button(this);
        pick.setText("Pick ISO");
        pick.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            startActivityForResult(i, REQ_PICK);
        });
        root.addView(pick, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));

        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        bar.setPadding(0, pad, 0, pad / 2);
        root.addView(bar, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));

        status = new TextView(this);
        status.setTextIsSelectable(true);
        status.setTextSize(15);
        root.addView(status);

        setContentView(root);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQ_PICK || resultCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri iso = data.getData();
        if (Build.VERSION.SDK_INT < 29
                && checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) != PackageManager.PERMISSION_GRANTED) {
            pendingIso = iso;
            requestPermissions(new String[] { Manifest.permission.WRITE_EXTERNAL_STORAGE }, REQ_PERM);
            return;
        }
        start(iso);
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] results) {
        if (requestCode != REQ_PERM || pendingIso == null) return;
        Uri iso = pendingIso;
        pendingIso = null;
        if (results.length > 0 && results[0] == PackageManager.PERMISSION_GRANTED) start(iso);
        else show("Error: storage permission is needed to write to Downloads on this Android version.");
    }

    private void start(Uri iso) {
        if (busy) return;
        busy = true;
        pick.setEnabled(false);
        bar.setProgress(0);
        show("Reading the image...");
        new Thread(() -> {
            String msg;
            try {
                msg = extract(iso);
            } catch (Xdvdfs.XdvdfsException e) {
                msg = "Error: " + e.getMessage();
            } catch (Throwable t) {
                msg = "Error: " + t.getClass().getSimpleName() + ": " + t.getMessage();
            }
            final String m = msg;
            runOnUiThread(() -> {
                busy = false;
                pick.setEnabled(true);
                show(m);
            });
        }, "extract").start();
    }

    private String extract(Uri iso) throws Exception {
        ContentResolver cr = getContentResolver();
        try (ParcelFileDescriptor pfd = cr.openFileDescriptor(iso, "r")) {
            if (pfd == null) throw new java.io.IOException("Could not open the selected file.");
            try (FileInputStream in = new FileInputStream(pfd.getFileDescriptor());
                 FileChannel ch = in.getChannel()) {
                Xdvdfs fs = Xdvdfs.open(ch);
                Xdvdfs.Entry xex = fs.findDefaultXex();
                byte[] head = fs.head(xex, 4);
                post("Found " + xex.name + " (" + human(xex.size) + ") at partition 0x"
                        + Long.toHexString(fs.partition).toUpperCase(Locale.ROOT) + ". Copying...");
                long t0 = System.nanoTime();
                String where;
                long written;
                final long[] lastUi = { 0 };
                Xdvdfs.Progress p = (done, total) -> {
                    long now = System.nanoTime();
                    if (done != total && now - lastUi[0] < 100_000_000L) return;   // UI at most 10x a second
                    lastUi[0] = now;
                    int v = total == 0 ? 1000 : (int) (done * 1000 / total);
                    runOnUiThread(() -> bar.setProgress(v));
                };
                if (Build.VERSION.SDK_INT >= 29) {
                    Object[] r = writeMediaStore(cr, fs, xex, p);
                    written = (Long) r[0];
                    where = "Downloads/" + r[1];
                } else {
                    File dir = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS);
                    //noinspection ResultOfMethodCallIgnored
                    dir.mkdirs();
                    File out = new File(dir, "default.xex");
                    try (OutputStream os = new FileOutputStream(out)) {
                        written = fs.copy(xex, os, p);
                    }
                    where = out.getAbsolutePath();
                }
                double secs = (System.nanoTime() - t0) / 1e9;
                String magic = new String(head, java.nio.charset.StandardCharsets.ISO_8859_1);
                boolean ok = Xdvdfs.isXex2(head);
                return "Done: saved " + where + "\n"
                        + "Size: " + human(written) + " (" + written + " bytes) in " + String.format(Locale.ROOT, "%.1f s", secs) + "\n"
                        + "First 4 bytes: \"" + printable(magic) + "\" " + (ok ? "- XEX2 OK" : "- NOT XEX2 (unexpected)");
            }
        }
    }

    /** API 29+: Downloads/default.xex through MediaStore, replacing an earlier copy made by this app. */
    private Object[] writeMediaStore(ContentResolver cr, Xdvdfs fs, Xdvdfs.Entry xex, Xdvdfs.Progress p)
            throws Exception {
        Uri coll = MediaStore.Downloads.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY);
        try {
            cr.delete(coll, MediaStore.MediaColumns.DISPLAY_NAME + "=?", new String[] { "default.xex" });
        } catch (Exception ignored) {
            // Only this app's own earlier files can be deleted; anything else just gets a "(1)" name.
        }
        ContentValues v = new ContentValues();
        v.put(MediaStore.MediaColumns.DISPLAY_NAME, "default.xex");
        v.put(MediaStore.MediaColumns.MIME_TYPE, "application/octet-stream");
        v.put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS);
        v.put(MediaStore.MediaColumns.IS_PENDING, 1);
        Uri item = cr.insert(coll, v);
        if (item == null) throw new java.io.IOException("Could not create Downloads/default.xex.");
        long written;
        try (OutputStream os = cr.openOutputStream(item, "w")) {
            if (os == null) throw new java.io.IOException("Could not write Downloads/default.xex.");
            written = fs.copy(xex, os, p);
        } catch (Exception e) {
            cr.delete(item, null, null);
            throw e;
        }
        ContentValues done = new ContentValues();
        done.put(MediaStore.MediaColumns.IS_PENDING, 0);
        cr.update(item, done, null, null);
        String name = "default.xex";
        try (android.database.Cursor c = cr.query(item, new String[] { MediaStore.MediaColumns.DISPLAY_NAME },
                null, null, null)) {
            if (c != null && c.moveToFirst()) name = c.getString(0);
        }
        return new Object[] { written, name };
    }

    private void post(String s) { runOnUiThread(() -> show(s)); }

    private void show(String s) { status.setText(s); }

    private static String printable(String s) {
        StringBuilder b = new StringBuilder();
        for (char c : s.toCharArray()) b.append(c >= 0x20 && c < 0x7F ? c : '?');
        return b.toString();
    }

    private static String human(long n) {
        if (n >= 1 << 20) return String.format(Locale.ROOT, "%.1f MB", n / 1048576.0);
        if (n >= 1 << 10) return String.format(Locale.ROOT, "%.1f KB", n / 1024.0);
        return n + " B";
    }
}
