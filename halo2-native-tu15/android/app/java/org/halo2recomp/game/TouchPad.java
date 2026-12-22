package org.halo2recomp.game;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.view.MotionEvent;
import android.view.View;
import java.util.ArrayList;

/* The on-screen touch controls (the user, 2026-12-15), drawn over the game; app_touch.c turns them into player 1's
 * pad. Two layouts: playing (a player in control): a floating move stick on the left, the rest of the right side
 * turns the view by dragging (as a mouse would, not a stick) and fires on a double tap (the user, 2026-12-15: double
 * tap = one shot, double tap and hold = the trigger held while the finger stays down, still aiming; so no Fire button),
 * Jump, Melee, Reload, Switch, Grenade, Zoom in a tight arc around the right thumb's corner, Crouch by the stick,
 * grenade swap, flashlight, Pause and Score along the top; menus and cutscenes: a D-pad, A, B, X, Y,
 * Start and Back. Face buttons show their Xbox letter so the game's "Press X" prompts match.
 * Settings (the settings menu, app_menu.c): Touch controls on/off, opacity, size, look speed. While they are on, a
 * controller in use puts them away (nothing drawn, the pad's input alone) until the screen is touched again. */
final class TouchPad extends View {
    static native void nativeTouchPad(int buttons, int analog, int lx, int ly, boolean on);
    static native void nativeTouchLook(float dx, float dy);
    static native int nativeTouchInPlay();
    static native int nativeBtnStyle();     /* app_touch.c: the game's button prompt style (h2_buttons.c) */

    /* the pad's wButtons */
    private static final int DPAD_UP = 0x1, DPAD_DOWN = 0x2, DPAD_LEFT = 0x4, DPAD_RIGHT = 0x8, START = 0x10,
            BACK = 0x20, LTHUMB = 0x40, RTHUMB = 0x80;
    /* analog buttons: bit n = XBOX_BUTTON_* n */
    private static final int A = 1, B = 2, X = 4, Y = 8, BLACK = 16, WHITE = 32, LT = 64, RT = 128;

    /* a button: its place in dp (from the right or left edge, from the bottom or top), radius in dp */
    private static final class Btn {
        final String letter, label;
        final float ax, ay, r;
        final boolean fromRight, fromTop, center, look;
        final int wbit, abit;
        float cx, cy, pr;               /* px, set by layout() */
        int held;                       /* fingers on it */
        Btn(String letter, String label, float ax, float ay, float r, boolean fromRight, boolean fromTop, boolean center,
            int wbit, int abit, boolean look) {
            this.letter = letter; this.label = label; this.ax = ax; this.ay = ay; this.r = r; this.fromRight = fromRight;
            this.fromTop = fromTop; this.center = center; this.wbit = wbit; this.abit = abit; this.look = look;
        }
    }

    private final ArrayList<Btn> mPlay = new ArrayList<>(), mMenu = new ArrayList<>();
    private ArrayList<Btn> mBtns;
    private final Paint mFill = new Paint(Paint.ANTI_ALIAS_FLAG), mEdge = new Paint(Paint.ANTI_ALIAS_FLAG),
            mText = new Paint(Paint.ANTI_ALIAS_FLAG), mSmall = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final float mDensity;
    private boolean mEnabled = true, mAway, mInPlay, mLaidOut;
    private int mAlpha = 50, mSize = 100, mLook = 100;
    private int mStyle;                 /* the prompts' style: the buttons show the same letters (face()) */
    private int mW, mH;
    private int mIl, mIt, mIr, mIb;     /* the safe area's insets (camera cut-out, system bars), px */

    /* fingers: what each one holds (a button, the stick or looking) */
    private static final int F_NONE = 0, F_BTN = 1, F_STICK = 2, F_LOOK = 3;
    private final int[] mKind = new int[10];
    private final Btn[] mOn = new Btn[10];
    private final float[] mLastX = new float[10], mLastY = new float[10];
    private int mStickId = -1;
    private float mStickX, mStickY, mKnobX, mKnobY, mStickR;
    private int mLx, mLy;
    /* double-tap fire on the aiming side */
    private static final long TAP_MS = 250, DOUBLE_MS = 320, SHOT_MS = 120;
    private final boolean[] mFire = new boolean[10];
    private final long[] mDownAt = new long[10];
    private final float[] mMoved = new float[10];
    private int mFireHeld;
    private long mFireUntil, mTapUpAt;
    private float mTapX, mTapY;

