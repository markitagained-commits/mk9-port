// fix/play-crash (2026-11-28): loads libmk9guard.so (android/guard/mk9guard.c) BEFORE libmain.so and writes the
// "last stage reached" breadcrumb (files/logs/stage.txt + stages.log). Also applies the GPU / low-RAM safety keys to
// mk9.toml before the game reads it (only keys the player has not set). Works with or without the native guard.
package com.markita.mk9;

import android.app.ActivityManager;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES20;
import android.os.Build;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

final class Guard {
    private Guard() {}
    static final String TAG = "mk9guard";
    private static boolean nativeOk;
    private static Context app;

    private static native void nativeInstall(String logsDir, String header);
    private static native void nativeStage(String stage, String detail);
    private static native void nativeHeader(String header);
    private static native String nativeHookVulkan();
    private static native void nativeConfigure(int vulkanHooks, boolean validationLayer);

    // Tester settings (SetupActivity, build 4), in the "mk9guard" preferences.
    static final String PREF_VK_HOOKS = "vk_hooks";          // 2 Full (default), 1 Minimal, 0 Off
    static final String PREF_VK_VALIDATION = "vk_validation"; // false (default)
    static final String[] HOOK_MODES = { "Off", "Minimal", "Full" };

    static int vulkanHooks(Context c) {
        int m = c.getSharedPreferences("mk9guard", Context.MODE_PRIVATE).getInt(PREF_VK_HOOKS, 2);
        return m < 0 || m > 2 ? 2 : m;
    }
    static boolean validationLayer(Context c) {
        return c.getSharedPreferences("mk9guard", Context.MODE_PRIVATE).getBoolean(PREF_VK_VALIDATION, false);
    }

    /** First thing in MK9Activity.onCreate (before SDL loads libmain.so). Safe to call more than once. */
    static synchronized void install(Context c) {
        app = c.getApplicationContext();
        if (nativeOk) return;
        try {
            System.loadLibrary("mk9guard");
            nativeInstall(CrashReport.logsDir(c).getPath(), header(c));
            nativeOk = true;
            // Hook mode and validation layer before libmain loads (the guard logs the active mode to stages.log).
            nativeConfigure(vulkanHooks(c), validationLayer(c));
        } catch (Throwable t) {
            Log.e(TAG, "libmk9guard not loaded: " + t);
            CrashReport.writeText(new File(CrashReport.logsDir(c), "stages.log"), "guard not loaded: " + t + "\n", true);
        }
    }

    static boolean loaded() { return nativeOk; }

    /** Right after SDL loaded libmain.so (MK9Activity.onCreate, before SDL_main runs): the guard patches libmain's
     *  dlsym import so the Vulkan entry points volk/SDL fetch go through the swapchain fix (mk9guard.c,
     *  "Vulkan swapchain hook"). The guard's watchdog thread also tries, in case this call is missed. */
    static void hookVulkan(Context c) {
        if (!nativeOk) return;
        try {
            String r = nativeHookVulkan();
            Log.i(TAG, "vulkan hook: " + r);
        } catch (Throwable t) {
            Log.e(TAG, "vulkan hook failed: " + t);
            CrashReport.writeText(new File(CrashReport.logsDir(c), "stages.log"), "vulkan hook failed: " + t + "\n", true);
        }
    }

    /** Stage breadcrumb: rewrites logs/stage.txt, appends logs/stages.log. */
    static void stage(Context c, String stage, String detail) {
        if (nativeOk) {
            try { nativeStage(stage, detail == null ? "" : detail); return; } catch (Throwable ignored) { }
        }
        File logs = CrashReport.logsDir(c);
        String t = new SimpleDateFormat("HH:mm:ss", Locale.ROOT).format(new Date());
        String line = stage + " " + t + (detail == null || detail.isEmpty() ? "" : " " + detail) + "\n";
        try (FileOutputStream o = new FileOutputStream(new File(logs, "stage.txt"))) {
            o.write(("stage=" + line).getBytes(StandardCharsets.UTF_8));
            o.getFD().sync();
        } catch (Exception ignored) { }
        CrashReport.writeText(new File(logs, "stages.log"), line, true);
        Log.i(TAG, "stage " + line.trim());
    }

