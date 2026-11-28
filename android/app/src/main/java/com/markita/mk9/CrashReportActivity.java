// android-port (2026-11-28): "Last run crashed" screen (main process). Shows the report CrashReport.build() wrote to
// files/logs/crash_report.txt; Copy puts it on the clipboard, Share sends it as text plus the full file as an
// attachment (LogProvider), so it can be pasted or attached in a chat without a PC.
package com.markita.mk9;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.View;
import android.widget.Button;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

public class CrashReportActivity extends Activity {
    static final String EXTRA_VIEW_ONLY = "view_only";
    /** Clipboard and EXTRA_TEXT go through a binder transaction (about 1 MB for everything): keep them well under. */
    private static final int SHARE_TEXT_MAX = 200 * 1024;

    private String report = "";
    private TextView text;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        boolean viewOnly = getIntent().getBooleanExtra(EXTRA_VIEW_ONLY, false);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setBackgroundColor(Color.rgb(16, 12, 12));
        col.setPadding(dp(16), dp(12), dp(16), dp(12));

        TextView title = new TextView(this);
        title.setText(viewOnly ? "Last crash report" : "Last run crashed");
        title.setTextColor(Color.rgb(255, 110, 90));
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 22);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        col.addView(title);

        TextView hint = new TextView(this);
        hint.setText("Tap Copy and paste it into the chat, or Share and pick the chat app (it attaches the full "
                + "report file).");
        hint.setTextColor(Color.rgb(200, 200, 200));
        hint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        col.addView(hint);

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.addView(button("Copy", v -> copy()));
        row.addView(button("Share", v -> share()));
        row.addView(button("Back", v -> finish()));
        col.addView(row);

        text = new TextView(this);
        text.setTextColor(Color.rgb(220, 220, 220));
        text.setTypeface(Typeface.MONOSPACE);
        text.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        text.setTextIsSelectable(true);
        text.setText("Collecting the logs...");
        HorizontalScrollView h = new HorizontalScrollView(this);
        h.addView(text);
        ScrollView v = new ScrollView(this);
        v.addView(h);
        col.addView(v, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));
        setContentView(col);

        Handler ui = new Handler(Looper.getMainLooper());
        new Thread(() -> {
            String r;
            try {
                r = viewOnly ? CrashReport.readTail(CrashReport.reportFile(this), 4 << 20) : CrashReport.build(this);
            } catch (Throwable t) {
                r = "Building the report failed: " + t;
            }
            final String fr = r;
            ui.post(() -> {
                report = fr;
                // A TextView with megabytes of text is slow: the screen shows the first part, Copy/Share carry more.
                text.setText(fr.length() > 120000 ? fr.substring(0, 120000) + "\n[... more in Copy / Share]" : fr);
            });
        }, "mk9-crash-report").start();
    }

    private String shareText() {
        if (report.length() <= SHARE_TEXT_MAX) return report;
        return report.substring(0, SHARE_TEXT_MAX - 2000) + "\n[... cut here; the attached crash_report.txt has "
                + "everything]\n";
    }

    private void copy() {
        ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
        try {
            cm.setPrimaryClip(ClipData.newPlainText("MK9 crash report", shareText()));
            Toast.makeText(this, "Copied", Toast.LENGTH_SHORT).show();
        } catch (Throwable t) {
            Toast.makeText(this, "Copy failed: " + t.getMessage(), Toast.LENGTH_LONG).show();
        }
    }

    private void share() {
        Intent send = new Intent(Intent.ACTION_SEND);
        send.setType("text/plain");
        send.putExtra(Intent.EXTRA_SUBJECT, "MK9 crash report");
        String t = shareText();
        if (t.length() > 60000) t = t.substring(0, 60000) + "\n[... full report attached]\n";
        send.putExtra(Intent.EXTRA_TEXT, t);
        Uri uri = Uri.parse("content://" + LogProvider.AUTHORITY + "/crash_report.txt");
        send.putExtra(Intent.EXTRA_STREAM, uri);
        send.setClipData(ClipData.newRawUri("crash_report.txt", uri));
        send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try {
            startActivity(Intent.createChooser(send, "Share the crash report"));
        } catch (Throwable e) {
            Toast.makeText(this, "Share failed: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }
    }

    private int dp(float v) {
        return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics());
    }

    private Button button(String label, View.OnClickListener l) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 18);
        b.setOnClickListener(l);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        lp.setMargins(dp(4), dp(8), dp(4), dp(8));
        b.setLayoutParams(lp);
        return b;
    }
}
