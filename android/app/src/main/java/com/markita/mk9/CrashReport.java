// android-port (2026-11-28): crash reporting without a PC. The game runs in its own process (":game", see
// AndroidManifest.xml). While it runs, files/logs/running.txt exists and a logcat child writes the app's own log
// lines to files/logs/logcat.txt (rotated). A clean exit removes the marker; anything else (native crash, Java
// exception, the system killing it) leaves it behind, and SetupActivity (main process) then opens CrashReportActivity:
// the system's exit record for the game process (with the native backtrace from the tombstone on Android 12+),
// logs/crash.txt, both logcat captures, the game's own log and the device, with Copy and Share buttons.
package com.markita.mk9;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.os.Build;
import android.system.Os;
import android.system.OsConstants;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.PrintWriter;
import java.io.RandomAccessFile;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

import android.app.Activity;
import android.content.ClipData;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Intent;
import android.net.Uri;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.MediaStore;
import android.widget.Toast;

final class CrashReport {
    static final String GAME_PROCESS_SUFFIX = ":game";
    private static Process logcat;
    private static File logcatFile;

    private CrashReport() {}

    static File logsDir(Context c) {
        File d = new File(c.getExternalFilesDir(null), "logs");
        d.mkdirs();
        return d;
    }

    static File marker(Context c) { return new File(logsDir(c), "running.txt"); }
    static File reportFile(Context c) { return new File(logsDir(c), "crash_report.txt"); }

    static String now() {
        return new SimpleDateFormat("yyyy-MM-dd HH:mm:ss.SSS Z", Locale.ROOT).format(new Date());
    }

    // ---------------------------------------------------------------------------------------------------------------
    // Game process side
    // ---------------------------------------------------------------------------------------------------------------

    /** MK9Activity.onCreate: marker, Java crash handler, logcat capture. */
    static void gameStarting(Context c) {
        final File logs = logsDir(c);
        writeText(marker(c), "started " + now() + " pid " + android.os.Process.myPid() + "\n", false);
        final Thread.UncaughtExceptionHandler previous = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((t, e) -> {
            StringWriter sw = new StringWriter();
            e.printStackTrace(new PrintWriter(sw));
            writeText(new File(logs, "crash.txt"), now() + " Java exception on thread \"" + t.getName() + "\":\n"
                    + sw + "\n", true);
            if (previous != null) previous.uncaughtException(t, e);
        });
        startLogcat(logs);
    }

    /** Keeps the logcat child alive (called every few seconds by MK9Activity). */
    static synchronized void keepLogcat(Context c) {
        if (logcat == null || (Build.VERSION.SDK_INT >= 26 && !logcat.isAlive())) startLogcat(logsDir(c));
    }

    private static synchronized void startLogcat(File logs) {
        try {
            if (logcat != null) logcat.destroy();
            logcatFile = new File(logs, "logcat.txt");
            if (logcat == null) {
                // The previous run's capture is kept beside the new one (the report reads both).
                File prev = new File(logs, "logcat.prev.txt");
                if (logcatFile.isFile()) { prev.delete(); logcatFile.renameTo(prev); }
                for (int i = 1; i <= 3; i++) new File(logs, "logcat.txt." + i).delete();
            }
            // Run 3: "logcat -f" lost its unflushed tail when the process died (the capture stopped at 80 KB, a second
            // before the crash). Now logcat writes to a pipe and a reader thread appends every line to logcat.txt
            // straight away (one write() per line, no buffering), trimming the file to its last 256 KB whenever it
            // passes 512 KB. Own UID only (what an app may read).
            final Process p = new ProcessBuilder("logcat", "-v", "threadtime").redirectErrorStream(true).start();
            logcat = p;
            final File out = logcatFile;
            Thread t = new Thread(() -> pumpLogcat(p, out), "mk9-logcat");
            t.setDaemon(true);
            t.start();
        } catch (Throwable ignored) {
            logcat = null;
        }
    }


    static final int LOGCAT_KEEP = 256 * 1024;

