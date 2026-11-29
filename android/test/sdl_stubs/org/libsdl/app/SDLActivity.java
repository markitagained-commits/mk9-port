// android-port (2026-11-28): CI only. A stub with the members of SDL3's SDLActivity that MK9Activity uses, so CI can
// compile MK9Activity without SDL's fetched Java sources. Never packaged.
// 2026-11-28: every member here must match the real SDLActivity (classes.dex of the APK) exactly, type included:
// javac bakes the field's declared type into the field reference, and a wrong one is a NoSuchFieldError at run time
// (mSurface was declared SurfaceView here; the real field is SDLSurface, which crashed Play).
package org.libsdl.app;

import android.app.Activity;
import android.os.Bundle;

public class SDLActivity extends Activity {
    protected static SDLSurface mSurface;

    protected String[] getLibraries() {
        return new String[0];
    }

    @Override protected void onCreate(Bundle savedInstanceState) { super.onCreate(savedInstanceState); }

    @Override protected void onDestroy() { super.onDestroy(); }

    @Override public void onWindowFocusChanged(boolean hasFocus) { super.onWindowFocusChanged(hasFocus); }
}