    TouchPad(Context c) {
        super(c);
        mDensity = c.getResources().getDisplayMetrics().density;
        mEdge.setStyle(Paint.Style.STROKE);
        mText.setTypeface(Typeface.DEFAULT_BOLD);
        mText.setTextAlign(Paint.Align.CENTER);
        mSmall.setTypeface(Typeface.DEFAULT_BOLD);
        mSmall.setTextAlign(Paint.Align.CENTER);
        /* playing: no Fire button (double tap the aiming side, the user 2026-12-15); the right thumb's buttons in a tight
         * arc around the bottom right corner (Jump in the corner, the most used), leaving the middle of the right side
         * free for aiming; left side the stick and Crouch; top row the small ones (Swap and Light left of the weapon and
         * ammo display in the top right corner) */
        mPlay.add(new Btn("A", "JUMP", 50, 60, 32, true, false, false, 0, A, false));
        mPlay.add(new Btn("X", "RELOAD", 140, 48, 28, true, false, false, 0, X, false));
        mPlay.add(new Btn("B", "MELEE", 48, 150, 28, true, false, false, 0, B, false));
        mPlay.add(new Btn("LT", "GRENADE", 128, 128, 28, true, false, false, 0, LT, false));
        mPlay.add(new Btn("Y", "SWITCH", 48, 234, 26, true, false, false, 0, Y, false));
        mPlay.add(new Btn("RS", "ZOOM", 222, 44, 24, true, false, false, RTHUMB, 0, false));
        mPlay.add(new Btn("LS", "CROUCH", 250, 56, 28, false, false, false, LTHUMB, 0, false));
        mPlay.add(new Btn("", "SWAP", 220, 34, 24, true, true, false, 0, BLACK, false));
        mPlay.add(new Btn("", "LIGHT", 160, 34, 24, true, true, false, 0, WHITE, false));
        mPlay.add(new Btn("", "PAUSE", 36, 30, 20, false, true, true, START, 0, false));
        mPlay.add(new Btn("", "SCORE", -36, 30, 20, false, true, true, BACK, 0, false));
        /* menus: a D-pad on the left, A B X Y on the right */
        mMenu.add(new Btn("▲", "", 130, 204, 30, false, false, false, DPAD_UP, 0, false));
        mMenu.add(new Btn("▼", "", 130, 76, 30, false, false, false, DPAD_DOWN, 0, false));
        mMenu.add(new Btn("◀", "", 66, 140, 30, false, false, false, DPAD_LEFT, 0, false));
        mMenu.add(new Btn("▶", "", 194, 140, 30, false, false, false, DPAD_RIGHT, 0, false));
        mMenu.add(new Btn("A", "", 118, 76, 32, true, false, false, 0, A, false));
        mMenu.add(new Btn("B", "", 54, 140, 32, true, false, false, 0, B, false));
        mMenu.add(new Btn("X", "", 182, 140, 32, true, false, false, 0, X, false));
        mMenu.add(new Btn("Y", "", 118, 204, 32, true, false, false, 0, Y, false));
        mMenu.add(new Btn("", "START", 36, 30, 20, false, true, true, START, 0, false));
        mMenu.add(new Btn("", "BACK", -36, 30, 20, false, true, true, BACK, 0, false));
        mBtns = mMenu;
        setWillNotDraw(false);
        tick();
    }

    private float u() { return mDensity * mSize / 100f; }

    private void layout() {
        float u = u();
        for (ArrayList<Btn> list : new ArrayList[] { mPlay, mMenu })
            for (Btn b : list) {
                b.pr = b.r * u;
                b.cx = b.center ? (mIl + mW - mIr) / 2f + b.ax * u : b.fromRight ? mW - mIr - b.ax * u : mIl + b.ax * u;
                b.cy = b.fromTop ? mIt + b.ay * u : mH - mIb - b.ay * u;
            }
        mStickR = 58 * u;
        mLaidOut = true;
    }

