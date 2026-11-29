// fix/play-crash (2026-11-28): the crash report as a full-screen dialog on the first screen (works in a repacked APK
// whose manifest has no CrashReportActivity). One summary line, then the details; Copy (short text), Share (all the
// logs as one zip through LogProvider) and Save to Downloads (the same zip through MediaStore). 2026-11-29: Share no
// longer puts the report in EXTRA_TEXT (a 614 KB report threw TransactionTooLargeException and killed the app).
package com.markita.mk9;

import android.app.Activity;
import android.app.Dialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

final class CrashReportDialog {
    private CrashReportDialog() {}
    private static final int COPY_MAX = 64 * 1024;

    static void show(Activity a, boolean viewOnly) {
        Dialog d = new Dialog(a, android.R.style.Theme_Material_NoActionBar_Fullscreen);
        LinearLayout col = new LinearLayout(a);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setBackgroundColor(Color.rgb(16, 12, 12));
        int pad = (int) (12 * a.getResources().getDisplayMetrics().density);
        col.setPadding(pad, pad, pad, pad);
        TextView title = new TextView(a);
        title.setText(viewOnly ? "Logs / last crash report" : "Last run crashed");
        title.setTextColor(Color.rgb(255, 110, 90));
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        col.addView(title);
        TextView summary = new TextView(a);
        summary.setTextColor(Color.WHITE);
        summary.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        summary.setTextIsSelectable(true);
        col.addView(summary);
        // tester vc11: when the profiler last wrote, so it is plain whether the zip will hold the current run.
        TextView live = new TextView(a);
        live.setTextColor(Color.rgb(150, 230, 150));
        live.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        live.setTypeface(Typeface.MONOSPACE);
        live.setText(CrashReport.liveStatus(a) + "\nShare / Save always build a NEW zip (mk9_logs_<date>_<time>.zip) from these files.");
        col.addView(live);
        LinearLayout row = new LinearLayout(a);
        final String[] report = { "" };
        row.addView(button(a, "Copy", () -> copy(a, report[0])));
        row.addView(button(a, "Share", () -> share(a, report[0])));
        row.addView(button(a, "Save to Downloads", () -> save(a, report[0])));
        row.addView(button(a, "Close", d::dismiss));
        col.addView(row);
        ScrollView sv = new ScrollView(a);
        TextView text = new TextView(a);
        text.setTextColor(Color.rgb(215, 215, 215));
        text.setTypeface(Typeface.MONOSPACE);
        text.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        text.setTextIsSelectable(true);
        text.setText("Collecting the logs...");
        sv.addView(text);
        col.addView(sv, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));
        d.setContentView(col);
        d.show();
        Handler ui = new Handler(Looper.getMainLooper());
        new Thread(() -> {
            String r;
            try {
                // tester vc11: the logs view always builds a fresh report from the live files (vc10 showed the
                // crash_report.txt of the last crash after every clean exit) and never consumes the running marker.
                if (viewOnly) CrashReport.snapshotNative("logs view");
                r = viewOnly ? CrashReport.build(a, false) : CrashReport.build(a);
            } catch (Throwable t) {
                r = "Report failed: " + t;
            }
            final String fr = r;
            report[0] = fr;
            ui.post(() -> {
                live.setText(CrashReport.liveStatus(a) + "\nShare / Save always build a NEW zip (mk9_logs_<date>_<time>.zip) from these files.");
                summary.setText(fr.split("\n", 2)[0]);
                text.setText(fr.length() > 120000 ? fr.substring(0, 120000) + "\n[... more in Copy / Share]" : fr);
            });
        }, "mk9-report").start();
    }

    private static Button button(Context c, String label, Runnable r) {
        Button b = new Button(c);
        b.setText(label);
        b.setAllCaps(false);
        b.setOnClickListener(v -> r.run());
        return b;
    }

    private static String cut(String s) { return s.length() > COPY_MAX ? s.substring(0, COPY_MAX) + "\n[cut: Share or Save to Downloads has everything]" : s; }

    private static void copy(Context c, String s) {
        try {
            ((ClipboardManager) c.getSystemService(Context.CLIPBOARD_SERVICE)).setPrimaryClip(ClipData.newPlainText("MK9 crash report", cut(s)));
            Toast.makeText(c, "Copied. Paste it into the chat.", Toast.LENGTH_SHORT).show();
        } catch (Throwable t) {
            Toast.makeText(c, "Copy failed: " + t.getMessage(), Toast.LENGTH_LONG).show();
        }
    }

    private static void share(Activity a, String s) {
        try {
            CrashReport.share(a, s);
        } catch (Throwable t) {
            CrashReport.toast(a, "Share failed: " + t);
        }
    }

    private static void save(Activity a, String s) {
        try {
            CrashReport.saveToDownloads(a, s);
        } catch (Throwable t) {
            CrashReport.toast(a, "Save failed: " + t);
        }
    }
}