    /** Device, SoC, GPU (cached from a GLES query), Vulkan level, RAM and the preset the game will pick. */
    static String header(Context c) {
        StringBuilder sb = new StringBuilder();
        sb.append("device: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append(" (").append(Build.DEVICE).append(")\n");
        sb.append("soc: ").append(Build.VERSION.SDK_INT >= 31 ? Build.SOC_MANUFACTURER + " " + Build.SOC_MODEL : "?")
          .append(" / board ").append(Build.BOARD).append(" / hw ").append(Build.HARDWARE).append('\n');
        sb.append("android: ").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT).append("), abis ")
          .append(String.join(",", Build.SUPPORTED_ABIS)).append('\n');
        SharedPreferences p = c.getSharedPreferences("mk9guard", Context.MODE_PRIVATE);
        sb.append("gpu: ").append(p.getString("gl_renderer", "?")).append(" | driver ").append(p.getString("gl_version", "?")).append('\n');
        sb.append("vulkan: ").append(vulkanLevel(c)).append('\n');
        sb.append("tester: Vulkan hooks ").append(HOOK_MODES[vulkanHooks(c)]).append(", validation layer ")
          .append(validationLayer(c) ? "on" : "off").append('\n');
        long ram = totalRam(c);
        sb.append(String.format(Locale.ROOT, "ram: %.2f GB\n", ram / 1073741824.0));
        String preset = "?";
        try { preset = new Mk9Config(c).get("mk9_quality_preset"); } catch (Throwable ignored) { }
        sb.append("preset: ").append(preset == null ? "auto" : preset).append(" (auto picks ").append(autoPreset(ram, socIds())).append(")\n");
        sb.append("game_root: ").append(GameFiles.describe(c)).append('\n');
        return sb.toString();
    }

    // Same list as kLowGpuSocs in app/src/mk9_android_presets.cpp, which makes the game's auto preset pick low
    // (480p, 30 fps, 256 MB GPU budget) on these SoCs whatever the RAM. Kept in step so the report says the same.
    static final String[] LOW_GPU_SOCS = { "mt6789", "mt6768", "mt6769", "mt6785", "mt6833", "mt6835", "s5e8535",
            "exynos850", "s5e3830", "sm6225", "sm4350", "sm4375", "ums9230", "mt6765" };

    static String socIds() {
        String soc = Build.VERSION.SDK_INT >= 31 ? Build.SOC_MODEL : "";
        return (soc + " " + Build.BOARD + " " + Build.HARDWARE).toLowerCase(Locale.ROOT);
    }

    static boolean knownLowGpu(String socIds) {
        for (String id : LOW_GPU_SOCS) if (socIds.contains(id)) return true;
        return false;
    }

    static String autoPreset(long ram, String socIds) {
        double gb = ram / 1073741824.0;
        if (gb <= 3.2) return "low + 3 GB limits";
        return gb <= 4.5 || knownLowGpu(socIds) ? "low (480p30, 256 MB)" : gb <= 6.5 ? "medium" : "high";
    }

    static long totalRam(Context c) {
        ActivityManager am = (ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        if (am == null) return 0;
        ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
        am.getMemoryInfo(mi);
        return mi.totalMem;
    }

    static String vulkanLevel(Context c) {
        PackageManager pm = c.getPackageManager();
        FeatureInfo[] fs = pm.getSystemAvailableFeatures();
        String ver = "none", lvl = "?";
        if (fs != null) for (FeatureInfo f : fs) {
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(f.name)) {
                ver = ((f.version >> 22) & 0x7f) + "." + ((f.version >> 12) & 0x3ff) + "." + (f.version & 0xfff);
            } else if (PackageManager.FEATURE_VULKAN_HARDWARE_LEVEL.equals(f.name)) {
                lvl = String.valueOf(f.version);
            }
        }
        return "API " + ver + ", level " + lvl;
    }