    /* keep the controls out of a camera cut-out or the system bars */
    @Override
    public android.view.WindowInsets onApplyWindowInsets(android.view.WindowInsets in) {
        int l = in.getSystemWindowInsetLeft(), t = in.getSystemWindowInsetTop(), r = in.getSystemWindowInsetRight(),
            b = in.getSystemWindowInsetBottom();
        android.view.DisplayCutout c = in.getDisplayCutout();
        if (c != null) {
            l = Math.max(l, c.getSafeInsetLeft()); t = Math.max(t, c.getSafeInsetTop());
            r = Math.max(r, c.getSafeInsetRight()); b = Math.max(b, c.getSafeInsetBottom());
        }
        if (l != mIl || t != mIt || r != mIr || b != mIb) {
            mIl = l; mIt = t; mIr = r; mIb = b;
            if (mW > 0) { layout(); invalidate(); }
        }
        return super.onApplyWindowInsets(in);
    }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) {
        mW = w; mH = h;
        layout();
    }

    /* the settings and whether a player is in control, a few times a second */
    private void tick() {
        postDelayed(new Runnable() {
            @Override public void run() {
                int on, alpha, size, look, play, style;
                try {
                    on = MainActivity.nativeSettingValue("touch_controls");
                    alpha = MainActivity.nativeSettingValue("touch_opacity");
                    size = MainActivity.nativeSettingValue("touch_size");
                    look = MainActivity.nativeSettingValue("touch_look");
                    play = nativeTouchInPlay();
                    style = nativeBtnStyle();
                } catch (Throwable t) { on = -1; alpha = 50; size = 100; look = 100; play = 0; style = 0; }
                boolean redraw = false;
                if (on >= 0 && (on != 0) != mEnabled) { mEnabled = on != 0; releaseAll(); redraw = true; }
                if (alpha > 0 && alpha != mAlpha) { mAlpha = alpha; redraw = true; }
                if (size > 0 && size != mSize) { mSize = size; layout(); redraw = true; }
                if (look > 0) mLook = look;
                if (style != mStyle) { mStyle = style; redraw = true; }
                if ((play != 0) != mInPlay) {
                    mInPlay = play != 0;
                    releaseAll();               /* a held button or stick does not carry into the other layout */
                    mBtns = mInPlay ? mPlay : mMenu;
                    redraw = true;
                }
                if (redraw) invalidate();
                postDelayed(this, 200);
            }
        }, 200);
    }

    /* a controller was used: step aside until the screen is touched */
    void padUsed() {
        if (mAway || !mEnabled) return;
        mAway = true;
        releaseAll();
        invalidate();
    }

    private boolean shown() { return mEnabled && !mAway; }

    private void releaseAll() {
        for (int i = 0; i < mKind.length; i++) { mKind[i] = F_NONE; mOn[i] = null; }
        for (Btn b : mPlay) b.held = 0;
        for (Btn b : mMenu) b.held = 0;
        mStickId = -1;
        mLx = mLy = 0;
        java.util.Arrays.fill(mFire, false);
        mFireHeld = 0; mFireUntil = 0; mTapUpAt = 0;
        send();
    }

    private void send() {
        int w = 0, a = 0;
        if (shown()) {
            for (Btn b : mBtns) if (b.held > 0) { w |= b.wbit; a |= b.abit; }
            if (mInPlay && (mFireHeld > 0 || android.os.SystemClock.uptimeMillis() < mFireUntil)) a |= RT;
        }
        try { nativeTouchPad(w, a, mLx, mLy, shown()); } catch (Throwable t) { }
    }

    private Btn hit(float x, float y) {
        Btn best = null;
        float bd = Float.MAX_VALUE;
        for (Btn b : mBtns) {
            float dx = x - b.cx, dy = y - b.cy, d = dx * dx + dy * dy, rr = b.pr * 1.2f;
            if (d <= rr * rr && d < bd) { bd = d; best = b; }
        }
        return best;
    }

    private void stickTo(float x, float y) {
        float dx = x - mStickX, dy = y - mStickY, d = (float) Math.sqrt(dx * dx + dy * dy);
        if (d > mStickR) { dx *= mStickR / d; dy *= mStickR / d; }
        mKnobX = mStickX + dx; mKnobY = mStickY + dy;
        mLx = Math.round(dx / mStickR * 32767);
        mLy = Math.round(-dy / mStickR * 32767);        /* the pad's y points up */
    }

    @Override
    public boolean onTouchEvent(MotionEvent ev) {
        if (!mEnabled) return false;                    /* off: the touches are the game window's */
        int act = ev.getActionMasked(), idx = ev.getActionIndex();
        if (mAway && (act == MotionEvent.ACTION_DOWN)) {    /* back after a controller */
            mAway = false;
            invalidate();
        }
        if (!mLaidOut) return true;
        switch (act) {
        case MotionEvent.ACTION_DOWN:
        case MotionEvent.ACTION_POINTER_DOWN: {
            int id = ev.getPointerId(idx);
            if (id >= mKind.length) break;
            float x = ev.getX(idx), y = ev.getY(idx);
            Btn b = hit(x, y);
            long now = android.os.SystemClock.uptimeMillis();
            mLastX[id] = x; mLastY[id] = y;
            mDownAt[id] = now; mMoved[id] = 0; mFire[id] = false;
            if (b != null) {
                mKind[id] = F_BTN; mOn[id] = b; b.held++;
            } else if (mInPlay && mStickId < 0 && x < mW * 0.42f && y > mH * 0.25f) {
                mKind[id] = F_STICK; mStickId = id;
                mStickX = x; mStickY = y; mKnobX = x; mKnobY = y; mLx = mLy = 0;
            } else if (mInPlay && x >= mW * 0.42f) {
                mKind[id] = F_LOOK;
                /* the second tap of a double tap, near the first: the trigger, held while this finger stays down */
                float near = 70 * mDensity, ddx = x - mTapX, ddy = y - mTapY;
                if (mTapUpAt != 0 && now - mTapUpAt <= DOUBLE_MS && ddx * ddx + ddy * ddy <= near * near) {
                    mFire[id] = true; mFireHeld++; mTapUpAt = 0;
                }
            }
            send();
            invalidate();
            break;
        }
        case MotionEvent.ACTION_MOVE: {
            float ldx = 0, ldy = 0;
            for (int i = 0; i < ev.getPointerCount(); i++) {
                int id = ev.getPointerId(i);
                if (id >= mKind.length) continue;
                float x = ev.getX(i), y = ev.getY(i);
                if (mKind[id] == F_STICK) stickTo(x, y);
                else if (mKind[id] == F_LOOK || (mKind[id] == F_BTN && mOn[id] != null && mOn[id].look)) {
                    ldx += x - mLastX[id]; ldy += y - mLastY[id];
                    mMoved[id] += Math.abs(x - mLastX[id]) + Math.abs(y - mLastY[id]);
                }
                mLastX[id] = x; mLastY[id] = y;
            }
            if (ldx != 0 || ldy != 0) {
                /* 0.25 degrees per dp at look speed 100 % (a 720 dp wide phone: a swipe across turns 180) */
                float k = 0.25f / mDensity * mLook / 100f;
                try { nativeTouchLook(ldx * k, -ldy * k); } catch (Throwable t) { }
            }
            send();
            if (mStickId >= 0) invalidate();
            break;
        }
        case MotionEvent.ACTION_UP:
        case MotionEvent.ACTION_POINTER_UP:
        case MotionEvent.ACTION_CANCEL: {
            int from = act == MotionEvent.ACTION_CANCEL ? 0 : idx, to = act == MotionEvent.ACTION_CANCEL ? ev.getPointerCount() : idx + 1;
            for (int i = from; i < to; i++) {
                int id = ev.getPointerId(i);
                if (id >= mKind.length) continue;
                if (mKind[id] == F_BTN && mOn[id] != null && mOn[id].held > 0) mOn[id].held--;
                if (mKind[id] == F_STICK) { mStickId = -1; mLx = mLy = 0; }
                if (mKind[id] == F_LOOK && act != MotionEvent.ACTION_CANCEL) {
                    long now = android.os.SystemClock.uptimeMillis();
                    if (mFire[id]) {
                        mFireHeld = Math.max(0, mFireHeld - 1);
                        /* a quick second tap still fires one shot: the trigger stays down long enough to be seen */
                        if (now - mDownAt[id] < SHOT_MS) {
                            mFireUntil = mDownAt[id] + SHOT_MS;
                            postDelayed(new Runnable() { @Override public void run() { send(); } }, mFireUntil - now + 5);
                        }
                    } else if (now - mDownAt[id] <= TAP_MS && mMoved[id] <= 14 * mDensity) {
                        mTapUpAt = now; mTapX = ev.getX(i); mTapY = ev.getY(i);     /* a tap: the first of a double */
                    }
                }
                if (mFire[id] && act == MotionEvent.ACTION_CANCEL) mFireHeld = Math.max(0, mFireHeld - 1);
                mFire[id] = false;
                mKind[id] = F_NONE; mOn[id] = null;
            }
            send();
            invalidate();
            break;
        }
        }
        return true;
    }

    @Override
    protected void onDraw(Canvas c) {
        if (!shown() || !mLaidOut) return;
        int a = Math.round(255 * mAlpha / 100f);
        float u = u();
        mEdge.setStrokeWidth(2 * u);
        if (mInPlay) {      /* the stick: where the thumb is, or its resting place */
            float sx = mStickId >= 0 ? mStickX : mIl + 130 * u, sy = mStickId >= 0 ? mStickY : mH - mIb - 140 * u;
            float kx = mStickId >= 0 ? mKnobX : sx, ky = mStickId >= 0 ? mKnobY : sy;
            mFill.setColor(0x000000); mFill.setAlpha(a * 2 / 5);
            c.drawCircle(sx, sy, mStickR, mFill);
            mEdge.setColor(0xFFFFFF); mEdge.setAlpha(a);
            c.drawCircle(sx, sy, mStickR, mEdge);
            mFill.setColor(0xFFFFFF); mFill.setAlpha(Math.min(255, a * (mStickId >= 0 ? 4 : 3) / 4));
            c.drawCircle(kx, ky, mStickR * 0.42f, mFill);
        }
        for (Btn b : mBtns) {
            boolean down = b.held > 0;
            mFill.setColor(down ? 0x4A90E2 : 0x000000);
            mFill.setAlpha(down ? Math.min(255, a * 3 / 2) : a * 2 / 5);
            c.drawCircle(b.cx, b.cy, b.pr, mFill);
            mEdge.setColor(0xFFFFFF); mEdge.setAlpha(a);
            c.drawCircle(b.cx, b.cy, b.pr, mEdge);
            mText.setColor(0xFFFFFF); mText.setAlpha(Math.min(255, a * 3 / 2));
            mSmall.setColor(0xFFFFFF); mSmall.setAlpha(Math.min(255, a * 3 / 2));
            String letter = face(b.letter), label = face(b.label);
            if (!letter.isEmpty() && !label.isEmpty()) {
                mText.setTextSize(b.pr * 0.62f);
                c.drawText(letter, b.cx, b.cy + b.pr * 0.12f, mText);
                mSmall.setTextSize(Math.max(9 * mDensity, b.pr * 0.30f));
                c.drawText(label, b.cx, b.cy + b.pr * 0.55f, mSmall);
            } else {
                String t = letter.isEmpty() ? label : letter;
                Paint p = b.letter.isEmpty() ? mSmall : mText;
                p.setTextSize(b.letter.isEmpty() ? Math.max(9 * mDensity, b.pr * 0.42f) : b.pr * 0.8f);
                Paint.FontMetrics fm = p.getFontMetrics();
                c.drawText(t, b.cx, b.cy - (fm.ascent + fm.descent) / 2, p);
            }
        }
    }

    /* a button's Xbox name in the prompts' style (h2_buttons.c's icons, issue #53): PlayStation's shapes and L2/R2,
     * L3/R3, Options, Share/Create; Nintendo by position (the bottom button is B, the right A, the left Y, the top X),
     * ZL/ZR, +, -. Keyboard prompts keep the Xbox names. The action labels (JUMP, PAUSE...) stay. */
    private String face(String s) {
        switch (mStyle) {
        case 1: case 4:
            switch (s) {
            case "A": return "\u2715";
            case "B": return "\u25CB";
            case "X": return "\u25A1";
            case "Y": return "\u25B3";
            case "LT": return "L2";
            case "RT": return "R2";
            case "LS": return "L3";
            case "RS": return "R3";
            case "START": return "OPTIONS";
            case "BACK": return mStyle == 4 ? "CREATE" : "SHARE";
            default: return s;
            }
        case 2: case 5:
            switch (s) {
            case "A": return "B";
            case "B": return "A";
            case "X": return "Y";
            case "Y": return "X";
            case "LT": return "ZL";
            case "RT": return "ZR";
            case "START": return "+";
            case "BACK": return "\u2212";
            default: return s;
            }
        default:
            return s;
        }
    }
}
