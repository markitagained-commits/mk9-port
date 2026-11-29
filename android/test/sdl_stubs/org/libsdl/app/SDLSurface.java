// android-port (2026-11-28): CI only, never packaged. Matches the real org.libsdl.app.SDLSurface's class and
// superclass (public, extends SurfaceView, protected SDLSurface(Context)) so the stub SDLActivity.mSurface has
// the real field type.
package org.libsdl.app;

import android.content.Context;
import android.view.SurfaceView;

public class SDLSurface extends SurfaceView {
    protected SDLSurface(Context context) {
        super(context);
    }
}