    /** Copies logcat's stdout to {@code out} line by line; keeps the last 256 KB once the file passes 512 KB. */
    private static void pumpLogcat(Process p, File out) {
        byte[] buf = new byte[16384];
        try (InputStream in = p.getInputStream()) {
            FileOutputStream fo = new FileOutputStream(out, true);
            long size = out.length();
            int n;
            while ((n = in.read(buf)) > 0) {
                fo.write(buf, 0, n);  // unbuffered: in the page cache at once, survives the process dying
                size += n;
                if (size > 2L * LOGCAT_KEEP) {
                    fo.close();
                    trimToTail(out, LOGCAT_KEEP);
                    fo = new FileOutputStream(out, true);
                    size = out.length();
                }
            }
            fo.close();
        } catch (Throwable ignored) {
        }
    }

    /** Rewrites f with its last {@code keep} bytes, starting at a line boundary. */
    static void trimToTail(File f, int keep) {
        try {
            byte[] b;
            try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
                long len = r.length();
                if (len <= keep) return;
                b = new byte[keep];
                r.seek(len - keep);
                r.readFully(b);
            }
            int start = 0;
            while (start < b.length && b[start] != '\n') start++;
            start = start < b.length ? start + 1 : 0;
            File tmp = new File(f.getPath() + ".tmp");
            try (FileOutputStream o = new FileOutputStream(tmp)) { o.write(b, start, b.length - start); }
            if (!tmp.renameTo(f)) tmp.delete();
        } catch (IOException ignored) {
        }
    }

    /** Report side, after the game process died: logd still holds its last lines (the in-process capture can miss
     *  the final ones). Writes logs/logcat.final.txt with the last 256 KB of the dead pid's lines. */
    static String finalLogcat(File logs, String marker) {
        String pid = null;
        int i = marker.lastIndexOf(" pid ");
        if (i >= 0) { int j = i + 5, k = j; while (k < marker.length() && Character.isDigit(marker.charAt(k))) k++; if (k > j) pid = marker.substring(j, k); }
        if (pid == null) return "";
        try {
            Process p = new ProcessBuilder("logcat", "-d", "-v", "threadtime", "--pid=" + pid).redirectErrorStream(true).start();
            ByteArrayOutputStream bo = new ByteArrayOutputStream();
            byte[] buf = new byte[65536];
            try (InputStream in = p.getInputStream()) { int n; while ((n = in.read(buf)) > 0) bo.write(buf, 0, n); }
            byte[] all = bo.toByteArray();
            int from = Math.max(0, all.length - LOGCAT_KEEP);
            File f = new File(logs, "logcat.final.txt");
            try (FileOutputStream o = new FileOutputStream(f)) { o.write(all, from, all.length - from); }
            return new String(all, from, all.length - from, StandardCharsets.UTF_8);
        } catch (Throwable t) {
            return "(logcat --pid failed: " + t + ")\n";
        }
    }

    private static final long startedAt = android.os.SystemClock.elapsedRealtime();

    /** The game's activity finished (MK9Activity.onDestroy). A run of a minute or more that ends this way is a normal
     *  quit: no report. A shorter one (the game's main returned early, e.g. an init failure) keeps the marker, so
     *  the next start reports it. */
    static synchronized void gameEnded(Context c) {
        long ms = android.os.SystemClock.elapsedRealtime() - startedAt;
        if (ms >= 60000) {
            marker(c).delete();
        } else {
            writeText(marker(c), "game activity finished after " + ms + " ms (SDL_main returned or the game exited "
                    + "early) " + now() + "\n", true);
        }
        if (logcat != null) {
            logcat.destroy();
            logcat = null;
        }
    }

    // ---------------------------------------------------------------------------------------------------------------
    // Main process side
    // ---------------------------------------------------------------------------------------------------------------

    /** The game's process: ":game" when the manifest has it, else the app's only process (repacked builds). */
    static boolean isGameProcess(Context c, String name) {
        return name != null && (name.endsWith(GAME_PROCESS_SUFFIX) || name.equals(c.getPackageName()));
    }

    static boolean gameProcessRunning(Context c) {
        ActivityManager am = (ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        if (am == null) return false;
        List<ActivityManager.RunningAppProcessInfo> list = am.getRunningAppProcesses();
        if (list == null) return false;
        for (ActivityManager.RunningAppProcessInfo p : list) {
            if (p.processName != null && p.processName.endsWith(GAME_PROCESS_SUFFIX)) return true;
        }
        return false;
    }

    /** The marker is there and no game process: the last run did not end cleanly. */
    static boolean lastRunCrashed(Context c) {
        if (!marker(c).isFile() || gameProcessRunning(c)) return false;
        // Swiped away from recents or force-stopped by the player: not a crash; drop the marker quietly.
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                ActivityManager am = (ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
                for (ApplicationExitInfo e : am.getHistoricalProcessExitReasons(null, 0, 4)) {
                    if (!isGameProcess(c, e.getProcessName())) continue;
                    if (e.getTimestamp() < marker(c).lastModified() - 5000) break;
                    int r = e.getReason();
                    if ((r == ApplicationExitInfo.REASON_USER_REQUESTED || r == 11 /* USER_STOPPED */)
                            && !readTail(marker(c), 4096).contains("finished after")) {
                        marker(c).delete();
                        return false;
                    }
                    break;
                }
            } catch (Throwable ignored) {
            }
        }
        return true;
    }

    /** Builds the report (full text is written to logs/crash_report.txt), consumes the marker, returns the text. */
    static String build(Context c) {
        File logs = logsDir(c);
        StringBuilder sb = new StringBuilder(256 * 1024);
        sb.append(summary(c)).append("\n\n");
        sb.append("=== MK9 crash report ").append(now()).append(" ===\n");
        sb.append("last stage: ").append(readTail(new File(logs, "stage.txt"), 1024).trim()).append('\n');
        sb.append("\n=== stages (logs/stages.log) ===\n").append(orNone(readTail(new File(logs, "stages.log"), 8192)));
        sb.append("\n=== guard tombstone (logs/tombstone_guard.txt) ===\n").append(orNone(readHead(new File(logs, "tombstone_guard.txt"), 64 * 1024)));
        sb.append("\n=== guard header ===\n").append(Guard.header(c));
        sb.append("marker: ").append(readTail(marker(c), 512).trim()).append('\n');
        device(c, sb);
        sb.append("\n=== System exit record (game process) ===\n");
        exitInfo(c, sb);
        // vc8: the profiler (on in the tester): the last windows and the hottest spots.
        sb.append("\n=== logs/perf.txt (tail; the whole file is in the zip) ===\n").append(orNone(readTail(new File(logs, "perf.txt"), 24 * 1024)));
        sb.append("\n=== logs/perf_samples.txt (head) ===\n").append(orNone(readHead(new File(logs, "perf_samples.txt"), 8 * 1024)));
        sb.append("\n=== logs/crash.txt (tail) ===\n").append(orNone(readTail(new File(logs, "crash.txt"), 16384)));
        File gameLog = newestGameLog(logs);
        sb.append("\n=== GPU (from ").append(gameLog != null ? gameLog.getName() : "no game log").append(") ===\n");
        sb.append(gpuLines(gameLog));
        sb.append("\n=== game log tail (").append(gameLog != null ? gameLog.getName() : "none").append(") ===\n");
        sb.append(orNone(gameLog != null ? readTail(gameLog, 24576) : ""));
        sb.append("\n=== logcat -d -v threadtime (captured now, own app only, tail) ===\n");
        sb.append(orNone(tailLines(logcatDump(), 1500)));
        File cap = new File(logs, "logcat.txt");
        if (!cap.isFile() || cap.length() == 0) cap = new File(logs, "logcat.txt.1");
        sb.append("\n=== logs/logcat.txt written by the game process (last 256 KB) ===\n");
        sb.append(orNone(readTail(cap, LOGCAT_KEEP)));
        sb.append("\n=== logcat -d --pid of the game process, read after it died (logs/logcat.final.txt, last 256 KB) ===\n");
        sb.append(orNone(finalLogcat(logs, readTail(marker(c), 512))));
        String text = sb.toString();
        writeText(reportFile(c), text, false);
        File m = marker(c);
        File seen = new File(logs, "running.reported.txt");
        seen.delete();
        m.renameTo(seen);
        return text;
    }

    /** One line: what killed the last run and where it got to. */
    static String summary(Context c) {
        File logs = logsDir(c);
        String tomb = readHead(new File(logs, "tombstone_guard.txt"), 1024);
        String stage = readTail(new File(logs, "stage.txt"), 512).trim();
        String reason = "";
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                ActivityManager am = (ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
                for (ApplicationExitInfo e : am.getHistoricalProcessExitReasons(null, 0, 6)) {
                    if (!isGameProcess(c, e.getProcessName()) || e.getPid() == android.os.Process.myPid()) continue;
                    reason = reasonName(e.getReason()) + (e.getReason() == ApplicationExitInfo.REASON_SIGNALED
                            || e.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE ? " sig " + e.getStatus() : "")
                            + ", rss " + (e.getRss() / 1024) + " MB" + (e.getDescription() != null ? " (" + e.getDescription() + ")" : "");
                    break;
                }
            } catch (Throwable ignored) { }
        }
        String first = tomb != null && tomb.startsWith("MK9 CRASH") ? tomb.split("\n", 2)[0] : "MK9: last run ended abnormally";
        return first + (reason.isEmpty() ? "" : " | system: " + reason) + " | " + (stage.isEmpty() ? "stage ?" : stage);
    }

    private static String orNone(String s) { return s == null || s.isEmpty() ? "(none)\n" : s; }

    private static void device(Context c, StringBuilder sb) {
        String version = "?";
        long code = 0;
        try {
            android.content.pm.PackageInfo pi = c.getPackageManager().getPackageInfo(c.getPackageName(), 0);
            version = pi.versionName;
            code = Build.VERSION.SDK_INT >= 28 ? pi.getLongVersionCode() : pi.versionCode;
        } catch (Exception ignored) {
        }
        sb.append("app: ").append(c.getPackageName()).append(' ').append(version).append(" (").append(code).append(")\n");
        sb.append("device: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append(" (")
          .append(Build.DEVICE).append(", board ").append(Build.BOARD).append(", hw ").append(Build.HARDWARE);
        if (Build.VERSION.SDK_INT >= 31) sb.append(", soc ").append(Build.SOC_MANUFACTURER).append(' ').append(Build.SOC_MODEL);
        sb.append(")\n");
        sb.append("android: ").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT)
          .append("), security patch ").append(Build.VERSION.SECURITY_PATCH).append('\n');
        sb.append("build: ").append(Build.FINGERPRINT).append('\n');
        sb.append("abis: ").append(String.join(",", Build.SUPPORTED_ABIS));
        try { sb.append(", page size ").append(Os.sysconf(OsConstants._SC_PAGESIZE)); } catch (Throwable ignored) { }
        sb.append('\n');
        ActivityManager am = (ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        if (am != null) {
            ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
            am.getMemoryInfo(mi);
            sb.append(String.format(Locale.ROOT, "ram: %.2f GB total, %.2f GB available, low=%b; memoryClass %d MB, large %d MB\n",
                    mi.totalMem / 1e9, mi.availMem / 1e9, mi.lowMemory, am.getMemoryClass(), am.getLargeMemoryClass()));
        }
        try {
            android.os.StatFs fs = new android.os.StatFs(c.getExternalFilesDir(null).getPath());
            sb.append(String.format(Locale.ROOT, "storage free: %.2f GB\n", fs.getAvailableBytes() / 1e9));
        } catch (Throwable ignored) {
        }
        File root = new File(c.getExternalFilesDir(null), "game_root");
        sb.append("game_root: ").append(root.getPath()).append(" default.xex=")
          .append(new File(root, "default.xex").isFile() || new File(root, "Default.xex").isFile()).append('\n');
    }

    private static void exitInfo(Context c, StringBuilder sb) {
        if (Build.VERSION.SDK_INT < 30) {
            sb.append("(needs Android 11+)\n");
            return;
        }
        ActivityManager am = (ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        List<ApplicationExitInfo> list;
        try {
            list = am.getHistoricalProcessExitReasons(null, 0, 6);
        } catch (Throwable t) {
            sb.append("(unavailable: ").append(t).append(")\n");
            return;
        }
        int shown = 0;
        for (ApplicationExitInfo e : list) {
            boolean game = isGameProcess(c, e.getProcessName());
            if (!game && shown > 0) continue;
            sb.append(String.format(Locale.ROOT, "- %s pid %d %s: reason %s, status %d, importance %d, rss %d KB, pss %d KB\n  %s\n",
                    new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT).format(new Date(e.getTimestamp())),
                    e.getPid(), e.getProcessName(), reasonName(e.getReason()), e.getStatus(), e.getImportance(),
                    e.getRss(), e.getPss(), e.getDescription()));
            if (shown == 0 || game) {
                try (InputStream in = e.getTraceInputStream()) {
                    if (in != null) {
                        byte[] trace = readAll(in, 8 << 20);
                        if (e.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE) {
                            sb.append(Tombstone.format(trace));
                        } else {
                            sb.append(tailLines(new String(trace, StandardCharsets.UTF_8), 200));
                        }
                    }
                } catch (Throwable t) {
                    sb.append("  (trace unreadable: ").append(t).append(")\n");
                }
            }
            shown++;
            if (shown >= 4) break;
        }
        if (shown == 0) sb.append("(none recorded)\n");
    }

    static String reasonName(int r) {
        switch (r) {
            case 1: return "EXIT_SELF";
            case 2: return "SIGNALED";
            case 3: return "LOW_MEMORY";
            case 4: return "CRASH (Java)";
            case 5: return "CRASH_NATIVE";
            case 6: return "ANR";
            case 7: return "INITIALIZATION_FAILURE";
            case 8: return "PERMISSION_CHANGE";
            case 9: return "EXCESSIVE_RESOURCE_USAGE";
            case 10: return "USER_REQUESTED";
            case 11: return "USER_STOPPED";
            case 12: return "DEPENDENCY_DIED";
            case 13: return "OTHER";
            case 14: return "FREEZER";
            case 15: return "PACKAGE_STATE_CHANGE";
            case 16: return "PACKAGE_UPDATED";
            default: return "UNKNOWN(" + r + ")";
        }
    }

    static File newestGameLog(File logs) {
        File best = null;
        List<File> all = new ArrayList<>();
        collectLogs(logs, all, 0);
        for (File f : all) {
            if (best == null || f.lastModified() > best.lastModified()) best = f;
        }
        return best;
    }

    private static void collectLogs(File dir, List<File> out, int depth) {
        File[] children = dir.listFiles();
        if (children == null || depth > 2) return;
        for (File f : children) {
            if (f.isDirectory()) collectLogs(f, out, depth + 1);
            else if (f.getName().endsWith(".log")) out.add(f);
        }
    }

    private static String gpuLines(File log) {
        if (log == null) return "(no game log yet: the game stopped before its log started)\n";
        StringBuilder sb = new StringBuilder();
        String head = readHead(log, 512 * 1024);
        for (String line : head.split("\n")) {
            String l = line.toLowerCase(Locale.ROOT);
            if (l.contains("gpu:") || l.contains("vulkan") || l.contains("mali") || l.contains("preset")) {
                sb.append(line).append('\n');
                if (sb.length() > 6000) break;
            }
        }
        return orNone(sb.toString());
    }

    static String logcatDump() {
        try {
            Process p = new ProcessBuilder("logcat", "-d", "-v", "threadtime").redirectErrorStream(true).start();
            byte[] out;
            try (InputStream in = p.getInputStream()) { out = readAll(in, 16 << 20); }
            p.waitFor();
            return new String(out, StandardCharsets.UTF_8);
        } catch (Throwable t) {
            return "(logcat failed: " + t + ")\n";
        }
    }

    // ---------------------------------------------------------------------------------------------------------------
    // Share / Save to Downloads (fix/play-crash 2026-11-29)
    //
    // The report is ~600 KB and the logcat capture several MB. Anything put in an Intent extra or on the clipboard
    // goes through one binder transaction (about 1 MB for the whole process, UTF-16 for strings): a big EXTRA_TEXT
    // threw TransactionTooLargeException and killed the app on Share. Now the logs travel as one zip file behind a
    // content:// Uri (LogProvider, read grant per share) and EXTRA_TEXT carries only a short summary.
    // ---------------------------------------------------------------------------------------------------------------

    /** Upper bound for any text that goes through a binder transaction (EXTRA_TEXT, clipboard summary). */
    static final int SHARE_TEXT_MAX = 4000;
    static final String ZIP_NAME = "mk9_logs.zip";

    static File zipFile(Context c) { return new File(logsDir(c), ZIP_NAME); }

    /** The first lines of the report (summary, stage, stages), never more than SHARE_TEXT_MAX chars. */
    static String shortSummary(String report) {
        if (report == null) report = "";
        String s = report.length() > SHARE_TEXT_MAX - 200 ? report.substring(0, SHARE_TEXT_MAX - 200) : report;
        int cut = s.lastIndexOf('\n');
        if (report.length() > s.length() && cut > 0) s = s.substring(0, cut + 1);
        return s + (report.length() > s.length() ? "\n[... the full report and all logs are in the attached " + ZIP_NAME + "]\n" : "");
    }

    /** Writes logs/mk9_logs.zip: the report, stage.txt, stages.log, tombstone_guard.txt, crash.txt, the logcat
     *  captures and the newest game log (whatever of these exists). */
    static synchronized File buildZip(Context c, String report) throws IOException {
        File logs = logsDir(c);
        if (report != null && !report.isEmpty() && !reportFile(c).isFile()) writeText(reportFile(c), report, false);
        List<File> files = new ArrayList<>();
        for (String n : new String[] { "crash_report.txt", "stage.txt", "stages.log", "tombstone_guard.txt", "crash.txt",
                "logcat.txt", "logcat.final.txt", "logcat.txt.1", "logcat.txt.2", "logcat.txt.3", "logcat.prev.txt", "running.txt",
                "running.reported.txt", "perf.txt", "perf_samples.txt", "perf.prev.txt", "perf_samples.prev.txt" }) {
            File f = new File(logs, n);
            if (f.isFile()) files.add(f);
        }
        File gameLog = newestGameLog(logs);
        if (gameLog != null && !files.contains(gameLog)) files.add(gameLog);
        File tmp = new File(logs, ZIP_NAME + ".tmp");
        byte[] buf = new byte[65536];
        try (ZipOutputStream z = new ZipOutputStream(new FileOutputStream(tmp))) {
            for (File f : files) {
                z.putNextEntry(new ZipEntry(f.getName()));
                try (InputStream in = new FileInputStream(f)) {
                    int n;
                    while ((n = in.read(buf)) > 0) z.write(buf, 0, n);
                } catch (IOException e) {
                    z.write(("(" + e + ")\n").getBytes(StandardCharsets.UTF_8));
                }
                z.closeEntry();
            }
        }
        File out = zipFile(c);
        out.delete();
        if (!tmp.renameTo(out)) throw new IOException("rename " + tmp + " failed");
        return out;
    }

    static String stampedZipName() {
        return "mk9_logs_" + new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.ROOT).format(new Date()) + ".zip";
    }

    /** Share: zip on a background thread, then ACTION_SEND with the zip as a content:// stream and only a short
     *  summary as text. Every failure ends in a toast, never in a crash. */
    static void share(final Activity a, final String report) {
        final Handler ui = new Handler(Looper.getMainLooper());
        new Thread(() -> {
            File zip = null;
            Throwable err = null;
            try { zip = buildZip(a, report); } catch (Throwable t) { err = t; }
            final File fz = zip;
            final Throwable fe = err;
            ui.post(() -> {
                try {
                    Intent send = new Intent(Intent.ACTION_SEND);
                    send.putExtra(Intent.EXTRA_SUBJECT, "MK9 crash report");
                    send.putExtra(Intent.EXTRA_TEXT, shortSummary(report));
                    if (fz != null) {
                        Uri uri = LogProvider.uri(a, ZIP_NAME);
                        send.setType("application/zip");
                        send.putExtra(Intent.EXTRA_STREAM, uri);
                        send.setClipData(ClipData.newUri(a.getContentResolver(), ZIP_NAME, uri));
                        send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    } else {
                        send.setType("text/plain");
                        toast(a, "Could not zip the logs (" + fe + "); sharing the summary only");
                    }
                    Intent chooser = Intent.createChooser(send, "Share the crash report");
                    chooser.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    a.startActivity(chooser);
                } catch (Throwable t) {
                    toast(a, "Share failed: " + t + ". Use Save to Downloads instead.");
                }
            });
        }, "mk9-share").start();
    }

    /** Save to Downloads: the zip through MediaStore (API 29+, no permission), on a background thread. */
    static void saveToDownloads(final Activity a, final String report) {
        final Handler ui = new Handler(Looper.getMainLooper());
        new Thread(() -> {
            String msg;
            try {
                File zip = buildZip(a, report);
                String name = stampedZipName();
                ContentResolver cr = a.getContentResolver();
                ContentValues v = new ContentValues();
                v.put(MediaStore.MediaColumns.DISPLAY_NAME, name);
                v.put(MediaStore.MediaColumns.MIME_TYPE, "application/zip");
                v.put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS);
                v.put(MediaStore.MediaColumns.IS_PENDING, 1);
                Uri item = cr.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, v);
                if (item == null) throw new IOException("MediaStore insert returned null");
                try (java.io.OutputStream out = cr.openOutputStream(item); InputStream in = new FileInputStream(zip)) {
                    if (out == null) throw new IOException("no output stream for " + item);
                    byte[] buf = new byte[65536];
                    int n;
                    while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                } catch (Throwable t) {
                    try { cr.delete(item, null, null); } catch (Throwable ignored) { }
                    throw t;
                }
                ContentValues done = new ContentValues();
                done.put(MediaStore.MediaColumns.IS_PENDING, 0);
                cr.update(item, done, null, null);
                msg = "Saved to Downloads/" + name + " (" + (zip.length() / 1024) + " KB)";
            } catch (Throwable t) {
                msg = "Save failed: " + t;
            }
            final String m = msg;
            ui.post(() -> toast(a, m));
        }, "mk9-save").start();
    }

    static void toast(Context c, String m) {
        try { Toast.makeText(c, m, Toast.LENGTH_LONG).show(); } catch (Throwable ignored) { }
    }

    // ---------------------------------------------------------------------------------------------------------------
    // Small file helpers
    // ---------------------------------------------------------------------------------------------------------------

    static String tailLines(String s, int n) {
        if (s == null) return "";
        int pos = s.length();
        for (int i = 0; i < n && pos > 0; i++) pos = s.lastIndexOf('\n', pos - 2) + 1;
        return s.substring(Math.max(0, pos));
    }

    static String readTail(File f, int max) {
        if (f == null || !f.isFile()) return "";
        try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
            long len = r.length();
            long start = Math.max(0, len - max);
            byte[] b = new byte[(int) (len - start)];
            r.seek(start);
            r.readFully(b);
            return (start > 0 ? "[... " + start + " bytes before]\n" : "") + new String(b, StandardCharsets.UTF_8);
        } catch (IOException e) {
            return "(" + e + ")\n";
        }
    }

    static String readHead(File f, int max) {
        try (InputStream in = new FileInputStream(f)) {
            return new String(readAll(in, max), StandardCharsets.UTF_8);
        } catch (IOException e) {
            return "";
        }
    }

    static byte[] readAll(InputStream in, int max) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[65536];
        int n;
        while ((n = in.read(buf)) > 0) {
            out.write(buf, 0, n);
            if (out.size() > max) break;
        }
        return out.toByteArray();
    }

    static void writeText(File f, String s, boolean append) {
        try (FileOutputStream out = new FileOutputStream(f, append)) {
            out.write(s.getBytes(StandardCharsets.UTF_8));
            out.getFD().sync();
        } catch (IOException ignored) {
        }
    }
}
