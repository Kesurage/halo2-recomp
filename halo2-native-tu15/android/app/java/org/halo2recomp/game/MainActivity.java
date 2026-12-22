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
import android.widget.ScrollView;
import android.widget.TextView;
import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLControllerManager;

/* SDL2's activity running libmain.so (the game; SDL2 is linked into it statically), and the settings menu (the PC's
 * F1 menu): opened by the system Back button or a controller's Back held with Start (app_menu.c). */
public class MainActivity extends SDLActivity {
    private static MainActivity sSelf;
    /* the language the game started with (its text takes a new one only at a start), and the one the player already
     * said NO to restarting for: the menu asks to restart when it closes with a new language (askRestart) */
    private static int sLangStart = -1, sLangAsked = -1;
    private SettingsMenu mMenu;
    private TextView mFps;
    private TouchPad mTouch;
    private int mFpsFrames;
    private long mFpsAt;

    /* app_menu.c */
    static native void nativeMenuShown(boolean on);
    static native String nativeSettingsGet();
    static native void nativeSettingSet(String name, int value);
    static native int nativeSettingValue(String name);
    static native int nativeFrameCount();
    static native int nativeShaderBuild();
    static native void nativeShaderSkip();
    static native void nativeQuitGame();
    static native String nativeServerAddress();
    static native void nativeServerAddressSet(String addr);
    static native String nativeTr(String en);
    /* the text in the Language setting's language (the game's table, h2_lang.c); the English when it has none */
    static String tr(String en) {
        try { String t = nativeTr(en); return t != null ? t : en; } catch (Throwable e) { return en; }
    }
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
        mTouch = new TouchPad(this);    /* the on-screen controls, under the FPS text */
        addContentView(mTouch, new android.widget.FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));
        fpsStart();
        buildStart();
    }

    /* PREPARING SHADERS (the PC's and Linux's first-start panel): while the starter list's shaders are built the
     * game waits behind this (app_menu.c nativeShaderBuild holds it); PLAY NOW, or B / Back / Start on a pad, lets
     * it go on and the rest builds in the background. Checked a few times a second for the first minutes. */
    private android.widget.FrameLayout mBuild;
    private android.widget.ProgressBar mBuildBar;
    private TextView mBuildCount;
    private long mBuildUntil;

    private void buildSkip() {
        try { nativeShaderSkip(); } catch (Throwable t) { }
        if (mBuild != null) mBuild.setVisibility(android.view.View.GONE);
    }

    private void buildStart() {
        final float dp = getResources().getDisplayMetrics().density;
        mBuild = new android.widget.FrameLayout(this);
        mBuild.setBackgroundColor(0xFF000000);
        mBuild.setClickable(true);                  /* the touch controls under it get nothing */
        mBuild.setVisibility(android.view.View.GONE);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER_HORIZONTAL);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(0xFF0A1836);
        bg.setStroke((int) (2 * dp), 0xFF4A8FE0);
        bg.setCornerRadius(6 * dp);
        box.setBackground(bg);
        int pad = (int) (22 * dp);
        box.setPadding(pad, pad, pad, pad);
        TextView title = new TextView(this);
        title.setText(tr("PREPARING SHADERS"));
        title.setTextColor(0xFFF0F4FA);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 24);
        box.addView(title);
        TextView sub = new TextView(this);
        sub.setText(tr("Building shaders so the game plays smoothly."));
        sub.setTextColor(0xFFC8D4E6);
        sub.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 15);
        sub.setPadding(0, (int) (6 * dp), 0, (int) (14 * dp));
        box.addView(sub);
        mBuildBar = new android.widget.ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        mBuildBar.setMax(1000);
        mBuildBar.setProgressTintList(android.content.res.ColorStateList.valueOf(0xFF7CC8FF));
        mBuildBar.setProgressBackgroundTintList(android.content.res.ColorStateList.valueOf(0xFF1C3566));
        box.addView(mBuildBar, new LinearLayout.LayoutParams((int) (360 * dp), (int) (14 * dp)));
        mBuildCount = new TextView(this);
        mBuildCount.setTextColor(0xFFF0F4FA);
        mBuildCount.setTypeface(Typeface.DEFAULT_BOLD);
        mBuildCount.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 15);
        mBuildCount.setPadding(0, (int) (8 * dp), 0, (int) (16 * dp));
        box.addView(mBuildCount);
        TextView play = new TextView(this);
        play.setText(tr("PLAY NOW"));
        play.setTextColor(0xFF0A1836);
        play.setTypeface(Typeface.DEFAULT_BOLD);
        play.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 16);
        GradientDrawable pb = new GradientDrawable();
        pb.setColor(0xFF7CC8FF);
        pb.setCornerRadius(4 * dp);
        play.setBackground(pb);
        play.setPadding((int) (26 * dp), (int) (10 * dp), (int) (26 * dp), (int) (10 * dp));
        play.setOnClickListener(new android.view.View.OnClickListener() {
            @Override public void onClick(android.view.View v) { buildSkip(); }
        });
        box.addView(play);
        TextView hint = new TextView(this);
        hint.setText(tr("First start only. PLAY NOW (or B on a controller): the rest builds while you play."));
        hint.setTextColor(0xFF8FA4C4);
        hint.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 12);
        hint.setGravity(Gravity.CENTER);
        hint.setPadding(0, (int) (14 * dp), 0, 0);
        box.addView(hint);
        mBuild.addView(box, new android.widget.FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
        addContentView(mBuild, new android.widget.FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));
        mBuildUntil = android.os.SystemClock.uptimeMillis() + 180000;   /* the build starts within seconds of launch */
        mBuild.postDelayed(new Runnable() {
            @Override public void run() {
                int st;
                try { st = nativeShaderBuild(); } catch (Throwable t) { st = -1; }
                if (st >= 0) {
                    int done = st >>> 16, total = st & 0xFFFF;
                    mBuildBar.setProgress(total > 0 ? (int) (done * 1000L / total) : 0);
                    mBuildCount.setText(String.format(tr("%d of %d"), done, total));
                    if (mBuild.getVisibility() != android.view.View.VISIBLE) {
                        mBuild.setVisibility(android.view.View.VISIBLE);
                        mBuild.bringToFront();
                    }
                    mBuildUntil = android.os.SystemClock.uptimeMillis() + 5000;   /* until it ends, and a little more */
                } else if (mBuild.getVisibility() != android.view.View.GONE)
                    mBuild.setVisibility(android.view.View.GONE);
                if (android.os.SystemClock.uptimeMillis() < mBuildUntil) mBuild.postDelayed(this, 250);
            }
        }, 250);
    }

    /* A controller in use puts the touch controls away (TouchPad.padUsed) until the screen is touched again. */
    private static boolean padSource(int src) {
        return (src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
               (src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent ev) {
        if (mBuild != null && mBuild.getVisibility() == android.view.View.VISIBLE) {
            int k = ev.getKeyCode();
            if (k == KeyEvent.KEYCODE_BACK || k == KeyEvent.KEYCODE_BUTTON_B || k == KeyEvent.KEYCODE_BUTTON_START ||
                k == KeyEvent.KEYCODE_ESCAPE) {
                if (ev.getAction() == KeyEvent.ACTION_UP) buildSkip();
                return true;
            }
        }
        if (mTouch != null && padSource(ev.getSource()) && ev.getAction() == KeyEvent.ACTION_DOWN &&
            ev.getKeyCode() != KeyEvent.KEYCODE_BACK)
            mTouch.padUsed();
        return super.dispatchKeyEvent(ev);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent ev) {
        if (mTouch != null && padSource(ev.getSource())) {
            /* a stick pushed (not a resting stick's small noise) */
            int[] axes = { MotionEvent.AXIS_X, MotionEvent.AXIS_Y, MotionEvent.AXIS_Z, MotionEvent.AXIS_RZ,
                           MotionEvent.AXIS_HAT_X, MotionEvent.AXIS_HAT_Y, MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_RTRIGGER };
            for (int axis : axes)
                if (Math.abs(ev.getAxisValue(axis)) > 0.5f) { mTouch.padUsed(); break; }
        }
        return super.dispatchGenericMotionEvent(ev);
    }

    /* The menu's Display FPS: frames shown per second (the renderer's presents, nativeFrameCount), in the top left
     * corner over the game, twice a second. Green at 55 and up, yellow from 28, red below (the PC's debug counter). */
    private void fpsStart() {
        mFps = new TextView(this);
        mFps.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 15);
        mFps.setTypeface(Typeface.DEFAULT_BOLD);
        mFps.setShadowLayer(3f, 1f, 1f, Color.BLACK);
        int p = (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, 6, getResources().getDisplayMetrics());
        mFps.setPadding(p, p / 2, p, p / 2);
        mFps.setBackgroundColor(0x66000000);
        mFps.setVisibility(android.view.View.GONE);
        android.widget.FrameLayout.LayoutParams lp = new android.widget.FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.START);
        lp.leftMargin = lp.topMargin = 2 * p;
        addContentView(mFps, lp);
        mFps.postDelayed(new Runnable() {
            @Override public void run() {
                int on, frames;
                try { on = nativeSettingValue("show_fps"); frames = nativeFrameCount(); }
                catch (Throwable t) { on = 0; frames = 0; }
                long now = android.os.SystemClock.uptimeMillis();
                if (on == 1) {
                    if (mFpsAt != 0 && now > mFpsAt) {
                        int fps = Math.round((frames - mFpsFrames) * 1000f / (now - mFpsAt));
                        mFps.setText(fps + " FPS");
                        mFps.setTextColor(fps >= 55 ? 0xFF5AE66E : fps >= 28 ? 0xFFFAD23C : 0xFFFA5046);
                        mFps.setVisibility(android.view.View.VISIBLE);
                    }
                } else if (mFps.getVisibility() != android.view.View.GONE)
                    mFps.setVisibility(android.view.View.GONE);
                mFpsFrames = frames;
                mFpsAt = now;
                mFps.postDelayed(this, 500);
            }
        }, 500);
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
        show();
    }

    private static void show() {
        final MainActivity a = sSelf;
        if (a == null) return;
        a.runOnUiThread(() -> {
            if (a.mMenu != null && a.mMenu.isShowing()) return;
            if (sLangStart < 0) {
                try { sLangStart = nativeSettingValue("language"); } catch (Throwable t) { }
            }
            a.mMenu = new SettingsMenu(a);
            a.mMenu.setOnDismissListener(d -> a.askRestart());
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

    /* The menu closed with a new language: "RESTART GAME" (the PC's F1 menu asks the same, overlay.c open_restart).
     * YES ends the game as Quit game does and RestartActivity (its own process) opens the app again. */
    private void askRestart() {
        int lang;
        try { lang = nativeSettingValue("language"); } catch (Throwable t) { return; }
        if (sLangStart < 0 || lang < 0 || lang == sLangStart || lang == sLangAsked) return;
        sLangAsked = lang;
        android.app.AlertDialog d = new android.app.AlertDialog.Builder(this)
                .setTitle(tr("RESTART GAME"))
                .setMessage(tr("Restart Halo 2 now to use the new language?"))
                .setPositiveButton(tr("YES"), (x, w) -> {
                    android.content.Intent i = new android.content.Intent(this, RestartActivity.class);
                    i.putExtra(RestartActivity.EXTRA_PID, android.os.Process.myPid());
                    i.addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK);
                    startActivity(i);
                    nativeQuitGame();
                })
                .setNegativeButton(tr("NO"), null)
                .create();
        d.show();
        if (d.getButton(android.app.AlertDialog.BUTTON_POSITIVE) != null)
            d.getButton(android.app.AlertDialog.BUTTON_POSITIVE).requestFocus();   /* YES first, as on the PC */
    }

    /* ======================================================================================================== */
    /* The menu: a row per setting (left/right change it), Resume, Quit game. Controller: D-pad or left stick to   */
    /* move, A to choose, B / Back / Start to close. Touch: tap a setting's left or right half, or a button.       */
    /* ======================================================================================================== */
    static final class Row {
        String key, label, help;
        int value, lo, hi, step;
        TextView view;
        android.widget.SeekBar bar;     /* number settings with several steps: a slider under the row (touch) */
        boolean action;
    }

    static final class SettingsMenu extends Dialog {
        private static final int C_PANEL = 0xF00A1A33, C_EDGE = 0xFF4A7BC0, C_TITLE = 0xFFDDEBFF,
                C_TEXT = 0xFFB8CCE8, C_SEL_BG = 0xFF2A5A9A, C_SEL_TEXT = 0xFFFFFFFF, C_HELP = 0xFF8FB0D8;
        private final MainActivity mAct;
        private final java.util.ArrayList<Row> mRows = new java.util.ArrayList<>();
        private int mSel;
        /* scroll the chosen row into view at the next refresh: only when the selection was moved with a controller or
         * keys (or the menu opened with one connected); otherwise the 500 ms refresh pulled a touch user's scrolling
         * back to the chosen row (Resume, at the bottom) every half second (the user, 2026-12-15) */
        private boolean mScrollTo;
        private boolean mQuitAsk;
        private TextView mHelp;
        private ScrollView mScroll;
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
            case "frame_rate": return "Frame rate";
            case "hires_textures": return "Hi-res textures";
            case "fov": return "Field of view";
            case "center_crosshair": return "Centred crosshair";
            case "motion_blur": return "Motion blur";
            case "cutscene_fill": return "Full-screen cutscenes";
            case "show_fps": return "Display FPS";
            case "bot": return "Bot";
            case "language": return "Language";
            case "public_server": return "Public server";
            case "button_prompts": return "Button prompts";
            case "touch_controls": return "Touch controls";
            case "touch_opacity": return "Touch opacity";
            case "touch_size": return "Touch size";
            case "touch_look": return "Touch aim sensitivity";
            default: return key;
            }
        }

        private static String help(String key) {
            switch (key) {
            case "resolution": return "How sharp the 3D view is. 1x: the Xbox's own size made wider (fastest). Match display: "
                    + "as sharp as this screen; costs more GPU, and the game steps down by itself if the GPU falls behind.";
            case "frame_rate": return "30: the game's own rate. 60: twice as many frames, with smooth motion between the "
                    + "game's updates; needs a fast GPU (the resolution steps down by itself if it falls behind).";
            case "hires_textures": return "On: the texture pack's sharper textures (the pack goes in the game's "
                    + "textures folder). They load in the background, so a new area shows the game's own for a moment.";
            case "fov": return "How wide the view is, in degrees across a 4:3 picture. 70 is the game's own.";
            case "center_crosshair": return "On: the view looks where you aim, so the crosshair is in the middle of the screen. "
                    + "Off: the game's own, a little below the middle.";
            case "motion_blur": return "Blurs the world as the camera turns. The HUD and your weapon stay sharp.";
            case "cutscene_fill": return "On: cutscenes fill the screen (their black bars fall outside it). Off: the game's own bars.";
            case "show_fps": return "Shows the frame rate (frames per second) in the top left corner while you play.";
            case "touch_controls": return "On-screen controls for playing without a controller. They step aside by "
                    + "themselves while a controller is used, and come back when you touch the screen.";
            case "touch_opacity": return "How see-through the on-screen controls are: lower shows more of the game.";
            case "touch_size": return "How big the on-screen controls are.";
            case "touch_look": return "How far the view turns as you drag on the right side of the screen. "
                    + "Double tap there to fire once; double tap and hold to keep firing.";
            case "language": return "The game's text and this menu. The menu changes at once, the game's text the next "
                    + "time the game starts. The voices are your disc's own.";
            case "button_prompts": return "The buttons shown in the game's text. Match device follows the controller "
                    + "you used last; Switch Pro and Joy-Con show Nintendo's letters by position (B bottom, A right).";
            case "public_server": return "Lists USA West Slayer, the public online server, in System Link's Available Games.";
            case "bot": return "Yes: the bot plays as you (moves, aims and fights by itself; your controls are ignored). "
                    + "No: you play. Changes right away.";
            default: return "";
            }
        }

        private static String valueText(Row r) {
            switch (r.key) {
            case "resolution": return r.value != 0 ? tr("Match display") : "1x";
            case "frame_rate": return r.value != 0 ? "60 fps" : "30 fps";
            case "bot": return r.value != 0 ? tr("Yes") : tr("No");
            case "language": {
                final String[] names = { "English", "日本語", "Deutsch", "Français", "Español", "Italiano", "한국어", "繁體中文" };
                return r.value >= 0 && r.value < names.length ? names[r.value] : "?";
            }
            case "fov": return r.value + "°" + (r.value == 70 ? tr(" (game's own)") : "");
            case "button_prompts": {    /* h2_buttons.c's numbers; linux_menu.c's names */
                final String[] names = { "Match device", "Xbox", "PlayStation 4", "Switch Pro", "Keyboard",
                                         "PlayStation 5", "Joy-Con" };
                return r.value >= 0 && r.value < names.length ? tr(names[r.value]) : "?";
            }
            case "touch_opacity": case "touch_size": case "touch_look": return r.value + "%";
            default: return r.value != 0 ? tr("On") : tr("Off");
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
                /* the desktop's shader sharing (linux-game/shader_share.c): Android ships the converted desktop list
                 * (android/shader_keys_android.bin) and sends nothing */
                if (part.startsWith("share_shaders=")) continue;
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
            {
                Row srv = new Row();
                srv.key = "server_address"; srv.label = "Server address"; srv.action = true;
                srv.help = "Games on this Wi-Fi are found by themselves, and over Tailscale once a PC or server in your "
                        + "tailnet runs the game. To reach one directly, choose this and type its address (100.x.y.z) or name.";
                mRows.add(srv);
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
            }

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
            title.setText(tr("SETTINGS"));
            title.setTextColor(C_TITLE);
            title.setTypeface(Typeface.DEFAULT_BOLD);
            title.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 22);
            title.setLetterSpacing(0.12f);
            title.setPadding(0, 0, 0, (int) dp(10));
            panel.addView(title);

            /* the rows scroll when the screen is too short for them all (a 1080-line handheld at 360 dpi, a
             * 720-line phone): the title, help and keys stay in view, and the chosen row is scrolled to */
            final int screenH = mAct.getResources().getDisplayMetrics().heightPixels;
            final int rowsMax = (int) Math.max(dp(120), screenH * 0.94f - dp(165));
            LinearLayout rowsBox = new LinearLayout(getContext());
            rowsBox.setOrientation(LinearLayout.VERTICAL);
            mScroll = new ScrollView(getContext()) {
                @Override
                protected void onMeasure(int wSpec, int hSpec) {
                    super.onMeasure(wSpec, MeasureSpec.makeMeasureSpec(rowsMax, MeasureSpec.AT_MOST));
                }
            };
            mScroll.setVerticalScrollBarEnabled(true);
            mScroll.setFocusable(false);        /* the dialog's own keys move the selection, not Android's focus */
            mScroll.setDescendantFocusability(ViewGroup.FOCUS_BLOCK_DESCENDANTS);
            mScroll.addView(rowsBox);
            panel.addView(mScroll);

            for (int i = 0; i < mRows.size(); i++) {
                final Row r = mRows.get(i);
                final int idx = i;
                TextView t = new TextView(getContext());
                t.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 17);
                t.setPadding((int) dp(12), (int) dp(9), (int) dp(12), (int) dp(9));
                t.setSingleLine(true);
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT);
                if (r.key.equals("server_address")) lp.topMargin = (int) dp(10);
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
                rowsBox.addView(t);
                if (!r.action && r.step > 0 && (r.hi - r.lo) / r.step >= 4 && !r.key.equals("button_prompts")) {
                    /* a slider for the number settings (the user, 2026-12-15: stepping by taps was hard to set) */
                    android.widget.SeekBar bar = new android.widget.SeekBar(getContext());
                    bar.setMax((r.hi - r.lo) / r.step);
                    bar.setProgress((r.value - r.lo) / r.step);
                    bar.setFocusable(false);
                    bar.setPadding((int) dp(24), (int) dp(2), (int) dp(24), (int) dp(8));
                    bar.setProgressTintList(android.content.res.ColorStateList.valueOf(C_EDGE));
                    bar.setThumbTintList(android.content.res.ColorStateList.valueOf(C_TITLE));
                    bar.setOnSeekBarChangeListener(new android.widget.SeekBar.OnSeekBarChangeListener() {
                        @Override public void onProgressChanged(android.widget.SeekBar sb, int p, boolean user) {
                            if (!user) return;
                            int v = r.lo + p * r.step;
                            if (mSel != idx) { mQuitAsk = false; mPackAsk = false; }
                            mSel = idx;
                            if (v != r.value) { r.value = v; nativeSettingSet(r.key, v); }
                            refresh();
                        }
                        @Override public void onStartTrackingTouch(android.widget.SeekBar sb) { }
                        @Override public void onStopTrackingTouch(android.widget.SeekBar sb) { }
                    });
                    r.bar = bar;
                    rowsBox.addView(bar);
                }
            }
            mHelp = new TextView(getContext());
            mHelp.setTextColor(C_HELP);
            mHelp.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 14);
            mHelp.setPadding((int) dp(12), (int) dp(12), (int) dp(12), 0);
            mHelp.setLines(3);
            panel.addView(mHelp);

            TextView keys = new TextView(getContext());
            keys.setText(tr("↑↓ select    ←→ change    A choose    B close"));
            keys.setTextColor(C_HELP);
            keys.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 13);
            keys.setGravity(Gravity.END);
            keys.setPadding(0, (int) dp(8), 0, 0);
            panel.addView(keys);

            setContentView(panel);
            int width = (int) Math.min(dp(560), mAct.getResources().getDisplayMetrics().widthPixels * 0.9f);
            w.setLayout(width, ViewGroup.LayoutParams.WRAP_CONTENT);
            mSel = mRows.size() - 2;            /* Resume */
            mScrollTo = padConnected();         /* touch only: open at the top */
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
                    text = tr(r.label) + "    " + (mPackAsk ? tr("Stop the download?  Choose again to stop") : TexturePackJob.status());
                else if (r.key.equals("server_address")) {
                    String a = "";
                    try { a = nativeServerAddress(); } catch (Throwable t) { }
                    text = tr(r.label) + "    " + (a == null || a.isEmpty() ? tr("Automatic") : a);
                }
                else if (r.action) text = r.key.equals("quit") && mQuitAsk ? tr("Quit game?  Choose again to quit") : tr(r.label);
                else text = tr(r.label) + "    " + (sel ? "◀ " : "") + valueText(r) + (sel ? " ▶" : "");
                r.view.setText(text);
                if (r.bar != null && r.step > 0) r.bar.setProgress((r.value - r.lo) / r.step);
                r.view.setTextColor(sel ? C_SEL_TEXT : C_TEXT);
                r.view.setBackgroundColor(sel ? C_SEL_BG : Color.TRANSPARENT);
            }
            mHelp.setText(tr(mRows.get(mSel).help));
            final TextView sv = mRows.get(mSel).view;
            boolean scroll = mScrollTo;
            mScrollTo = false;
            if (scroll && mScroll != null && sv != null)
                mScroll.post(() -> {    /* keep the chosen row in view */
                    int top = sv.getTop(), bottom = sv.getBottom(), y = mScroll.getScrollY(), h = mScroll.getHeight();
                    if (top < y) mScroll.smoothScrollTo(0, top);
                    else if (bottom > y + h) mScroll.smoothScrollTo(0, bottom - h);
                });
        }

        private void change(int dir) {
            Row r = mRows.get(mSel);
            if (r.action) return;
            int v = r.value + dir * r.step;
            if (v > r.hi) v = r.lo;            /* wraps, so one button cycles a setting */
            if (v < r.lo) v = r.hi;
            if (r.key.equals("button_prompts")) {  /* the menu's order (linux_menu.c PROMPT_ORDER), not the numbers' */
                final int[] order = { 0, 1, 2, 5, 3, 6, 4 };
                int at = 0;
                for (int k = 0; k < order.length; k++) if (order[k] == r.value) at = k;
                v = order[(at + dir + order.length) % order.length];
            }
            if (v == r.value) return;
            r.value = v;
            nativeSettingSet(r.key, v);
        }

        private void choose() {
            Row r = mRows.get(mSel);
            if (!r.action) { change(1); return; }
            if (r.key.equals("resume")) { dismiss(); return; }
            if (r.key.equals("server_address")) { askServerAddress(); return; }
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

        /* the address typed on the on-screen keyboard: OK saves it, Automatic clears it */
        private void askServerAddress() {
            final android.widget.EditText e = new android.widget.EditText(getContext());
            String cur = "";
            try { cur = nativeServerAddress(); } catch (Throwable t) { }
            e.setText(cur);
            e.setSingleLine(true);
            e.setHint("100.64.0.1 or myserver");
            e.setInputType(android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_VARIATION_URI);
            new android.app.AlertDialog.Builder(getContext())
                    .setTitle(tr("Server address"))
                    .setMessage(tr("A server's or friend's address over Tailscale (or another VPN), or its name. "
                            + "Several: separate them with commas."))
                    .setView(e)
                    .setPositiveButton("OK", (d, w) -> { nativeServerAddressSet(e.getText().toString().trim()); refresh(); })
                    .setNeutralButton(tr("Automatic"), (d, w) -> { nativeServerAddressSet(""); refresh(); })
                    .setNegativeButton(tr("Cancel"), null)
                    .show();
        }

        private void move(int d) {
            mSel = (mSel + d + mRows.size()) % mRows.size();
            mScrollTo = true;
            mQuitAsk = false;
            mPackAsk = false;
        }

        /* The controller also goes on to SDL while the menu has the focus, so the game's controller state stays true:
         * the game reads a neutral pad until everything is let go (app_menu.c); a button let go here and never seen
         * by SDL would stay pressed for it. */
        private static boolean padConnected() {
            for (int id : InputDevice.getDeviceIds()) {
                InputDevice d = InputDevice.getDevice(id);
                if (d != null && !d.isVirtual() && fromPad(d.getSources())) return true;
            }
            return false;
        }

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
                if (ev.getRepeatCount() == 0) {
                    dismiss();
                }
                return true;
            default:
                return true;
            }
            refresh();
            return true;
        }
    }
}
