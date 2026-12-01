// android-port (2026-11-28): graphics and performance settings, before the game starts. Every option is a mk9.toml key
// (Mk9Config) the game reads at start, except the two the activity applies itself (sustained performance, the
// performance overlay: SharedPreferences "settings", read by MK9Activity). Touch-first: one option a row, its choices
// as large toggle buttons. Saved when a choice is tapped.
//
// No 30 fps cap: MK9's logic runs at 60, a 30 cap changed the game's speed (owner, 2026-11-29).
// Not offered because the renderer has no such switch yet (docs/android.md, "Settings"): dynamic resolution, live
// resolution switching in game (no in-game menu on Android yet), texture max size, shadows off, bloom / depth of field / motion blur toggles (MK9's render
// targets for them are not identified yet), frames in flight other than 2, async shader compiles on Vulkan, big-core
// affinity.
package com.markita.mk9;

import android.app.Activity;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.Gravity;
import android.widget.Button;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;
import android.widget.Toast;

import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

public class SettingsActivity extends Activity {
    static final String PREFS = "settings";
    static final String PREF_SUSTAINED = "sustained_performance";
    static final String PREF_OVERLAY = "performance_overlay";

    private Mk9Config config;
    private LinearLayout list;

    /** One choice: what the button says, and the TOML literal (null: unset, the preset decides). */
    static final class Choice {
        final String label;
        final String value;
        Choice(String label, String value) { this.label = label; this.value = value; }
    }

