package org.halo2recomp.game;

import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;

/* Edit touch controls (the user, 2026-12-21): the settings menu's row opens this panel over the game. TouchPad draws
 * the controls and moves them (drag; two fingers resize the chosen one); here are the buttons: which layout (playing
 * or menus), the chosen control's size and Remove, Add, Reset, Cancel and Done. The panel is dragged by its title to
 * reach what is under it. The game is held as it is behind the settings menu. Done writes touch_layout.txt. */
final class TouchEditor extends FrameLayout {
    private static final int C_PANEL = 0xF00A1A33, C_EDGE = 0xFF4A7BC0, C_TITLE = 0xFFDDEBFF, C_TEXT = 0xFFB8CCE8,
            C_BTN = 0xFF1B3560, C_ON = 0xFF2A5A9A;
    private final MainActivity mAct;
    private final TouchPad mPad;
    private final String mBefore;               /* Cancel goes back to this */
    private final LinearLayout mPanel, mSizeRow;
    private final TextView mPlayTab, mMenuTab, mChosen, mSizeText;
    private final SeekBar mSize;
    private float mGrabX, mGrabY;

    TouchEditor(MainActivity a, TouchPad pad) {
        super(a);
        mAct = a;
        mPad = pad;
        mBefore = pad.layoutText();

        mPanel = new LinearLayout(a);
        mPanel.setOrientation(LinearLayout.VERTICAL);
        int p = px(12);
        mPanel.setPadding(p, px(8), p, p);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(C_PANEL);
        bg.setStroke(px(2), C_EDGE);
        bg.setCornerRadius(px(6));
        mPanel.setBackground(bg);
        mPanel.setClickable(true);

        LinearLayout top = row();
        TextView title = new TextView(a);
        title.setText("\u2725  " + MainActivity.tr("TOUCH CONTROLS"));
        title.setTextColor(C_TITLE);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 15);
        title.setPadding(px(4), px(8), px(8), px(8));
        title.setOnTouchListener((v, ev) -> {
            if (ev.getActionMasked() == MotionEvent.ACTION_DOWN) {
                mGrabX = ev.getRawX() - mPanel.getX();
                mGrabY = ev.getRawY() - mPanel.getY();
            } else if (ev.getActionMasked() == MotionEvent.ACTION_MOVE) {
                mPanel.setX(clamp(ev.getRawX() - mGrabX, getWidth() - mPanel.getWidth()));
                mPanel.setY(clamp(ev.getRawY() - mGrabY, getHeight() - mPanel.getHeight()));
            }
            return true;
        });
        top.addView(title, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        mPlayTab = button(top, "Playing", () -> show(true));
        mMenuTab = button(top, "Menus", () -> show(false));

        mChosen = new TextView(a);
        mChosen.setTextColor(C_TEXT);
        mChosen.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 13);
        mChosen.setPadding(px(4), px(4), px(4), px(2));
        mChosen.setLines(2);
        mChosen.setGravity(Gravity.CENTER_VERTICAL);
        mPanel.addView(mChosen);

        mSizeRow = row();
        mSizeText = new TextView(a);
        mSizeText.setTextColor(C_TEXT);
        mSizeText.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 13);
        mSizeText.setMinWidth(px(84));
        mSizeRow.addView(mSizeText);
        mSize = new SeekBar(a);
        mSize.setMax((TouchPad.SIZE_MAX - TouchPad.SIZE_MIN) / 5);
        mSize.setProgressTintList(ColorStateList.valueOf(C_EDGE));
        mSize.setThumbTintList(ColorStateList.valueOf(C_TITLE));
        mSize.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar sb, int v, boolean user) {
                if (user) { mPad.editSize(TouchPad.SIZE_MIN + v * 5); refresh(); }
            }
            @Override public void onStartTrackingTouch(SeekBar sb) { }
            @Override public void onStopTrackingTouch(SeekBar sb) { }
        });
        mSizeRow.addView(mSize, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        button(mSizeRow, "Remove", () -> { mPad.editRemove(); refresh(); });

        LinearLayout bottom = row();
        button(bottom, "Add", this::add);
        button(bottom, "Reset", this::reset);
        bottom.addView(new View(a), new LinearLayout.LayoutParams(0, 1, 1));
        button(bottom, "Cancel", () -> close(false));
        button(bottom, "Done", () -> close(true));

        addView(mPanel, new FrameLayout.LayoutParams(px(360), ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
        mPad.editStart(this::refresh);
        refresh();
    }

    private int px(float dp) { return Math.round(dp * getResources().getDisplayMetrics().density); }
    private static float clamp(float v, float hi) { return Math.max(0, Math.min(v, Math.max(0, hi))); }

    private LinearLayout row() {
        LinearLayout r = new LinearLayout(getContext());
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setPadding(0, px(2), 0, px(2));
        mPanel.addView(r);
        return r;
    }

    private TextView button(LinearLayout in, String text, Runnable act) {
        TextView t = new TextView(getContext());
        t.setText(MainActivity.tr(text));
        t.setTextColor(C_TITLE);
        t.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 14);
        t.setGravity(Gravity.CENTER);
        t.setPadding(px(10), px(9), px(10), px(9));
        t.setOnClickListener(v -> act.run());
        paint(t, false);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.leftMargin = px(6);
        in.addView(t, lp);
        return t;
    }

    private void paint(TextView t, boolean on) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(on ? C_ON : C_BTN);
        g.setStroke(px(1), on ? Color.WHITE : C_EDGE);
        g.setCornerRadius(px(4));
        t.setBackground(g);
    }

    private void show(boolean play) { mPad.editShow(play); refresh(); }

    private void refresh() {
        paint(mPlayTab, mPad.editPlaying());
        paint(mMenuTab, !mPad.editPlaying());
        String name = mPad.editName();
        mChosen.setText(name != null ? name
                : MainActivity.tr("Drag a control to move it. Tap one to change its size or remove it."));
        mSizeRow.setVisibility(name != null ? VISIBLE : INVISIBLE);
        if (name != null) {
            int s = mPad.editSizeNow();
            mSizeText.setText(MainActivity.tr("Size") + "  " + s + "%");
            mSize.setProgress((s - TouchPad.SIZE_MIN) / 5);
        }
    }

    private void add() {
        final String[] keys = mPad.editKeys();
        String[] names = new String[keys.length];
        for (int i = 0; i < keys.length; i++) names[i] = mPad.name(keys[i]);
        MainActivity.dialog(getContext())
                .setTitle(MainActivity.tr("Add a control"))
                .setItems(names, (d, i) -> {
                    /* beside the panel, where it can be seen */
                    mPad.editAdd(keys[i], mPanel.getX() - px(50), mPanel.getY() + mPanel.getHeight() / 2f);
                    refresh();
                })
                .setNegativeButton(MainActivity.tr("Cancel"), null)
                .show();
    }

    private void reset() {
        MainActivity.dialog(getContext())
                .setMessage(MainActivity.tr("Put every control of this layout back where it was?"))
                .setPositiveButton(MainActivity.tr("Reset"), (d, i) -> { mPad.editReset(); refresh(); })
                .setNegativeButton(MainActivity.tr("Cancel"), null)
                .show();
    }

    /* Done keeps the layout, Cancel goes back to the one before. The Back key is Done. */
    void close(boolean keep) {
        if (keep) mPad.layoutSave();
        else mPad.layoutRead(mBefore);
        mPad.editEnd();
        mAct.editorClosed();
    }
}
