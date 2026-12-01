// android-port (2026-11-28): the game's activity. SDL's SDLActivity does the work (surface, input, audio, the
// native thread that runs SDL_main in libmain.so); this adds what a fighting game on a phone needs.
package com.markita.mk9;

import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.os.BatteryManager;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.style.ForegroundColorSpan;
import android.text.style.RelativeSizeSpan;
import android.text.style.StyleSpan;
import android.util.TypedValue;
import android.view.DisplayCutout;
import android.view.Gravity;
import android.view.MotionEvent;
import android.widget.Toast;
import android.widget.FrameLayout;
import android.widget.TextView;
import java.io.BufferedReader;
import java.io.FileReader;
import java.util.Locale;
import android.os.Build;
import android.os.Bundle;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.os.VibratorManager;
import android.view.Display;
import android.view.InputDevice;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

public class MK9Activity extends SDLActivity {
    private Vibrator vibrator;
    private VibrationEffect tick;

    @Override
    protected String[] getLibraries() {
        // SDL3 is linked statically into libmain.so (sdk/thirdparty/CMakeLists.txt: SDL_STATIC).
        return new String[] { "main" };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        // Before SDL loads libmain.so: the crash guard first (libmk9guard.so), then the marker and logcat capture.
        Guard.install(this);
        Guard.stage(this, "sdl_init", "loading libmain.so");
        CrashReport.gameStarting(this);
        overlayHandler.postDelayed(firstFrame, 2000);
        overlayHandler.postDelayed(keepLogcat, 10000);
        super.onCreate(savedInstanceState);
        // libmain.so is loaded now and SDL_main has not run yet: route its Vulkan swapchain creation through the
        // guard (Mali-G68 / Android 17 crashed in vkCreateSwapchainKHR on a format gralloc cannot back).
        Guard.hookVulkan(this);
        Window window = getWindow();
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        // Draw under the camera cut-out: the whole panel is the game.
        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams lp = window.getAttributes();
            lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            window.setAttributes(lp);
        }
        SharedPreferences settings = getSharedPreferences(SettingsActivity.PREFS, MODE_PRIVATE);
        // Clocks the device can hold for a long session instead of bursting and throttling (where supported); the
        // settings screen can turn it off.
        if (Build.VERSION.SDK_INT >= 24 && settings.getBoolean(SettingsActivity.PREF_SUSTAINED, true)) {
            try {
                window.setSustainedPerformanceMode(true);
            } catch (Throwable ignored) {
            }
        }
        preferHighestRefreshRate(window);
        // Touch events delivered as they arrive instead of batched to the next vsync (API 30+): lower touch latency
        // for the on-screen pad (rex/input/touch).
        if (Build.VERSION.SDK_INT >= 30 && mSurface != null) {
            mSurface.requestUnbufferedDispatch(InputDevice.SOURCE_TOUCHSCREEN);
        }
        hideSystemBars(window);

