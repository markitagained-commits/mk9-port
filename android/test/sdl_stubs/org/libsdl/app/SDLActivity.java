// android-port (2026-11-28): CI only. A stub with the members of SDL3's SDLActivity that MK9Activity uses, so CI can
// compile MK9Activity without SDL's fetched Java sources. Never packaged.
package org.libsdl.app;

import android.app.Activity;
import android.view.SurfaceView;

public class SDLActivity extends Activity {
    protected static SurfaceView mSurface;

    protected String[] getLibraries() {
        return new String[0];
    }
}
