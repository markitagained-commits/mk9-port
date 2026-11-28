// xex-extractor (2026-11-28): one screen, three jobs on the picked Xbox 360 .iso (SAF):
//  - "Extract default.xex": the executable to Downloads/default.xex;
//  - "Extract shaders": every shader container of the disc's Unreal packages (Asset/**/*.xxx, Ue3ShaderScan, the
//    Java port of shaders/tools/ue3_shader_scan) to Downloads/mk9_shaders.bin (ShaderPack format; turned back into
//    ue3_shader_scan's files by tools/mk9_shaders_import.py);
//  - "Extract both": the two in one go.
// Files go through MediaStore on API 29+, the public Downloads folder on 26-28. An earlier copy made by this app is
// replaced.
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
import android.view.WindowManager;

public class MainActivity extends Activity {
    private static final int REQ_PICK = 1;
    private static final int REQ_PERM = 2;

    private static final int MODE_XEX = 1, MODE_SHADERS = 2, MODE_BOTH = 3;
    private static final String APP = "1.2";

    private Button pickXex, pickShaders, pickBoth;
    private int pendingMode;
    private ProgressBar bar;
    private TextView status;
    private Uri pendingIso;
    private int permMode;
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
        hint.setText("Pick your Xbox 360 .iso (plain .iso, not compressed). default.xex goes to Downloads/default.xex; "
                + "the shaders (from the disc's Asset/*.xxx packages) to Downloads/mk9_shaders.bin. Keep the app open "
                + "while it works; the shaders take a few minutes.");
        hint.setGravity(Gravity.CENTER);
        hint.setPadding(0, pad / 2, 0, pad);
        root.addView(hint);

        pickXex = button(root, "Extract default.xex", MODE_XEX);
        pickShaders = button(root, "Extract shaders", MODE_SHADERS);
        pickBoth = button(root, "Extract both", MODE_BOTH);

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

