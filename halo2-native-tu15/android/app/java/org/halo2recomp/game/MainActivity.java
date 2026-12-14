package org.halo2recomp.game;

import android.app.Dialog;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.TextView;
import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLControllerManager;

/* SDL2's activity running libmain.so (the game; SDL2 is linked into it statically), and the settings menu (the PC's
 * F1 menu): opened by the system Back button or a controller's Back held with Start (app_menu.c). */
public class MainActivity extends SDLActivity {
    private static MainActivity sSelf;
    private SettingsMenu mMenu;

    /* app_menu.c */
    static native void nativeMenuShown(boolean on);
    static native String nativeSettingsGet();
    static native void nativeSettingSet(String name, int value);
    static native void nativeQuitGame();
    /* app_texpack.c: the hi-res texture pack installer (TexturePackJob) */
    static native String nativeTexPackParts();
    static native String nativeInstallDir();
    static native String nativeTexUnpack(String archive, String dest);
    static native long nativeTexUnpacked(boolean reset);
    static native void nativeTexStop();
    static native void nativeTexInstalled();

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
        {   /* game files on a removable card (copied in on a PC): the native side runs from that folder (app_android.c) */
            java.io.File[] dirs = getExternalFilesDirs(null);   /* also creates the app's folder on each volume */
            for (int i = 1; dirs != null && i < dirs.length; i++)
                if (dirs[i] != null && new java.io.File(dirs[i], "game_files/default.xbe").exists()) {
                    try { android.system.Os.setenv("H2_CARD_DIR", dirs[i].getAbsolutePath(), true); }
                    catch (android.system.ErrnoException e) { }
                    break;
                }
        }
        super.onCreate(state);
        sSelf = this;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);   /* no screen-off mid-match */
    }

    /* The menu takes the window focus: SDL would take that as the app going to the background (the game's window
     * let go, sound paused). The game keeps running under the menu instead (app_menu.c pauses a campaign itself). */
    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        if (!hasFocus && mMenu != null && mMenu.isShowing()) return;
        super.onWindowFocusChanged(hasFocus);
    }

    /* from the game's SDL thread (app_menu.c app_menu_request) */
    public static void openMenu() {
        final MainActivity a = sSelf;
        if (a == null) return;
        a.runOnUiThread(() -> {
            if (a.mMenu != null && a.mMenu.isShowing()) return;
            a.mMenu = new SettingsMenu(a);
            Window w = a.mMenu.getWindow();
            /* added without focus so the system bars stay hidden, given the game's full-screen look, then focus */
            if (w != null) w.addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE);
            a.mMenu.show();
            if (w != null) {
                w.getDecorView().setSystemUiVisibility(a.getWindow().getDecorView().getSystemUiVisibility());
                w.clearFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE);
            }
        });
    }

    /* ======================================================================================================== */
    /* The menu: a row per setting (left/right change it), Resume, Quit game. Controller: D-pad or left stick to   */
    /* move, A to choose, B / Back / Start to close. Touch: tap a setting's left or right half, or a button.       */
    /* ======================================================================================================== */
    static final class Row {
        String key, label, help;
        int value, lo, hi, step;
        TextView view;
        boolean action;
    }

    static final class SettingsMenu extends Dialog {
        private static final int C_PANEL = 0xF00A1A33, C_EDGE = 0xFF4A7BC0, C_TITLE = 0xFFDDEBFF,
                C_TEXT = 0xFFB8CCE8, C_SEL_BG = 0xFF2A5A9A, C_SEL_TEXT = 0xFFFFFFFF, C_HELP = 0xFF8FB0D8;
        private final MainActivity mAct;
        private final java.util.ArrayList<Row> mRows = new java.util.ArrayList<>();
        private int mSel;
        private boolean mQuitAsk;
        private TextView mHelp;
        private long mStickAt;
        private Runnable mTick;
        private boolean mPackAsk;

        SettingsMenu(MainActivity a) {
            super(a);
            mAct = a;
            requestWindowFeature(Window.FEATURE_NO_TITLE);
            setCanceledOnTouchOutside(true);
        }

        private float dp(float v) {
            return TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getContext().getResources().getDisplayMetrics());
        }

        private static String label(String key) {
            switch (key) {
            case "resolution": return "Resolution";
            case "hires_textures": return "Hi-res textures";
            case "fov": return "Field of view";
            case "center_crosshair": return "Centred crosshair";
            case "motion_blur": return "Motion blur";
            case "cutscene_fill": return "Full-screen cutscenes";
            default: return key;
            }
        }

        private static String help(String key) {
            switch (key) {
            case "resolution": return "How sharp the 3D view is: 1x is the Xbox's own size made wider. Higher costs more GPU; "
                    + "the game steps down by itself if the GPU falls behind.";
            case "hires_textures": return "On: the texture pack's sharper textures (the pack goes in the game's "
                    + "textures folder). They load in the background, so a new area shows the game's own for a moment.";
            case "fov": return "How wide the view is, in degrees across a 4:3 picture. 70 is the game's own.";
            case "center_crosshair": return "On: the view looks where you aim, so the crosshair is in the middle of the screen. "
                    + "Off: the game's own, a little below the middle.";
            case "motion_blur": return "Blurs the world as the camera turns. The HUD and your weapon stay sharp.";
            case "cutscene_fill": return "On: cutscenes fill the screen (their black bars fall outside it). Off: the game's own bars.";
            default: return "";
            }
        }

        private static String valueText(Row r) {
            switch (r.key) {
            case "resolution": {
                int v = r.value;
                return (v % 100 == 0 ? String.valueOf(v / 100) : String.format(java.util.Locale.US, "%.1f", v / 100.0)) + "x";
            }
            case "fov": return r.value + "°" + (r.value == 70 ? " (game's own)" : "");
            default: return r.value != 0 ? "On" : "Off";
            }
        }

        @Override
        protected void onCreate(Bundle state) {
            super.onCreate(state);
            Window w = getWindow();
            w.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
            w.addFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND);
            w.setDimAmount(0.45f);

            for (String part : nativeSettingsGet().split(";")) {
                int eq = part.indexOf('=');
                if (eq <= 0) continue;
                String[] v = part.substring(eq + 1).split(",");
                if (v.length < 4) continue;
                Row r = new Row();
                r.key = part.substring(0, eq);
                r.label = label(r.key);
                r.help = help(r.key);
                r.value = Integer.parseInt(v[0]);
                r.lo = Integer.parseInt(v[1]);
                r.hi = Integer.parseInt(v[2]);
                r.step = Integer.parseInt(v[3]);
                mRows.add(r);
            }
            Row pack = new Row();
            pack.key = "texture_pack"; pack.label = "Hi-res texture pack"; pack.action = true;
            pack.help = "Downloads the hi-res texture pack from GitHub (the PC's pack, made smaller for this device as it "
                    + "unpacks; about 1.7 GB once installed). You can keep playing; it resumes if stopped.";
            mRows.add(pack);
            Row resume = new Row();
            resume.key = "resume"; resume.label = "Resume"; resume.help = "Back to the game."; resume.action = true;
            Row quit = new Row();
            quit.key = "quit"; quit.label = "Quit game";
            quit.help = "Closes Halo 2. Campaign progress since the last checkpoint is lost."; quit.action = true;
            mRows.add(resume);
            mRows.add(quit);

            LinearLayout panel = new LinearLayout(getContext());
            panel.setOrientation(LinearLayout.VERTICAL);
            int pad = (int) dp(18);
            panel.setPadding(pad, pad, pad, pad);
            GradientDrawable bg = new GradientDrawable();
            bg.setColor(C_PANEL);
            bg.setStroke((int) dp(2), C_EDGE);
            bg.setCornerRadius(dp(6));
            panel.setBackground(bg);

            TextView title = new TextView(getContext());
            title.setText("SETTINGS");
            title.setTextColor(C_TITLE);
            title.setTypeface(Typeface.DEFAULT_BOLD);
            title.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 22);
            title.setLetterSpacing(0.12f);
            title.setPadding(0, 0, 0, (int) dp(10));
            panel.addView(title);

            for (int i = 0; i < mRows.size(); i++) {
                final Row r = mRows.get(i);
                final int idx = i;
                TextView t = new TextView(getContext());
                t.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 17);
                t.setPadding((int) dp(12), (int) dp(9), (int) dp(12), (int) dp(9));
                t.setSingleLine(true);
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT);
                if (r.key.equals("texture_pack")) lp.topMargin = (int) dp(10);
                t.setLayoutParams(lp);
                t.setOnTouchListener((v, ev) -> {
                    if (ev.getAction() != MotionEvent.ACTION_UP) return true;
                    if (mSel != idx) { mQuitAsk = false; mPackAsk = false; }
                    mSel = idx;
                    if (r.action) choose();
                    else change(ev.getX() < v.getWidth() / 2f ? -1 : 1);
                    refresh();
                    return true;
                });
                r.view = t;
                panel.addView(t);
            }
            mHelp = new TextView(getContext());
            mHelp.setTextColor(C_HELP);
            mHelp.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 14);
            mHelp.setPadding((int) dp(12), (int) dp(12), (int) dp(12), 0);
            mHelp.setLines(3);
            panel.addView(mHelp);

            TextView keys = new TextView(getContext());
            keys.setText("↑↓ select    ←→ change    A choose    B close");
            keys.setTextColor(C_HELP);
            keys.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 13);
            keys.setGravity(Gravity.END);
            keys.setPadding(0, (int) dp(8), 0, 0);
            panel.addView(keys);

            setContentView(panel);
            int width = (int) Math.min(dp(560), mAct.getResources().getDisplayMetrics().widthPixels * 0.9f);
            w.setLayout(width, ViewGroup.LayoutParams.WRAP_CONTENT);
            mSel = mRows.size() - 2;   /* Resume */
            mTick = new Runnable() {    /* the pack's progress, while the menu is open */
                @Override public void run() {
                    if (!isShowing()) return;
                    refresh();
                    mHelp.postDelayed(this, 500);
                }
            };
            mHelp.postDelayed(mTick, 500);
            refresh();
        }

        @Override
        protected void onStart() {
            super.onStart();
            nativeMenuShown(true);
        }

        @Override
        protected void onStop() {
            super.onStop();
            nativeMenuShown(false);
        }

        private void refresh() {
            for (int i = 0; i < mRows.size(); i++) {
                Row r = mRows.get(i);
                boolean sel = i == mSel;
                String text;
                if (r.key.equals("texture_pack"))
                    text = r.label + "    " + (mPackAsk ? "Stop the download?  Choose again to stop" : TexturePackJob.status());
                else if (r.action) text = r.key.equals("quit") && mQuitAsk ? "Quit game?  Choose again to quit" : r.label;
                else text = r.label + "    " + (sel ? "◀ " : "") + valueText(r) + (sel ? " ▶" : "");
                r.view.setText(text);
                r.view.setTextColor(sel ? C_SEL_TEXT : C_TEXT);
                r.view.setBackgroundColor(sel ? C_SEL_BG : Color.TRANSPARENT);
            }
            mHelp.setText(mRows.get(mSel).help);
        }

        private void change(int dir) {
            Row r = mRows.get(mSel);
            if (r.action) return;
            int v = r.value + dir * r.step;
            if (v > r.hi) v = r.lo;            /* wraps, so one button cycles a setting */
            if (v < r.lo) v = r.hi;
            if (v == r.value) return;
            r.value = v;
            nativeSettingSet(r.key, v);
        }

        private void choose() {
            Row r = mRows.get(mSel);
            if (!r.action) { change(1); return; }
            if (r.key.equals("resume")) { dismiss(); return; }
            if (r.key.equals("texture_pack")) {
                if (TexturePackJob.state == TexturePackJob.RUNNING) {
                    if (!mPackAsk) { mPackAsk = true; return; }
                    mPackAsk = false;
                    TexturePackJob.requestStop();
                } else if (TexturePackJob.state != TexturePackJob.DONE && !TexturePackJob.installed())
                    TexturePackJob.start();
                return;
            }
            if (r.key.equals("quit")) {
                if (!mQuitAsk) { mQuitAsk = true; return; }
                dismiss();
                nativeQuitGame();
            }
        }

        private void move(int d) {
            mSel = (mSel + d + mRows.size()) % mRows.size();
            mQuitAsk = false;
            mPackAsk = false;
        }

        /* The controller also goes on to SDL while the menu has the focus, so the game's controller state stays true:
         * the game reads a neutral pad until everything is let go (app_menu.c); a button let go here and never seen
         * by SDL would stay pressed for it. */
        private static boolean fromPad(int src) {
            return (src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
                   (src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
        }

        private static void toSdl(KeyEvent ev) {
            int dev = ev.getDeviceId();
            if (!fromPad(ev.getSource())) return;
            try {
                if (ev.getAction() == KeyEvent.ACTION_DOWN && ev.getRepeatCount() == 0)
                    SDLControllerManager.onNativePadDown(dev, ev.getKeyCode());
                else if (ev.getAction() == KeyEvent.ACTION_UP)
                    SDLControllerManager.onNativePadUp(dev, ev.getKeyCode());
            } catch (Throwable t) { /* not an SDL controller */ }
        }

        @Override
        public boolean dispatchGenericMotionEvent(MotionEvent ev) {
            if (fromPad(ev.getSource())) {
                try { SDLControllerManager.handleJoystickMotionEvent(ev); } catch (Throwable t) { }
                /* the left stick or the D-pad hat moves through the menu, one step per push */
                float y = ev.getAxisValue(MotionEvent.AXIS_HAT_Y), x = ev.getAxisValue(MotionEvent.AXIS_HAT_X);
                if (Math.abs(y) < 0.5f && Math.abs(x) < 0.5f) { y = ev.getAxisValue(MotionEvent.AXIS_Y); x = ev.getAxisValue(MotionEvent.AXIS_X); }
                long now = android.os.SystemClock.uptimeMillis();
                if (Math.abs(y) < 0.5f && Math.abs(x) < 0.5f) { mStickAt = 0; return true; }
                if (mStickAt != 0 && now - mStickAt < 300) return true;
                mStickAt = now;
                if (Math.abs(y) >= Math.abs(x)) move(y > 0 ? 1 : -1);
                else change(x > 0 ? 1 : -1);
                refresh();
                return true;
            }
            return super.dispatchGenericMotionEvent(ev);
        }

        @Override
        public boolean dispatchKeyEvent(KeyEvent ev) {
            toSdl(ev);
            if (ev.getAction() != KeyEvent.ACTION_DOWN) return true;
            switch (ev.getKeyCode()) {
            case KeyEvent.KEYCODE_DPAD_UP: move(-1); break;
            case KeyEvent.KEYCODE_DPAD_DOWN: move(1); break;
            case KeyEvent.KEYCODE_DPAD_LEFT: change(-1); break;
            case KeyEvent.KEYCODE_DPAD_RIGHT: change(1); break;
            case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_Z:   /* the keyboard's A (RECOMP_KEYBOARD, the toolkit's bindings) */
                if (ev.getRepeatCount() == 0) choose();
                break;
            case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_BACK: case KeyEvent.KEYCODE_BUTTON_START:
            case KeyEvent.KEYCODE_ESCAPE: case KeyEvent.KEYCODE_X:
                if (ev.getRepeatCount() == 0) dismiss();
                return true;
            default:
                return true;
            }
            refresh();
            return true;
        }
    }
}
