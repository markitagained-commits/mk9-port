// android-port (2026-11-28): the first screen. Checks game_root (Android/data/com.markita.mk9/files/game_root)
// against the game file list compiled into the APK (assets/mk9_game_files.txt, from app/mk9_game_files.txt: sizes and
// hashes only), and starts the game when it is complete. Otherwise it lets the player pick their own disc image with
// the Storage Access Framework (no storage permission) and extracts the game partition into game_root, streaming,
// resumable, after checking the title, the executable's version and the free space. An already-extracted folder is
// accepted too. Port of tools/extract_iso.py (XDVDFS); IsoImage.java holds the file system part.
package com.markita.mk9;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.os.StatFs;
import android.provider.DocumentsContract;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.atomic.AtomicBoolean;

public class SetupActivity extends Activity {
    // The executable this APK was generated from (app/mk9_manifest.toml, docs/android.md).
    static final int TITLE_ID = 0x575207FD;
    static final int XEX_VERSION = 8;            // 0.0.0.8
    static final String XEX_VERSION_TEXT = "0.0.0.8";
    static final long SPACE_MARGIN = 128L << 20;  // logs, cache, saves

    private static final int PICK_ISO = 1;
    private static final int PICK_FOLDER = 2;
    static final String PREFS = "setup";

    private File dataDir;
    private File gameRoot;
    private TextView title;
    private TextView status;
    private ProgressBar progress;
    private Button pickIso;
    private Button pickFolder;
    private Button resume;
    private Button cancel;
    private Button play;
    private Button settings;
    private Button gameFiles;
    private Button crashReport;
    private Button vkHooks;
    private Button vkValidation;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final AtomicBoolean cancelled = new AtomicBoolean();
    private volatile boolean busy;