        if (Build.VERSION.SDK_INT >= 31) {
            VibratorManager vm = (VibratorManager) getSystemService(Context.VIBRATOR_MANAGER_SERVICE);
            vibrator = vm != null ? vm.getDefaultVibrator() : null;
        } else {
            vibrator = (Vibrator) getSystemService(Context.VIBRATOR_SERVICE);
        }
        if (vibrator != null && vibrator.hasVibrator() && Build.VERSION.SDK_INT >= 29) {
            tick = VibrationEffect.createPredefined(VibrationEffect.EFFECT_TICK);
        }
        if (settings.getBoolean(SettingsActivity.PREF_OVERLAY, SettingsActivity.overlayDefault(this))) {
            startPerformanceOverlay();
        }
        overlayHandler.postDelayed(thermalFeed, 3000);
    }

    // first_frame: the game reports presented frames (nativeGameFps, src/mk9_android_jni.cpp).
    private final Runnable firstFrame = new Runnable() {
        @Override public void run() {
            float fps = 0;
            try { fps = nativeGameFps(); } catch (Throwable ignored) { }
            if (fps > 0) Guard.stage(MK9Activity.this, "first_frame", String.format(java.util.Locale.ROOT, "%.0f fps", fps));
            else overlayHandler.postDelayed(this, 1000);
        }
    };

    private final Runnable keepLogcat = new Runnable() {
        @Override public void run() {
            CrashReport.keepLogcat(MK9Activity.this);
            overlayHandler.postDelayed(this, 10000);
        }
    };

    // vc8: the profiler's cpu line gets Android's thermal status and the battery temperature (logs/perf.txt).
    private final Runnable thermalFeed = new Runnable() {
        @Override public void run() {
            try {
                int status = -1;
                if (Build.VERSION.SDK_INT >= 29) {
                    PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
                    if (pm != null) status = pm.getCurrentThermalStatus();
                }
                float batteryC = -1000f;
                Intent battery = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
                if (battery != null) {
                    int t = battery.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Integer.MIN_VALUE);
                    if (t != Integer.MIN_VALUE) batteryC = t / 10f;
                }
                nativeSetThermal(status, batteryC);
            } catch (Throwable ignored) {
            }
            overlayHandler.postDelayed(this, 5000);
        }
    };

    @Override
    protected void onDestroy() {
        overlayHandler.removeCallbacks(keepLogcat);
        overlayHandler.removeCallbacks(firstFrame);
        overlayHandler.removeCallbacks(thermalFeed);
        boolean finishing = isFinishing();
        overlayHandler.removeCallbacks(threeFingerExport);
        if (finishing) {
            // vc8: the profiler's summary and hot-spot samples before the process goes (logs/perf.txt).
            try { nativePerfFlush(); } catch (Throwable ignored) { }
            // tester vc11: a copy of this run's logs in Downloads before the process ends (at most 6 s).
            final Context app = getApplicationContext();
            Thread t = new Thread(() -> CrashReport.exportToDownloads(app, "the game was closed", true), "mk9-exit-logs");
            t.start();
            try { t.join(6000); } catch (InterruptedException ignored) { }
            CrashReport.gameEnded(this);
        }
        super.onDestroy();
        if (finishing) {
            // This process exists only for the game: end it, so the next Play starts SDL and the game fresh (SDL's
            // activity refuses a second SDL_main in the same process and calls System.exit in onCreate).
            android.os.Process.killProcess(android.os.Process.myPid());
        }
    }

    // ---- tester vc11: logs export from inside the game ------------------------------------------------------------
    // Long-press the performance overlay, or hold three fingers on the top half of the screen for 1.2 s: the
    // profiler writes its pending data, a fresh report and a new zip are made, and the zip is saved to
    // Downloads/mk9_logs_<date>_<time>.zip. Going to the background saves Downloads/mk9_logs_auto_<date>_<time>.zip
    // (at most once a minute, newest 3 kept), and so does closing the game (onDestroy).

    private volatile boolean exporting;
    private long lastAutoExport;

    private void exportLogsNow(final String why) {
        if (exporting) return;
        exporting = true;
        performHapticTick();
        Toast.makeText(this, "Saving the current logs to Downloads...", Toast.LENGTH_SHORT).show();
        final Context app = getApplicationContext();
        new Thread(() -> {
            final String m = CrashReport.exportToDownloads(app, why, false);
            exporting = false;
            overlayHandler.post(() -> Toast.makeText(app, m, Toast.LENGTH_LONG).show());
        }, "mk9-game-logs").start();
    }

    private final Runnable threeFingerExport = () -> exportLogsNow("in-game 3-finger hold");
    private boolean threeFingerArmed;

    @Override
    public boolean dispatchTouchEvent(MotionEvent ev) {
        // Observes only: every event still goes to the game (super).
        try {
            int action = ev.getActionMasked();
            if (ev.getPointerCount() == 3 && (action == MotionEvent.ACTION_POINTER_DOWN || action == MotionEvent.ACTION_MOVE)) {
                float limit = getWindow().getDecorView().getHeight() * 0.45f;
                boolean top = limit > 0;
                for (int i = 0; i < 3; i++) top = top && ev.getY(i) < limit;
                if (top && !threeFingerArmed) {
                    threeFingerArmed = true;
                    overlayHandler.postDelayed(threeFingerExport, 1200);
                } else if (!top && threeFingerArmed) {
                    threeFingerArmed = false;
                    overlayHandler.removeCallbacks(threeFingerExport);
                }
            } else if (threeFingerArmed && (ev.getPointerCount() != 3 || action == MotionEvent.ACTION_CANCEL
                    || action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP)) {
                threeFingerArmed = false;
                overlayHandler.removeCallbacks(threeFingerExport);
            }
        } catch (Throwable ignored) {
        }
        return super.dispatchTouchEvent(ev);
    }

    @Override
    protected void onStop() {
        super.onStop();
        if (isFinishing()) return;  // onDestroy saves the exit copy
        long now = android.os.SystemClock.elapsedRealtime();
        if (now - lastAutoExport < 60000) return;
        lastAutoExport = now;
        final Context app = getApplicationContext();
        // After SDL's own background flush (pipeline cache save + samples, a thread of its own) has had a moment.
        new Thread(() -> {
            try { Thread.sleep(1500); } catch (InterruptedException ignored) { }
            CrashReport.exportToDownloads(app, "went to the background", true);
        }, "mk9-bg-logs").start();
    }

    // ---- Performance overlay (settings screen): game FPS, the app's resident memory, the phone's temperature ----

    /** Frames the game presented per second since the last call (src/mk9_android_jni.cpp). */
    private static native float nativeGameFps();

    /** {average frame ms, 1 % low fps, frames over 36 ms} of the last second (src/mk9_android_jni.cpp). */
    private static native float[] nativeFrameStats();

    /** vc8: {fps, frame ms, game thread ms, render thread ms, GPU ms (-1: none), profiler on} (mk9_android_jni.cpp). */
    private static native float[] nativePerfStats();
    private static native void nativePerfFlush();
    private static native void nativeSetThermal(int status, float batteryC);
    /** tester vc11: the game's render resolution, width << 16 | height (0 before the first frame). */
    private static native int nativeRenderSize();
    /** tester vc13: the swapchain (output) size, width << 16 | height. */
    private static native int nativeOutputSize();
    /** tester vc13: the last second's 3 most expensive kinds of GPU work, "ms name" per line. */
    private static native String nativeGpuTop();

    private final Handler overlayHandler = new Handler(Looper.getMainLooper());
    private TextView overlay;

    // tester vc11: top centre of the safe area (clear of the camera cut-out), below the touch pad's Back / Start
    // buttons (top centre, ~0.10 of the height at pad scale 1), bigger text (sp: follows the screen density and the
    // font size setting), white on a dark box. Long-press it to save the logs.
    private void startPerformanceOverlay() {
        overlay = new TextView(this);
        overlay.setTextColor(Color.WHITE);
        overlay.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        overlay.setTypeface(Typeface.create(Typeface.MONOSPACE, Typeface.BOLD));
        overlay.setGravity(Gravity.CENTER_HORIZONTAL);
        overlay.setIncludeFontPadding(false);
        float dp = getResources().getDisplayMetrics().density;
        overlay.setPadding(Math.round(10 * dp), Math.round(5 * dp), Math.round(10 * dp), Math.round(5 * dp));
        GradientDrawable box = new GradientDrawable();
        box.setColor(Color.argb(200, 0, 0, 0));
        box.setCornerRadius(8 * dp);
        box.setStroke(Math.max(1, Math.round(dp)), Color.argb(160, 255, 255, 255));
        overlay.setBackground(box);
        overlay.setFocusable(false);
        overlay.setOnLongClickListener(v -> { exportLogsNow("in-game overlay long-press"); return true; });
        addContentView(overlay, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.CENTER_HORIZONTAL));
        placeOverlay();
        overlayHandler.post(new Runnable() {
            @Override public void run() {
                updateOverlay();
                overlayHandler.postDelayed(this, 1000);
            }
        });
    }

    private int overlayW = -1, overlayH = -1, overlayL = -1, overlayR = -1, overlayT = -1;

    /** Margins from the display cut-out's safe insets and the window size (re-checked every update). */
    private void placeOverlay() {
        if (overlay == null) return;
        View decor = getWindow().getDecorView();
        int w = decor.getWidth(), h = decor.getHeight();
        int l = 0, r = 0, t = 0;
        if (Build.VERSION.SDK_INT >= 28) {
            WindowInsets in = decor.getRootWindowInsets();
            DisplayCutout cut = in != null ? in.getDisplayCutout() : null;
            if (cut != null) {
                l = cut.getSafeInsetLeft();
                r = cut.getSafeInsetRight();
                t = cut.getSafeInsetTop();
            }
        }
        if (w == overlayW && h == overlayH && l == overlayL && r == overlayR && t == overlayT) return;
        overlayW = w; overlayH = h; overlayL = l; overlayR = r; overlayT = t;
        FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) overlay.getLayoutParams();
        if (lp == null) return;
        lp.gravity = Gravity.TOP | Gravity.CENTER_HORIZONTAL;
        lp.leftMargin = l;   // centred inside the safe area: the 100 px left cut-out never covers it
        lp.rightMargin = r;
        lp.topMargin = t + Math.round(Math.max(h, 0) * 0.135f);  // below Back / Start
        overlay.setLayoutParams(lp);
    }

    private void updateOverlay() {
        placeOverlay();
        float fps = -1;
        try { fps = nativeGameFps(); } catch (UnsatisfiedLinkError ignored) { }
        SpannableStringBuilder sb = new SpannableStringBuilder();
        int start = sb.length();
        sb.append(fps >= 0 ? String.format(Locale.ROOT, "%.0f FPS", fps) : "-- FPS");
        sb.setSpan(new RelativeSizeSpan(1.5f), start, sb.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        sb.setSpan(new ForegroundColorSpan(fps >= 58 ? Color.rgb(120, 255, 120) : fps >= 45 ? Color.rgb(255, 220, 80)
                : Color.rgb(255, 100, 90)), start, sb.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        try {
            float[] st = nativeFrameStats();
            if (st != null && st.length == 3 && st[0] > 0) {
                sb.append(String.format(Locale.ROOT, "\nframe %.1f ms avg | 1%% low %.0f fps", st[0], st[1]));
                if (st[2] > 0) sb.append(String.format(Locale.ROOT, " | >36ms %d", (int) st[2]));
            }
        } catch (UnsatisfiedLinkError ignored) {
        }
        try {
            float[] p = nativePerfStats();
            if (p != null && p.length >= 6 && p[5] > 0 && p[0] > 0) {
                // Which of the three is the limit: the largest against the 16.7 ms budget.
                String limit;
                int color;
                float gpu = p[4];
                if (p[1] <= 17.7f) { limit = "ON PACE (60)"; color = Color.rgb(120, 255, 120); }
                else if (gpu >= 0 && gpu >= p[2] && gpu >= p[3]) { limit = "GPU-BOUND"; color = Color.rgb(255, 140, 90); }
                else if (p[3] >= p[2]) { limit = "RENDER-THREAD-BOUND"; color = Color.rgb(255, 200, 80); }
                else { limit = "GAME-THREAD-BOUND"; color = Color.rgb(255, 200, 80); }
                sb.append(String.format(Locale.ROOT, "\ngame %.1f | render %.1f | GPU %s ms", p[2], p[3],
                        gpu >= 0 ? String.format(Locale.ROOT, "%.1f", gpu) : "n/a"));
                // vc13: per-frame CPU of the render thread's parts, and the GPU split into game work / present pass.
                if (p.length >= 11) {
                    sb.append(String.format(Locale.ROOT, "\nCPU render %.1f (xlate %.1f, submit %.2f)", p[6], p[7], p[8]));
                    if (p[9] >= 0) {
                        sb.append(String.format(Locale.ROOT, "\nGPU work %.1f + present %.1f", p[9], p[10]));
                    }
                }
                sb.append('\n');
                start = sb.length();
                sb.append(limit);
                sb.setSpan(new ForegroundColorSpan(color), start, sb.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
                try {
                    String top = nativeGpuTop();
                    if (top != null && !top.isEmpty()) {
                        start = sb.length();
                        sb.append("\n").append(top);
                        sb.setSpan(new RelativeSizeSpan(0.85f), start, sb.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
                    }
                } catch (UnsatisfiedLinkError ignored) {
                }
            }
        } catch (UnsatisfiedLinkError ignored) {
        }
        StringBuilder last = new StringBuilder();
        try {
            int rs = nativeRenderSize();
            if (rs != 0) last.append(String.format(Locale.ROOT, "%dx%d", (rs >>> 16) & 0xffff, rs & 0xffff));
        } catch (UnsatisfiedLinkError ignored) {
        }
        try {
            int os = nativeOutputSize();  // vc13: the swapchain, scaled to the screen by the compositor
            if (os != 0) last.append(last.length() > 0 ? " -> " : "").append((os >>> 16) & 0xffff).append('x').append(os & 0xffff);
        } catch (UnsatisfiedLinkError ignored) {
        }
        if (overlayW > 0 && overlayH > 0) {
            last.append(last.length() > 0 ? " -> " : "").append(overlayW).append('x').append(overlayH);
        }
        try {  // vc13: the panel's refresh rate now (a 90 Hz panel left at 90 shows 60 fps pacing as 1-2 refreshes)
            android.view.Display d = getWindowManager().getDefaultDisplay();
            if (d != null) last.append(String.format(Locale.ROOT, " | %.0f Hz", d.getRefreshRate()));
        } catch (RuntimeException ignored) {
        }
        long rssKb = residentKb();
        if (rssKb > 0) last.append(String.format(Locale.ROOT, " | RAM %d MB", rssKb / 1024));
        Intent battery = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        if (battery != null) {
            int t = battery.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Integer.MIN_VALUE);
            if (t != Integer.MIN_VALUE) last.append(String.format(Locale.ROOT, " | %.1f\u00B0C", t / 10f));
        }
        if (Build.VERSION.SDK_INT >= 29) {
            PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
            if (pm != null) {
                int st = pm.getCurrentThermalStatus();
                if (st >= PowerManager.THERMAL_STATUS_MODERATE) {
                    last.append(st >= PowerManager.THERMAL_STATUS_SEVERE ? " | THROTTLING" : " | warm");
                }
            }
        }
        if (last.length() > 0) sb.append('\n').append(last);
        start = sb.length();
        sb.append(exporting ? "\nsaving logs..." : "\nhold here: save logs");
        sb.setSpan(new RelativeSizeSpan(0.8f), start, sb.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        sb.setSpan(new ForegroundColorSpan(Color.rgb(180, 180, 180)), start, sb.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        sb.setSpan(new StyleSpan(Typeface.BOLD), 0, sb.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        overlay.setText(sb);
    }

    /** VmRSS from /proc/self/status (cheap, no binder call). */
    private static long residentKb() {
        try (BufferedReader r = new BufferedReader(new FileReader("/proc/self/status"))) {
            String line;
            while ((line = r.readLine()) != null) {
                if (line.startsWith("VmRSS:")) {
                    return Long.parseLong(line.replaceAll("[^0-9]", ""));
                }
            }
        } catch (Exception ignored) {
        }
        return -1;
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            hideSystemBars(getWindow());
        }
    }

    /** Called from native code (rex::input::touch, SDL's event thread) on every on-screen press. Thread safe. */
    public void performHapticTick() {
        Vibrator v = vibrator;
        VibrationEffect e = tick;
        if (v != null && e != null) {
            v.vibrate(e);
        }
    }

    private static void hideSystemBars(Window window) {
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController c = window.getInsetsController();
            if (c != null) {
                c.hide(WindowInsets.Type.systemBars());
                c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            window.getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                    | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                    | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN);
        }
    }

    private static boolean isMultipleOf60(float hz) {
        float r = hz / 60f;
        return r >= 0.98f && Math.abs(r - Math.round(r)) < 0.02f;
    }

    // The highest display mode at the current resolution whose refresh is a multiple of 60 (the game's paced rate);
    // ANativeWindow_setFrameRate(60, FIXED_SOURCE) on the swapchain's window asks the same of the compositor.
    private void preferHighestRefreshRate(Window window) {
        if (Build.VERSION.SDK_INT < 23) {
            return;
        }
        Display display = getWindowManager().getDefaultDisplay();
        Display.Mode current = display.getMode();
        Display.Mode best = current;
        // android-port (2026-11-29): the game is paced at 60 fps, so only a refresh rate that is a multiple of 60
        // (60, 120) shows every frame for the same time; 90 Hz would alternate 1 and 2 refreshes per frame (judder).
        boolean bestEven = isMultipleOf60(current.getRefreshRate());
        for (Display.Mode m : display.getSupportedModes()) {
            if (m.getPhysicalWidth() != current.getPhysicalWidth()
                    || m.getPhysicalHeight() != current.getPhysicalHeight()) {
                continue;
            }
            boolean even = isMultipleOf60(m.getRefreshRate());
            if ((even && !bestEven) || (even == bestEven && m.getRefreshRate() > best.getRefreshRate())) {
                best = m;
                bestEven = even;
            }
        }
        WindowManager.LayoutParams lp = window.getAttributes();
        lp.preferredDisplayModeId = best.getModeId();
        window.setAttributes(lp);
    }
}