    private Button button(LinearLayout root, String text, int mode) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setOnClickListener(v -> {
            if (busy) return;
            pendingMode = mode;
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            startActivityForResult(i, REQ_PICK);
        });
        root.addView(b, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));
        return b;
    }

    private void setButtons(boolean on) {
        pickXex.setEnabled(on);
        pickShaders.setEnabled(on);
        pickBoth.setEnabled(on);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQ_PICK || resultCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri iso = data.getData();
        if (Build.VERSION.SDK_INT < 29
                && checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) != PackageManager.PERMISSION_GRANTED) {
            pendingIso = iso;
            permMode = pendingMode;
            requestPermissions(new String[] { Manifest.permission.WRITE_EXTERNAL_STORAGE }, REQ_PERM);
            return;
        }
        start(iso, pendingMode);
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] results) {
        if (requestCode != REQ_PERM || pendingIso == null) return;
        Uri iso = pendingIso;
        pendingIso = null;
        if (results.length > 0 && results[0] == PackageManager.PERMISSION_GRANTED) start(iso, permMode);
        else show("Error: storage permission is needed to write to Downloads on this Android version.");
    }

    private void start(Uri iso, int mode) {
        if (busy || mode == 0) return;
        busy = true;
        setButtons(false);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        bar.setProgress(0);
        show("Reading the image...");
        new Thread(() -> {
            String msg;
            try {
                msg = extract(iso, mode);
            } catch (Xdvdfs.XdvdfsException e) {
                msg = "Error: " + e.getMessage();
            } catch (OutOfMemoryError e) {
                msg = "Error: out of memory (" + e.getMessage() + ")";
            } catch (Throwable t) {
                msg = "Error: " + t.getClass().getSimpleName() + ": " + t.getMessage();
            }
            final String m = msg;
            runOnUiThread(() -> {
                busy = false;
                setButtons(true);
                getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                show(m);
            });
        }, "extract").start();
    }

    /** Writes one file to Downloads; returns where it went. */
    private interface Writer { void write(OutputStream os) throws Exception; }

    private String saveToDownloads(String name, Writer w) throws Exception {
        ContentResolver cr = getContentResolver();
        if (Build.VERSION.SDK_INT >= 29) {
            Uri coll = MediaStore.Downloads.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY);
            try {
                cr.delete(coll, MediaStore.MediaColumns.DISPLAY_NAME + "=?", new String[] { name });
            } catch (Exception ignored) {
                // Only this app's own earlier files can be deleted; anything else just gets a "(1)" name.
            }
            ContentValues v = new ContentValues();
            v.put(MediaStore.MediaColumns.DISPLAY_NAME, name);
            v.put(MediaStore.MediaColumns.MIME_TYPE, "application/octet-stream");
            v.put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS);
            v.put(MediaStore.MediaColumns.IS_PENDING, 1);
            Uri item = cr.insert(coll, v);
            if (item == null) throw new java.io.IOException("Could not create Downloads/" + name + ".");
            try (OutputStream os = cr.openOutputStream(item, "w")) {
                if (os == null) throw new java.io.IOException("Could not write Downloads/" + name + ".");
                java.io.BufferedOutputStream bos = new java.io.BufferedOutputStream(os, 1 << 20);
                w.write(bos);
                bos.flush();
            } catch (Exception e) {
                cr.delete(item, null, null);
                throw e;
            }
            ContentValues done = new ContentValues();
            done.put(MediaStore.MediaColumns.IS_PENDING, 0);
            cr.update(item, done, null, null);
            String shown = name;
            try (android.database.Cursor c = cr.query(item, new String[] { MediaStore.MediaColumns.DISPLAY_NAME },
                    null, null, null)) {
                if (c != null && c.moveToFirst()) shown = c.getString(0);
            }
            return "Downloads/" + shown;
        }
        File dir = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS);
        //noinspection ResultOfMethodCallIgnored
        dir.mkdirs();
        File out = new File(dir, name);
        try (OutputStream os = new java.io.BufferedOutputStream(new FileOutputStream(out), 1 << 20)) {
            w.write(os);
        } catch (Exception e) {
            //noinspection ResultOfMethodCallIgnored
            out.delete();
            throw e;
        }
        return out.getAbsolutePath();
    }

    private String extract(Uri iso, int mode) throws Exception {
        ContentResolver cr = getContentResolver();
        try (ParcelFileDescriptor pfd = cr.openFileDescriptor(iso, "r")) {
            if (pfd == null) throw new java.io.IOException("Could not open the selected file.");
            try (FileInputStream in = new FileInputStream(pfd.getFileDescriptor());
                 FileChannel ch = in.getChannel()) {
                Xdvdfs fs = Xdvdfs.open(ch);
                StringBuilder report = new StringBuilder();
                if (mode == MODE_XEX || mode == MODE_BOTH) report.append(extractXex(fs));
                if (mode == MODE_BOTH) report.append("\n\n");
                if (mode == MODE_SHADERS || mode == MODE_BOTH) report.append(extractShaders(fs));
                return report.toString();
            }
        }
    }

    private String extractXex(Xdvdfs fs) throws Exception {
        Xdvdfs.Entry xex = fs.findDefaultXex();
        byte[] head = fs.head(xex, 4);
        post("Found " + xex.name + " (" + human(xex.size) + ") at partition 0x"
                + Long.toHexString(fs.partition).toUpperCase(Locale.ROOT) + ". Copying...");
        long t0 = System.nanoTime();
        final long[] lastUi = { 0 };
        final long[] written = { 0 };
        Xdvdfs.Progress p = (done, total) -> {
            long now = System.nanoTime();
            if (done != total && now - lastUi[0] < 100_000_000L) return;   // UI at most 10x a second
            lastUi[0] = now;
            int v = total == 0 ? 1000 : (int) (done * 1000 / total);
            runOnUiThread(() -> bar.setProgress(v));
        };
        String where = saveToDownloads("default.xex", os -> written[0] = fs.copy(xex, os, p));
        double secs = (System.nanoTime() - t0) / 1e9;
        String magic = new String(head, java.nio.charset.StandardCharsets.ISO_8859_1);
        boolean ok = Xdvdfs.isXex2(head);
        return "default.xex: saved " + where + "\n"
                + "Size: " + human(written[0]) + " (" + written[0] + " bytes) in "
                + String.format(Locale.ROOT, "%.1f s", secs) + "\n"
                + "First 4 bytes: \"" + printable(magic) + "\" " + (ok ? "- XEX2 OK" : "- NOT XEX2 (unexpected)");
    }

    private String extractShaders(Xdvdfs fs) throws Exception {
        post("Shaders: listing the disc's Unreal packages...");
        runOnUiThread(() -> bar.setProgress(0));
        long t0 = System.nanoTime();
        final long[] lastUi = { 0 };
        final ShaderExtract.Result[] res = { null };
        ShaderExtract.Progress p = (done, total, file, files, path) -> {
            long now = System.nanoTime();
            if (now - lastUi[0] < 150_000_000L) return;
            lastUi[0] = now;
            int v = total == 0 ? 1000 : (int) (done * 1000 / total);
            double secs = Math.max(0.001, (now - t0) / 1e9);
            double rate = done / secs;
            long eta = rate > 0 ? (long) ((total - done) / rate) : 0;
            String line = String.format(Locale.ROOT, "Shaders: package %d of %d\n%s\n%s of %s, %.0f MB/s, about %d:%02d left",
                    file + 1, files, path, human(done), human(total), rate / 1048576.0, eta / 60, eta % 60);
            runOnUiThread(() -> { bar.setProgress(v); show(line); });
        };
        String where = saveToDownloads("mk9_shaders.bin", os -> res[0] = ShaderExtract.run(fs, os, p, APP, 0));
        runOnUiThread(() -> bar.setProgress(1000));
        double secs = (System.nanoTime() - t0) / 1e9;
        ShaderExtract.Result r = res[0];
        Ue3ShaderScan s = r.scan;
        StringBuilder b = new StringBuilder();
        b.append("Shaders: saved ").append(where).append(" (").append(human(r.pack.compressedBytes())).append(")\n");
        b.append(String.format(Locale.ROOT, "%d distinct containers (%s), %d seen, from %d packages in %s (%s), %d chunks, "
                        + "%d bad blocks, %.0f s", s.distinct(), human(r.pack.payloadBytes), s.found, r.packages, r.folder,
                human(r.packageBytes), s.chunks, s.badBlocks, secs));
        if (r.packages != ShaderExtract.MK9_PACKAGES || r.packageBytes != ShaderExtract.MK9_PACKAGE_BYTES) {
            b.append("\nNote: Mortal Kombat Komplete Edition has ").append(ShaderExtract.MK9_PACKAGES)
                    .append(" packages (").append(ShaderExtract.MK9_PACKAGE_BYTES).append(" bytes); this disc has ")
                    .append(r.packages).append(" (").append(r.packageBytes).append(" bytes).");
        }
        if (s.badBlocks > 0) b.append("\nWarning: some compressed blocks did not decompress (damaged image?).");
        b.append("\nSend mk9_shaders.bin as it is.");
        return b.toString();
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
