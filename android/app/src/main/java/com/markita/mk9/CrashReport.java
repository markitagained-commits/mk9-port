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
            // -r: rotate at 4 MB, -n: keep 3 rotated files. Own UID only (what an app may read).
            logcat = new ProcessBuilder("logcat", "-v", "threadtime", "-f", logcatFile.getPath(), "-r", "4096",
                    "-n", "3").redirectErrorStream(true).start();
        } catch (Throwable ignored) {
            logcat = null;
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
                    if (e.getProcessName() == null || !e.getProcessName().endsWith(GAME_PROCESS_SUFFIX)) continue;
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
        sb.append("=== MK9 crash report ").append(now()).append(" ===\n");
        sb.append("marker: ").append(readTail(marker(c), 512).trim()).append('\n');
        device(c, sb);
        sb.append("\n=== System exit record (game process) ===\n");
        exitInfo(c, sb);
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
        sb.append("\n=== logs/logcat.txt written by the game process (tail) ===\n");
        sb.append(orNone(readTail(cap, 96 * 1024)));
        String text = sb.toString();
        writeText(reportFile(c), text, false);
        File m = marker(c);
        File seen = new File(logs, "running.reported.txt");
        seen.delete();
        m.renameTo(seen);
        return text;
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
            boolean game = e.getProcessName() != null && e.getProcessName().endsWith(GAME_PROCESS_SUFFIX);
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