    /** One GLES query (main process, background thread), cached: the GPU name and driver string for reports. */
    static void probeGpu(Context c) {
        SharedPreferences p = c.getSharedPreferences("mk9guard", Context.MODE_PRIVATE);
        if (p.getString("gl_renderer", null) != null && p.getInt("gl_sdk", 0) == Build.VERSION.SDK_INT
                && Build.FINGERPRINT.equals(p.getString("gl_fp", ""))) return;
        EGLDisplay d = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        try {
            int[] v = new int[2];
            if (!EGL14.eglInitialize(d, v, 0, v, 1)) return;
            int[] attr = { EGL14.EGL_RENDERABLE_TYPE, 4 /* ES2 */, EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT, EGL14.EGL_NONE };
            EGLConfig[] cfg = new EGLConfig[1];
            int[] n = new int[1];
            if (!EGL14.eglChooseConfig(d, attr, 0, cfg, 0, 1, n, 0) || n[0] == 0) return;
            EGLContext ctx = EGL14.eglCreateContext(d, cfg[0], EGL14.EGL_NO_CONTEXT, new int[] { EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE }, 0);
            EGLSurface s = EGL14.eglCreatePbufferSurface(d, cfg[0], new int[] { EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE }, 0);
            EGL14.eglMakeCurrent(d, s, s, ctx);
            String r = GLES20.glGetString(GLES20.GL_RENDERER), ver = GLES20.glGetString(GLES20.GL_VERSION);
            EGL14.eglMakeCurrent(d, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
            EGL14.eglDestroySurface(d, s);
            EGL14.eglDestroyContext(d, ctx);
            p.edit().putString("gl_renderer", r).putString("gl_version", ver).putInt("gl_sdk", Build.VERSION.SDK_INT)
             .putString("gl_fp", Build.FINGERPRINT).apply();
        } catch (Throwable ignored) {
        } finally {
            EGL14.eglTerminate(d);
        }
    }

    /**
     * Safety keys written to mk9.toml before Play, only where the player has not set the key:
     * - vulkan_require_geometry_shader / vulkan_require_fill_mode_non_solid = false: the game's Vulkan device check
     *   (sdk/src/ui/vulkan/vulkan_device.cpp) otherwise rejects Mali GPUs (no geometry shaders) and Play fails.
     *   The renderer has fallback paths for both (primitive expansion, solid fill).
     * - 3 GB phones: smaller GPU budget and texture reserve, 30 fps (on top of the low preset's 480p).
     */
    static String applySafetyKeys(Context c) {
        StringBuilder done = new StringBuilder();
        try {
            Mk9Config cfg = new Mk9Config(c);
            boolean changed = false;
            String[][] gpu = { { "vulkan_require_geometry_shader", "false" }, { "vulkan_require_fill_mode_non_solid", "false" } };
            for (String[] kv : gpu) {
                if (cfg.get(kv[0]) == null) { cfg.set(kv[0], kv[1]); changed = true; done.append(kv[0]).append('=').append(kv[1]).append(' '); }
            }
            String preset = cfg.get("mk9_quality_preset");
            if ((preset == null || preset.equals("auto")) && totalRam(c) <= 3.2 * 1073741824.0) {
                String[][] low = { { "renut_resolution", "\"480p\"" }, { "mk9_fps_cap", "30" },
                        { "mk9_gpu_memory_budget_mb", "192" }, { "banjo_renut_textures_reserve_mb", "64" } };
                for (String[] kv : low) {
                    if (cfg.get(kv[0]) == null) { cfg.set(kv[0], kv[1]); changed = true; done.append(kv[0]).append('=').append(kv[1]).append(' '); }
                }
            }
            if (changed) cfg.save();
        } catch (Throwable t) {
            done.append("(mk9.toml not written: ").append(t).append(')');
        }
        return done.toString().trim();
    }
}
