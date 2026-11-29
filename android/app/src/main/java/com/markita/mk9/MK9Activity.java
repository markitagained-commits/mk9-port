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
import android.view.Gravity;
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
        if (finishing) {
            // vc8: the profiler's summary and hot-spot samples before the process goes (logs/perf.txt).
            try { nativePerfFlush(); } catch (Throwable ignored) { }
            CrashReport.gameEnded(this);
        }
        super.onDestroy();
        if (finishing) {
            // This process exists only for the game: end it, so the next Play starts SDL and the game fresh (SDL's
            // activity refuses a second SDL_main in the same process and calls System.exit in onCreate).
            android.os.Process.killProcess(android.os.Process.myPid());
        }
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

    private final Handler overlayHandler = new Handler(Looper.getMainLooper());
    private TextView overlay;

    private void startPerformanceOverlay() {
        overlay = new TextView(this);
        overlay.setTextColor(Color.rgb(255, 240, 160));
        overlay.setShadowLayer(3f, 1f, 1f, Color.BLACK);
        overlay.setTextSize(12);
        overlay.setPadding(16, 8, 16, 8);
        overlay.setBackgroundColor(Color.argb(90, 0, 0, 0));
        overlay.setFocusable(false);
        overlay.setClickable(false);
        addContentView(overlay, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.START));
        overlayHandler.post(new Runnable() {
            @Override public void run() {
                updateOverlay();
                overlayHandler.postDelayed(this, 1000);
            }
        });
    }

    private void updateOverlay() {
        StringBuilder sb = new StringBuilder();
        try {
            sb.append(String.format(Locale.ROOT, "%.0f fps", nativeGameFps()));
        } catch (UnsatisfiedLinkError e) {
            sb.append("-- fps");
        }
        try {
            float[] st = nativeFrameStats();
            if (st != null && st.length == 3 && st[0] > 0) {
                sb.append(String.format(Locale.ROOT, "  %.1f ms  1%% low %.0f  >36ms %d", st[0], st[1], (int) st[2]));
            }
        } catch (UnsatisfiedLinkError ignored) {
        }
        try {
            float[] p = nativePerfStats();
            if (p != null && p.length == 6 && p[5] > 0 && p[0] > 0) {
                // Which of the three is the limit: the largest against the 16.7 ms budget.
                String limit;
                float gpu = p[4];
                if (p[1] <= 17.7f) limit = "on pace";
                else if (gpu >= 0 && gpu >= p[2] && gpu >= p[3]) limit = "GPU-bound";
                else if (p[3] >= p[2]) limit = "RENDER-bound";
                else limit = "GAME-bound";
                sb.append(String.format(Locale.ROOT, "\ngame %.1f ms | render %.1f ms | GPU %s | %s", p[2], p[3],
                        gpu >= 0 ? String.format(Locale.ROOT, "%.1f ms", gpu) : "n/a", limit));
            }
        } catch (UnsatisfiedLinkError ignored) {
        }
        long rssKb = residentKb();
        if (rssKb > 0) sb.append(String.format(Locale.ROOT, "  RAM %d MB", rssKb / 1024));
        Intent battery = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        if (battery != null) {
            int t = battery.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Integer.MIN_VALUE);
            if (t != Integer.MIN_VALUE) sb.append(String.format(Locale.ROOT, "  %.1f\u00B0C", t / 10f));
        }
        if (Build.VERSION.SDK_INT >= 29) {
            PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
            if (pm != null) {
                int st = pm.getCurrentThermalStatus();
                if (st >= PowerManager.THERMAL_STATUS_MODERATE) {
                    sb.append(st >= PowerManager.THERMAL_STATUS_SEVERE ? "  THROTTLING" : "  warm");
                }
            }
        }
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
