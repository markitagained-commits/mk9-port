// android-port (2026-11-28): the game's activity. SDL's SDLActivity does the work (surface, input, audio, the
// native thread that runs SDL_main in libmain.so); this adds what a fighting game on a phone needs.
package com.markita.mk9;

import android.content.Context;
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
        super.onCreate(savedInstanceState);
        Window window = getWindow();
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        // Draw under the camera cut-out: the whole panel is the game.
        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams lp = window.getAttributes();
            lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            window.setAttributes(lp);
        }
        // Clocks the device can hold for a long session instead of bursting and throttling (where supported).
        if (Build.VERSION.SDK_INT >= 24) {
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

    // 90/120 Hz panels: the highest mode at the current resolution, so a 60 fps game is shown with less wait for
    // the next refresh (the game still runs at its own 60 or the preset's 30).
    private void preferHighestRefreshRate(Window window) {
        if (Build.VERSION.SDK_INT < 23) {
            return;
        }
        Display display = getWindowManager().getDefaultDisplay();
        Display.Mode current = display.getMode();
        Display.Mode best = current;
        for (Display.Mode m : display.getSupportedModes()) {
            if (m.getPhysicalWidth() == current.getPhysicalWidth()
                    && m.getPhysicalHeight() == current.getPhysicalHeight()
                    && m.getRefreshRate() > best.getRefreshRate()) {
                best = m;
            }
        }
        WindowManager.LayoutParams lp = window.getAttributes();
        lp.preferredDisplayModeId = best.getModeId();
        window.setAttributes(lp);
    }
}