    static Choice c(String label, String value) { return new Choice(label, value); }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        config = new Mk9Config(this);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(20), dp(16), dp(20), dp(24));
        col.setBackgroundColor(Color.rgb(16, 12, 12));

        LinearLayout top = new LinearLayout(this);
        top.setGravity(Gravity.CENTER_VERTICAL);
        TextView title = text("Graphics & performance", 22, Color.rgb(240, 200, 90));
        title.setTypeface(Typeface.DEFAULT_BOLD);
        top.addView(title, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        Button done = new Button(this);
        done.setText("Done");
        done.setAllCaps(false);
        done.setMinHeight(dp(52));
        done.setOnClickListener(v -> finish());
        top.addView(done);
        col.addView(top);
        col.addView(text("Applied the next time the game starts. \"Preset\" leaves the choice to the quality preset.",
                13, Color.rgb(150, 150, 150)));
        if (CrashReport.marker(this).isFile() && CrashReport.gameProcessRunning(this)) {
            col.addView(text("The game is running: changes are saved now and apply the next time it starts.", 13,
                    Color.rgb(240, 200, 90)));
        }

        list = col;
        section("Quality");
        option("Quality preset", "mk9_quality_preset", "auto", c("Auto", q("auto")), c("Lowest 360p", q("low")),
                c("Low 540p", q("low720")), c("Medium 720p", q("medium")), c("High 720p", q("high")));
        list.addView(text("Every preset runs at 60 fps (MK9's game logic is 60 Hz); lower presets lower the resolution "
                + "and the GPU memory instead. Lowest: 360p, 540p output, no anisotropic filtering.", 12,
                Color.rgb(150, 150, 150)));
        option("Internal resolution", "renut_resolution", null, c("Preset", null), c("360p", q("360p")),
                c("480p", q("480p")), c("540p", q("540p")), c("680p", q("680p")), c("720p", q("720p")), c("1080p", q("1080p")));
        list.addView(text("Takes effect the next time the game starts.", 12, Color.rgb(150, 150, 150)));
        option("Frame rate", "mk9_fps_cap", null, c("60 fps (paced)", null), c("Uncapped (testing)", "0"));
        option("Texture memory budget", "mk9_gpu_memory_budget_mb", null, c("Preset", null), c("192 MB", "192"),
                c("256 MB", "256"), c("320 MB", "320"), c("384 MB", "384"), c("512 MB", "512"), c("Driver", "0"));
        // vc13: "Off" is really off now (the game's own anisotropy too); "Game's own" was labelled Off before.
        option("Anisotropic filtering", "renut_anisotropic_filtering", null, c("Preset", null), c("Off", q("Off")),
                c("Game's own", q("Game")), c("2x", q("2x")), c("4x", q("4x")), c("8x", q("8x")));
        option("Output resolution", "mk9_output_resolution", null, c("Preset", null), c("540p", q("540p")),
                c("720p", q("720p")), c("900p", q("900p")), c("1080p", q("1080p")), c("Native", q("native")));
        list.addView(text("The size the picture is scaled to before the screen's own scaler stretches it to the panel. "
                + "Lower is cheaper for the GPU (the scan-out and the touch overlay are drawn at this size).", 12,
                Color.rgb(150, 150, 150)));
        option("Anti-aliasing (MSAA)", "sa2_renut_msaa", "0", c("Off", "0"), c("2x", "2"), c("4x", "4"));
        option("Shadow resolution", "renut_shadow_resolution", "Resolution", c("Console (1x)", q("1x")),
                c("Follow resolution", q("Resolution")), c("2x", q("2x")));
        option("Post-processing buffers", "renut_post_process_precision", "Game", c("8-bit (faster)", q("Game")),
                c("16-bit (cleaner glow)", q("High")));

        section("Screen");
        option("Picture", "display_mode", "fit", c("Fit (16:9, bars)", q("fit")), c("Zoom (fill, crop)", q("zoom")),
                c("Stretch", q("stretch")));

        section("Smoothness and latency");
        option("Vsync", "renut_vsync", "true", c("On", "true"), c("Off (tearing)", "false"));
        option("Present mode (with vsync)", "renut_present_mode", "mailbox", c("Mailbox (low latency)", q("mailbox")),
                c("FIFO (queued)", q("fifo")));
        option("Swapchain images", "sa2_renut_double_buffer", "false", c("3 (smoother)", "false"),
                c("2 (less latency)", "true"));
        list.addView(text("With 2 images a frame that misses a refresh waits a whole one and the GPU can sit idle "
                + "waiting for the display: keep 3 while the game is not at a steady 60.", 12, Color.rgb(150, 150, 150)));
        prefOption("Sustained performance mode", PREF_SUSTAINED, true,
                "Steady clocks for long sessions instead of bursts that throttle (where the phone supports it).");
        prefOption("FPS counter", PREF_OVERLAY, overlayDefault(this),
                "FPS, frame time (average, 1% low, frames over 36 ms), the app's memory and the phone's temperature; "
                + "with the profiler (tester): game thread / render thread / GPU ms a frame and which one limits.");

        section("On-screen controls");
        option("On-screen pad", "touch_controls", "auto", c("Auto", q("auto")), c("Always", q("on")),
                c("Off", q("off")));
        slider("Opacity", "touch_controls_opacity", 45, 5, 100, "%");
        slider("Size", "touch_controls_scale", 100, 50, 200, "%");
        // vc10: movement control and per-button mapping (each fighting button's Xbox 360 input).
        option("Movement", "touch_controls_movement", "joystick", c("Joystick (floating)", q("joystick")),
                c("D-pad (fixed, 8-way)", q("dpad")), c("Both", q("both")));
        list.addView(text("Button mapping: MK9's Xbox 360 defaults are X = Front Punch, Y = Back Punch, A = Front Kick, "
                + "B = Back Kick, RT = Block, RB = Throw, LB = Tag, LT = Flip Stance, LT+RT = X-Ray (enhanced specials: "
                + "the special's last button + Block). Change one only if you changed the same action in the game's own "
                + "controller setup.", 12, Color.rgb(150, 150, 150)));
        mapOption("Front Punch (FP)", "touch_map_fp", "X");
        mapOption("Back Punch (BP)", "touch_map_bp", "Y");
        mapOption("Front Kick (FK)", "touch_map_fk", "A");
        mapOption("Back Kick (BK)", "touch_map_bk", "B");
        mapOption("Block", "touch_map_block", "RT");
        mapOption("Throw", "touch_map_throw", "RB");
        mapOption("Tag", "touch_map_tag", "LB");
        mapOption("Flip Stance", "touch_map_flip", "LT");
        mapOption("X-Ray", "touch_map_xray", "LT+RT");

        section("Diagnostics");
        option("Log detail", "log_level", "warn", c("Normal", q("warn")), c("Detailed (info)", q("info")));

        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(Color.rgb(16, 12, 12));
        scroll.addView(col);
        setContentView(scroll);
    }

    static String q(String s) { return Mk9Config.quote(s); }

    /** vc10: one on-screen fighting button's Xbox input (touch_map_* in mk9.toml); the default first. */
    private void mapOption(String label, String key, String def) {
        String[] inputs = {"X", "Y", "A", "B", "LB", "RB", "LT", "RT", "LT+RT"};
        java.util.List<Choice> choices = new java.util.ArrayList<>();
        choices.add(c(def + " (default)", q(def)));
        for (String in : inputs) {
            if (!in.equals(def)) choices.add(c(in, q(in)));
        }
        option(label, key, def, choices.toArray(new Choice[0]));
    }

    /** vc8: the tester shows the FPS counter (with the profiler's bottleneck line) unless it was turned off. */
    static boolean overlayDefault(android.content.Context c) {
        return c.getPackageName().endsWith(".tester");
    }

    private void save() {
        try {
            config.save();
        } catch (IOException e) {
            Toast.makeText(this, "Could not save mk9.toml: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }
    }

    private void section(String name) {
        TextView t = text(name, 17, Color.rgb(240, 200, 90));
        t.setTypeface(Typeface.DEFAULT_BOLD);
        t.setPadding(0, dp(20), 0, dp(4));
        list.addView(t);
    }

    /** A row of toggle buttons; defaultValue is the literal the game uses when the key is not set. */
    private void option(String label, String key, String defaultValue, Choice... choices) {
        list.addView(text(label, 15, Color.rgb(230, 230, 230)));
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        List<Button> buttons = new ArrayList<>();
        for (Choice ch : choices) {
            Button b = new Button(this);
            b.setText(ch.label);
            b.setAllCaps(false);
            b.setMinHeight(dp(48));
            b.setMinWidth(dp(72));
            b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
            buttons.add(b);
            row.addView(b);
        }
        Runnable paint = () -> {
            String now = config.get(key);
            for (int i = 0; i < choices.length; i++) {
                String v = choices[i].value == null ? null : unquote(choices[i].value);
                boolean on = now == null ? (v == null || (defaultValue != null && v.equals(defaultValue)
                        && !hasUnsetChoice(choices))) : now.equals(v);
                style(buttons.get(i), on);
            }
        };
        for (int i = 0; i < choices.length; i++) {
            final Choice ch = choices[i];
            buttons.get(i).setOnClickListener(v -> {
                config.set(key, ch.value);
                save();
                paint.run();
            });
        }
        paint.run();
        HorizontalScrollView h = new HorizontalScrollView(this);
        h.addView(row);
        list.addView(h);
    }

    private static boolean hasUnsetChoice(Choice[] choices) {
        for (Choice ch : choices) if (ch.value == null) return true;
        return false;
    }

    private static String unquote(String v) {
        return v.length() >= 2 && v.startsWith("\"") ? v.substring(1, v.length() - 1) : v;
    }

    private void prefOption(String label, String pref, boolean def, String help) {
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        list.addView(text(label, 15, Color.rgb(230, 230, 230)));
        LinearLayout row = new LinearLayout(this);
        Button on = new Button(this), off = new Button(this);
        on.setText("On");
        off.setText("Off");
        for (Button b : new Button[] { on, off }) {
            b.setAllCaps(false);
            b.setMinHeight(dp(48));
            b.setMinWidth(dp(72));
            row.addView(b);
        }
        Runnable paint = () -> {
            boolean v = p.getBoolean(pref, def);
            style(on, v);
            style(off, !v);
        };
        on.setOnClickListener(v -> { p.edit().putBoolean(pref, true).apply(); paint.run(); });
        off.setOnClickListener(v -> { p.edit().putBoolean(pref, false).apply(); paint.run(); });
        paint.run();
        list.addView(row);
        list.addView(text(help, 12, Color.rgb(150, 150, 150)));
    }

    private void slider(String label, String key, int def, int min, int max, String unit) {
        String cur = config.get(key);
        int value = def;
        try {
            if (cur != null) value = Integer.parseInt(cur);
        } catch (NumberFormatException ignored) {
        }
        TextView t = text(label + ": " + value + unit, 15, Color.rgb(230, 230, 230));
        list.addView(t);
        SeekBar bar = new SeekBar(this);
        bar.setMax(max - min);
        bar.setProgress(value - min);
        bar.setMinimumHeight(dp(40));
        bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar s, int p, boolean fromUser) {
                t.setText(label + ": " + (p + min) + unit);
            }
            @Override public void onStartTrackingTouch(SeekBar s) {}
            @Override public void onStopTrackingTouch(SeekBar s) {
                config.set(key, Integer.toString(s.getProgress() + min));
                save();
            }
        });
        list.addView(bar, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(44)));
    }

    private void style(Button b, boolean selected) {
        GradientDrawable bg = new GradientDrawable();
        bg.setCornerRadius(dp(10));
        bg.setColor(selected ? Color.rgb(170, 30, 30) : Color.rgb(48, 40, 40));
        bg.setStroke(dp(1), selected ? Color.rgb(240, 200, 90) : Color.rgb(80, 70, 70));
        b.setBackground(bg);
        b.setTextColor(selected ? Color.WHITE : Color.rgb(200, 200, 200));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.setMargins(0, dp(4), dp(8), dp(4));
        b.setLayoutParams(lp);
        b.setPadding(dp(14), 0, dp(14), 0);
    }

    private TextView text(String s, int sp, int color) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        t.setTextColor(color);
        t.setPadding(0, dp(8), 0, 0);
        return t;
    }

    private int dp(float v) {
        return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics());
    }

    @Override
    protected void onPause() {
        super.onPause();
        save();
    }
}