    // ---------------------------------------------------------------------------------------------------------------
    // Start: straight into the game when game_root is complete
    // ---------------------------------------------------------------------------------------------------------------

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        dataDir = getExternalFilesDir(null);
        gameRoot = new File(dataDir, "game_root");
        Guard.stage(this, "setup", "app started, data " + dataDir);
        new Thread(() -> Guard.probeGpu(this), "mk9-gpu-probe").start();
        buildUi();
        setStatus("Checking the game files...");
        setButtons(false);
        new Thread(() -> {
            final List<String> problems = checkInstalled();
            final boolean marker = new File(dataDir, "cache/setup_needed.txt").exists();
            // Which game files this launch uses (own game_root first, every launch), kept in prefs and the stage log.
            if (GameFiles.hasXex(gameRoot)) {
                GameFiles.remember(this, problems.isEmpty() ? "game_root" : "game_root(incomplete:" + problems.size() + ")",
                        gameRoot.getPath());
            } else if (GameFiles.oldAppRoot(this) != null) {
                GameFiles.remember(this, "old-app-game_root(readable, not used by the game)", GameFiles.OLD_APP_ROOT);
            } else if (GameFiles.savedTree(this) != null) {
                GameFiles.remember(this, "saved-folder(copy needed: Resume)", GameFiles.savedTree(this).toString());
            } else {
                GameFiles.remember(this, "none", gameRoot.getPath());
            }
            ui.post(() -> {
                if (problems.isEmpty() && !marker) {
                    showHome();
                } else {
                    showSetup(problems);
                }
            });
        }, "mk9-setup-check").start();
    }

    private void startGame() {
        new File(dataDir, "cache/setup_needed.txt").delete();
        // Before the game reads mk9.toml: Mali-safe Vulkan keys and the 3 GB limits (Guard.applySafetyKeys).
        String keys = Guard.applySafetyKeys(this);
        Guard.stage(this, "iso_check", "play pressed; files " + (GameFiles.hasXex(gameRoot) ? "present" : "MISSING")
                + (keys.isEmpty() ? "" : "; mk9.toml set " + keys));
        // By name: MK9Activity extends SDL's SDLActivity (fetched sources), so this file compiles on its own in CI.
        startActivity(new Intent().setClassName(this, "com.markita.mk9.MK9Activity"));
        // Not finished: the game runs in its own process (":game"), and if it dies this screen comes back and shows
        // the crash report (onResume).
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (settings != null) settings.setEnabled(true);
        // vc8: always there, so the logs zip (with logs/perf.txt and perf_samples.txt) can be shared after a normal run.
        if (crashReport != null) crashReport.setVisibility(View.VISIBLE);
        new Thread(() -> {
            if (CrashReport.lastRunCrashed(this)) {
                ui.post(() -> CrashReportDialog.show(this, false));
            }
        }, "mk9-crash-check").start();
    }

    /** Files complete: Play, the settings, or the game files again. */
    private void showHome() {
        title.setText("MK Komplete");
        setStatus("Ready. Settings apply when the game starts.");
        pickIso.setVisibility(View.GONE);
        pickFolder.setVisibility(View.GONE);
        resume.setVisibility(View.GONE);
        play.setVisibility(View.VISIBLE);
        gameFiles.setVisibility(View.VISIBLE);
        progress.setVisibility(View.GONE);
        play.requestFocus();  // a controller's A starts the game
    }

    private void showSetup(List<String> problems) {
        title.setText("MK Komplete: game files");
        pickIso.setVisibility(View.VISIBLE);
        pickFolder.setVisibility(View.VISIBLE);
        play.setVisibility(View.GONE);
        gameFiles.setVisibility(View.GONE);
        progress.setVisibility(View.VISIBLE);
        StringBuilder sb = new StringBuilder();
        if (!new File(gameRoot, "default.xex").exists() && !new File(gameRoot, "Default.xex").exists()) {
            sb.append("The game files are not installed yet.\n\n");
        } else {
            sb.append(problems.size()).append(problems.size() == 1 ? " game file is" : " game files are")
              .append(" missing or the wrong size");
            if (!problems.isEmpty()) {
                sb.append(", for example:\n");
                for (int i = 0; i < problems.size() && i < 4; i++) sb.append("  ").append(problems.get(i)).append('\n');
            }
            sb.append("\nExtracting again keeps the files that are already right.\n\n");
        }
        sb.append("Pick your own Mortal Kombat Komplete Edition Xbox 360 disc image (.iso), or a folder you already "
                + "extracted from it. About 8 GB of free space is needed.");
        setStatus(sb.toString());
        String saved = prefs().getString("source", null);
        resume.setVisibility(saved != null ? View.VISIBLE : View.GONE);
        setButtons(true);
        // Launch test: Play stays available without the game files, so the stage log shows where the real Play path
        // stops (expected: at game boot, without default.xex).
        play.setText("Try Play anyway (test, writes logs)");
        play.setVisibility(View.VISIBLE);
        if (crashReport != null) crashReport.setVisibility(View.VISIBLE);
    }

    // ---------------------------------------------------------------------------------------------------------------
    // The game file list (assets/mk9_game_files.txt: "<size> <sha256> <path>")
    // ---------------------------------------------------------------------------------------------------------------

    static final class Listed {
        final String path;
        final long size;
        Listed(String path, long size) { this.path = path; this.size = size; }
    }

    private List<Listed> gameFiles() {
        List<Listed> out = new ArrayList<>();
        try (InputStream in = getAssets().open("mk9_game_files.txt");
             BufferedReader r = new BufferedReader(new InputStreamReader(in, StandardCharsets.UTF_8))) {
            String line;
            while ((line = r.readLine()) != null) {
                if (line.isEmpty() || line.charAt(0) == '#') continue;
                int a = line.indexOf(' ');
                int b = a < 0 ? -1 : line.indexOf(' ', a + 1);
                if (b < 0 || b - a - 1 != 64) continue;
                out.add(new Listed(line.substring(b + 1), Long.parseLong(line.substring(0, a))));
            }
        } catch (IOException e) {
            // No list in this build: nothing to check against.
        }
        return out;
    }

    /** Problems ("path: missing" / "path: N bytes, should be M"); case-insensitive like the game's file system. */
    private List<String> checkInstalled() {
        List<String> problems = new ArrayList<>();
        if (!new File(gameRoot, "default.xex").isFile() && !new File(gameRoot, "Default.xex").isFile()) {
            problems.add("default.xex: missing");
        }
        Map<String, Map<String, Long>> folders = new HashMap<>();
        for (Listed f : gameFiles()) {
            if (f.path.equalsIgnoreCase("default.xex")) continue;  // a rebuilt xex has another size (as native)
            int slash = f.path.lastIndexOf('/');
            String folder = slash < 0 ? "" : f.path.substring(0, slash);
            String name = (slash < 0 ? f.path : f.path.substring(slash + 1)).toLowerCase(Locale.ROOT);
            Map<String, Long> listed = folders.get(folder);
            if (listed == null) {
                listed = new HashMap<>();
                File[] children = new File(gameRoot, folder).listFiles();
                if (children != null) {
                    for (File c : children) {
                        if (c.isFile()) listed.put(c.getName().toLowerCase(Locale.ROOT), c.length());
                    }
                }
                folders.put(folder, listed);
            }
            Long size = listed.get(name);
            if (size == null) problems.add(f.path + ": missing");
            else if (size != f.size) problems.add(f.path + ": " + size + " bytes, should be " + f.size);
        }
        return problems;
    }

    // ---------------------------------------------------------------------------------------------------------------
    // Picking the source
    // ---------------------------------------------------------------------------------------------------------------

    private void pickIso() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");  // .iso has no reliable MIME type
        i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        startActivityForResult(i, PICK_ISO);
    }

    private void pickFolder() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        startActivityForResult(i, PICK_FOLDER);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        try {
            // Kept, so an extraction stopped by Android (app swiped away, phone restarted) resumes from the same file.
            getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (SecurityException ignored) {
        }
        prefs().edit().putString("source", uri.toString())
               .putBoolean("folder", requestCode == PICK_FOLDER).apply();
        run(uri, requestCode == PICK_FOLDER, false);
    }

    private void resumeSaved() {
        String s = prefs().getString("source", null);
        if (s != null) run(Uri.parse(s), prefs().getBoolean("folder", false), false);
    }

    private SharedPreferences prefs() { return getSharedPreferences(PREFS, MODE_PRIVATE); }

    // ---------------------------------------------------------------------------------------------------------------
    // Extraction
    // ---------------------------------------------------------------------------------------------------------------

    /** Thrown with a message for the player. */
    static final class SetupError extends Exception {
        private static final long serialVersionUID = 1L;
        SetupError(String m) { super(m); }
    }

    /** One file to copy: where it comes from (ISO offset or document), its size, its path in game_root. */
    static final class Item {
        final String path;
        final long size;
        final long isoOffset;   // ISO: byte offset in the image
        final Uri document;     // folder: the file's document
        Item(String path, long size, long isoOffset, Uri document) {
            this.path = path; this.size = size; this.isoOffset = isoOffset; this.document = document;
        }
    }

    private void run(Uri source, boolean folder, boolean versionAccepted) {
        if (busy) return;
        busy = true;
        cancelled.set(false);
        setButtons(false);
        cancel.setVisibility(View.VISIBLE);
        progress.setIndeterminate(true);
        setStatus(folder ? "Reading the folder..." : "Reading the disc image...");
        new Thread(() -> {
            try {
                if (folder) runFolder(source, versionAccepted);
                else runIso(source, versionAccepted);
            } catch (VersionMismatch v) {
                ui.post(() -> askVersion(source, folder, v.getMessage()));
            } catch (SetupError e) {
                fail(e.getMessage());
            } catch (IOException | SecurityException | IllegalArgumentException e) {
                fail(cancelled.get() ? "Stopped. Pick the same image again (or Resume) to continue where it left "
                        + "off." : "Could not read or write a file: " + e.getMessage()
                        + "\n\nWhat was extracted so far is kept; try again to continue.");
            }
        }, "mk9-setup").start();
    }

    static final class VersionMismatch extends Exception {
        private static final long serialVersionUID = 1L;
        VersionMismatch(String m) { super(m); }
    }

    private void runIso(Uri uri, boolean versionAccepted) throws IOException, SetupError, VersionMismatch {
        try (ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor(uri, "r");
             FileInputStream fis = new FileInputStream(pfd.getFileDescriptor());
             FileChannel ch = fis.getChannel()) {
            IsoImage iso = IsoImage.open(ch);  // rejects CCI / CISO / GOD / STFS with a message
            List<IsoImage.Entry> entries = iso.walk();
            List<Item> items = new ArrayList<>();
            IsoImage.Entry xex = null;
            for (IsoImage.Entry e : entries) {
                if (e.isDir) continue;
                items.add(new Item(e.path, e.size, iso.offsetOf(e), null));
                if (e.path.equalsIgnoreCase("default.xex")) xex = e;
            }
            if (xex == null) throw new SetupError("This image has no default.xex at its root: it is not a game disc "
                    + "(or it is the second disc of a two-disc game). Pick the Mortal Kombat Komplete Edition disc.");
            byte[] head = iso.read(iso.offsetOf(xex), (int) Math.min(xex.size, 0x10000));
            checkXex(head, versionAccepted, "disc image");
            extractAll(items, (item, pos, buf, len) -> iso.readInto(item.isoOffset + pos, buf, len), null);
        }
    }

    private void runFolder(Uri tree, boolean versionAccepted) throws IOException, SetupError, VersionMismatch {
        String rootId = DocumentsContract.getTreeDocumentId(tree);
        List<Item> items = new ArrayList<>();
        listTree(tree, rootId, "", items, 0);
        // The picked folder may be game_root itself or the folder that holds it.
        String prefix = null;
        for (Item it : items) {
            if (it.path.equalsIgnoreCase("default.xex")) { prefix = ""; break; }
        }
        if (prefix == null) {
            for (Item it : items) {
                if (it.path.toLowerCase(Locale.ROOT).endsWith("/default.xex")
                        && it.path.indexOf('/') == it.path.lastIndexOf('/')) {
                    prefix = it.path.substring(0, it.path.indexOf('/') + 1);
                    break;
                }
            }
        }
        if (prefix == null) throw new SetupError("There is no default.xex in this folder (or in a folder right inside "
                + "it). Pick the folder you extracted the disc into.");
        List<Item> mine = new ArrayList<>();
        Item xex = null;
        for (Item it : items) {
            if (!it.path.startsWith(prefix)) continue;
            Item m = new Item(it.path.substring(prefix.length()), it.size, 0, it.document);
            mine.add(m);
            if (m.path.equalsIgnoreCase("default.xex")) xex = m;
        }
        byte[] head = new byte[(int) Math.min(xex.size, 0x10000)];
        try (InputStream in = getContentResolver().openInputStream(xex.document)) {
            readFully(in, head, head.length);
        }
        checkXex(head, versionAccepted, "folder");
        extractAll(mine, null, (item, skip) -> {
            InputStream in = getContentResolver().openInputStream(item.document);
            long left = skip;
            while (left > 0) {
                long n = in.skip(left);
                if (n <= 0) throw new IOException("cannot seek in " + item.path);
                left -= n;
            }
            return in;
        });
    }

    private void listTree(Uri tree, String docId, String prefix, List<Item> out, int depth) throws SetupError {
        if (depth > 16) return;
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, docId);
        String[] cols = { DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE, DocumentsContract.Document.COLUMN_SIZE };
        try (Cursor c = getContentResolver().query(children, cols, null, null, null)) {
            if (c == null) return;
            while (c.moveToNext()) {
                String id = c.getString(0);
                String name = c.getString(1);
                String path = prefix + name;
                IsoImage.checkSafeName(path);
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2))) {
                    listTree(tree, id, path + "/", out, depth + 1);
                } else if (!name.endsWith(".part")) {
                    out.add(new Item(path, c.getLong(3), 0, DocumentsContract.buildDocumentUriUsingTree(tree, id)));
                }
            }
        }
    }

    /** XEX2 header: title id and version against this build's executable. */
    private void checkXex(byte[] head, boolean versionAccepted, String what) throws SetupError, VersionMismatch {
        XexInfo info = XexInfo.parse(head);
        if (info == null) throw new SetupError("default.xex in this " + what + " is not an Xbox 360 executable "
                + "(no XEX2 header). The image may be damaged or in another format.");
        if (info.titleId != TITLE_ID) {
            throw new SetupError(String.format(Locale.ROOT, "This is not Mortal Kombat Komplete Edition: its title ID "
                    + "is %08X, the game's is %08X.", info.titleId, TITLE_ID));
        }
        if (info.version != XEX_VERSION && !versionAccepted) {
            throw new VersionMismatch("Your disc's default.xex is version " + info.versionText() + "; this app was "
                    + "built from version " + XEX_VERSION_TEXT + ". The game's code inside the app comes from that "
                    + "executable, so another version's data files may not match it: expect crashes or missing "
                    + "content.\n\nExtract anyway?");
        }
    }

    private void askVersion(Uri source, boolean folder, String message) {
        busy = false;
        cancel.setVisibility(View.GONE);
        progress.setIndeterminate(false);
        new AlertDialog.Builder(this)
                .setTitle("Different game version")
                .setMessage(message)
                .setNegativeButton("Cancel", (d, w) -> showSetup(checkInstalled()))
                .setPositiveButton("Extract anyway", (d, w) -> run(source, folder, true))
                .setCancelable(false)
                .show();
    }

    interface IsoRead { int read(Item item, long pos, byte[] buf, int len) throws IOException; }
    interface FolderOpen { InputStream open(Item item, long skip) throws IOException; }

    private void extractAll(List<Item> items, IsoRead iso, FolderOpen folder) throws IOException, SetupError {
        // What is already there and complete is kept (resume); a .part file continues from its length.
        long total = 0, todo = 0;
        List<Item> pending = new ArrayList<>();
        for (Item it : items) {
            total += it.size;
            File dest = IsoImage.destination(gameRoot, it.path);
            if (dest.isFile() && dest.length() == it.size) continue;
            File part = new File(dest.getPath() + ".part");
            long have = part.isFile() && part.length() <= it.size ? part.length() : 0;
            todo += it.size - have;
            pending.add(it);
        }
        gameRoot.mkdirs();
        long free = new StatFs(dataDir.getPath()).getAvailableBytes();
        if (todo + SPACE_MARGIN > free) {
            throw new SetupError(String.format(Locale.ROOT, "Not enough free space: %.1f GB more is needed, %.1f GB "
                    + "is free. Free up space and try again (what is extracted so far is kept).",
                    (todo + SPACE_MARGIN) / 1e9, free / 1e9));
        }
        final long totalBytes = todo;
        long done = 0;
        long lastUi = 0;
        byte[] buf = new byte[1 << 20];  // streaming: one megabyte at a time, whatever the file's size
        int index = 0;
        for (Item it : pending) {
            index++;
            File dest = IsoImage.destination(gameRoot, it.path);
            dest.getParentFile().mkdirs();
            File part = new File(dest.getPath() + ".part");
            long pos = part.isFile() && part.length() <= it.size ? part.length() : 0;
            InputStream in = folder != null ? folder.open(it, pos) : null;
            try (OutputStream out = new FileOutputStream(part, pos > 0)) {
                while (pos < it.size) {
                    if (cancelled.get()) throw new IOException("cancelled");
                    int want = (int) Math.min(buf.length, it.size - pos);
                    int n = in != null ? in.read(buf, 0, want) : iso.read(it, pos, buf, want);
                    if (n <= 0) throw new SetupError("The source ends early while reading " + it.path
                            + ". Is the image incomplete (a full XGD2 image is 7,838,695,424 bytes)?");
                    out.write(buf, 0, n);
                    pos += n;
                    done += n;
                    long now = System.nanoTime();
                    if (now - lastUi > 150_000_000L) {
                        lastUi = now;
                        postProgress(done, totalBytes, index, pending.size(), it.path);
                    }
                }
                out.flush();
                if (out instanceof FileOutputStream) ((FileOutputStream) out).getFD().sync();
            } finally {
                if (in != null) in.close();
            }
            if (dest.exists()) dest.delete();
            if (!part.renameTo(dest)) throw new IOException("cannot rename " + part.getName());
        }
        postProgress(totalBytes, totalBytes, pending.size(), pending.size(), "");
        // The same check the game makes at start (sizes against the list).
        List<String> problems = checkInstalled();
        if (!problems.isEmpty()) {
            StringBuilder sb = new StringBuilder("Extracted, but " + problems.size()
                    + " file(s) do not match the game's list:\n");
            for (int i = 0; i < problems.size() && i < 6; i++) sb.append("  ").append(problems.get(i)).append('\n');
            sb.append("\nThe disc image may be damaged, or a different edition or region.");
            throw new SetupError(sb.toString());
        }
        prefs().edit().remove("source").remove("folder").apply();
        final long totalAll = total;
        ui.post(() -> {
            busy = false;
            cancel.setVisibility(View.GONE);
            showHome();
            setStatus("Done: " + items.size() + " files, " + String.format(Locale.ROOT, "%.2f GB", totalAll / 1e9)
                    + ". You can delete the .iso now.");
        });
    }

    private static void readFully(InputStream in, byte[] buf, int len) throws IOException {
        int off = 0;
        while (off < len) {
            int n = in.read(buf, off, len - off);
            if (n <= 0) break;
            off += n;
        }
    }

    // ---------------------------------------------------------------------------------------------------------------
    // UI (built in code: one screen, big touch targets)
    // ---------------------------------------------------------------------------------------------------------------

    private void postProgress(long done, long total, int index, int count, String path) {
        ui.post(() -> {
            progress.setIndeterminate(false);
            progress.setMax(1000);
            progress.setProgress(total == 0 ? 1000 : (int) (done * 1000 / total));
            status.setText(String.format(Locale.ROOT, "Extracting %d of %d files\n%.2f of %.2f GB\n%s", index, count,
                    done / 1e9, total / 1e9, path));
        });
    }

    private void fail(String message) {
        ui.post(() -> {
            busy = false;
            cancel.setVisibility(View.GONE);
            progress.setIndeterminate(false);
            setStatus(message);
            resume.setVisibility(prefs().getString("source", null) != null ? View.VISIBLE : View.GONE);
            setButtons(true);
        });
    }

    private void setStatus(String s) { status.setText(s); }

    // vc8: the settings button is not part of this: it was disabled with the others in onCreate (while the game files
    // are checked) and only showSetup enabled it again, so with the files complete (showHome) "Graphics & performance"
    // stayed grayed out for good. Settings only edit mk9.toml, which the game reads when it starts: always editable here.
    private void setButtons(boolean on) {
        settings.setEnabled(true);
        pickIso.setEnabled(on);
        pickFolder.setEnabled(on);
        resume.setEnabled(on);
    }

    private int dp(float v) {
        return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics());
    }

    private Button button(String text, View.OnClickListener l) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 18);
        b.setMinHeight(dp(56));
        b.setOnClickListener(l);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(10);
        b.setLayoutParams(lp);
        return b;
    }

    private void updateTesterButtons() {
        int m = Guard.vulkanHooks(this);
        vkHooks.setText("Tester: Vulkan hooks " + Guard.HOOK_MODES[m] + (m == 2 ? " (all fixes + logging)"
                : m == 1 ? " (swapchain format fix only)" : " (crash log only)"));
        vkValidation.setText("Tester: Validation layer " + (Guard.validationLayer(this) ? "ON (slow)" : "off")
                + (m == 0 && Guard.validationLayer(this) ? " (needs hooks Minimal/Full)" : ""));
    }

    private void buildUi() {
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(28), dp(20), dp(28), dp(20));
        col.setGravity(Gravity.CENTER_HORIZONTAL);
        col.setBackgroundColor(Color.rgb(16, 12, 12));

        title = new TextView(this);
        title.setText("MK Komplete: game files");
        title.setTextColor(Color.rgb(240, 200, 90));
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 24);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        col.addView(title);

        status = new TextView(this);
        status.setTextColor(Color.rgb(230, 230, 230));
        status.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        status.setPadding(0, dp(12), 0, dp(12));
        col.addView(status);

        progress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        progress.setMax(1000);
        col.addView(progress, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(14)));

        play = button("Play", v -> startGame());
        play.setTextSize(TypedValue.COMPLEX_UNIT_SP, 24);
        play.setMinHeight(dp(72));
        settings = button("Graphics & performance", v -> startActivity(new Intent(this, SettingsActivity.class)));
        gameFiles = button("Game files", v -> showSetup(checkInstalled()));
        play.setVisibility(View.GONE);
        gameFiles.setVisibility(View.GONE);
        col.addView(play);
        pickIso = button("Pick my .iso", v -> pickIso());
        pickFolder = button("Pick an extracted folder", v -> pickFolder());
        resume = button("Resume the last extraction", v -> resumeSaved());
        cancel = button("Stop", v -> cancelled.set(true));
        resume.setVisibility(View.GONE);
        cancel.setVisibility(View.GONE);
        col.addView(pickIso);
        col.addView(pickFolder);
        col.addView(resume);
        col.addView(cancel);
        col.addView(settings);
        col.addView(gameFiles);
        crashReport = button("Logs, performance report, last crash (Share zip)", v -> CrashReportDialog.show(this, true));
        col.addView(crashReport);
        // Tester (build 4): Vulkan hook mode and the Khronos validation layer, persisted for the next Play.
        vkHooks = button("", v -> {
            SharedPreferences p = getSharedPreferences("mk9guard", MODE_PRIVATE);
            int m = (Guard.vulkanHooks(this) + 2) % 3;  // Full -> Minimal -> Off -> Full
            p.edit().putInt(Guard.PREF_VK_HOOKS, m).apply();
            updateTesterButtons();
        });
        vkValidation = button("", v -> {
            SharedPreferences p = getSharedPreferences("mk9guard", MODE_PRIVATE);
            p.edit().putBoolean(Guard.PREF_VK_VALIDATION, !Guard.validationLayer(this)).apply();
            updateTesterButtons();
        });
        vkHooks.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        vkValidation.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        col.addView(vkHooks);
        col.addView(vkValidation);
        updateTesterButtons();

        TextView note = new TextView(this);
        note.setText("Files go to Android/data/com.markita.mk9/files/game_root. No storage permission is used: you "
                + "choose the file, the app reads only that. Compressed images (CCI, CISO, GOD) must be converted to a "
                + "plain .iso first.");
        note.setTextColor(Color.rgb(150, 150, 150));
        note.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        note.setPadding(0, dp(16), 0, 0);
        col.addView(note);

        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(Color.rgb(16, 12, 12));
        scroll.addView(col);
        setContentView(scroll);
    }

    @Override
    public void onBackPressed() {
        if (busy) {
            cancelled.set(true);
            return;
        }
        super.onBackPressed();
    }
}
