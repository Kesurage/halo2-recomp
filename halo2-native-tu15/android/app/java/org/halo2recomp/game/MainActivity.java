package org.halo2recomp.game;

import android.os.Bundle;
import android.view.WindowManager;
import org.libsdl.app.SDLActivity;

/* SDL2's activity running libmain.so (the game; SDL2 is linked into it statically). */
public class MainActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        return new String[] { "main" };
    }

    @Override
    protected void onCreate(Bundle state) {
        {   /* the whole screen, the camera cutout's edge too (a phone kept a 77-pixel strip free of it) */
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(lp);
        }
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);   /* no screen-off mid-match */
        getExternalFilesDir(null);                                              /* creates the install folder */
    }
}
