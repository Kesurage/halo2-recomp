/*
 * h2_button_layout.c -- the Button Layout screen in the style of the device in use (GitHub issue #29).
 *
 * The screen (ui\screens\game_shell\settings_screen\player_profile\button_settings, a wgit tag in mainmenu.map,
 * shared.map and single_player_shared.map, the same 6680 bytes in each) shows one picture and twelve labels:
 *   the picture   bitmap ...\button_config: 0 the Controller S (256x256 DXT3), 1 the Duke (512x256); the label
 *                 lines are part of the picture, the dots on the buttons too;
 *   the labels    one text block per button in each of 8 panes (one per layout: Default, Southpaw, Boxer,
 *                 Green Thumb on the Controller S, the same four on the Duke). A label's text is fixed per pane;
 *                 its place is the end of its button's line in the picture.
 * Tag layout (offsets from the tag; seen identical in all three maps):
 *   +0x20  panes: count, pointer; 0x4C bytes each: +0x1C texts (count, pointer), +0x24 bitmaps (count, pointer)
 *   text   0x2C bytes: +0x00 short justification (1 left, 2 right), +0x1C shorts top, left, bottom, right
 *          (screen units: x right, y up, 0 at the centre)
 *   bitmap 0x38 bytes: +0x0A short the bitmap's index, +0x0C shorts x, y of its top-left corner; the third bitmap
 *          of a pane is the controller picture (tag id at +0x1C)
 * For the PlayStation (DualShock 4) and Nintendo (Switch Pro Controller) styles the picture is a drawn one
 * (h2_btn_layout_image, swapped in by the renderer for the Controller S picture: d3d11_backend.c) whose lines end
 * where this file moves the labels (layout_patch, on the game thread: the screen reads the tag when it opens).
 * Every pane shows the Controller S picture then. The Xbox style puts every value back as the map has it. The
 * keyboard style shows key caps with the keys bound in the key map.
 *
 * Coordinates below are in picture texels (0..256 across and down); the picture's top-left is put at screen
 * (-127, 26), so a texel (tx, ty) is screen (tx - 127, 26 - ty).
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "gen/recomp_types.h"
#include "input/input_map.h"

void xbox_InputKeyboardBindings(struct InputBindings *b);
int h2_btn_key_label(int control, char *out, size_t n);       /* h2_buttons.c */

enum { ST_XBOX, ST_PS, ST_NIN, ST_KEY, ST_PS5, ST_JOY, ST_COUNT };
enum { B_LT, B_RT, B_L3, B_R3, B_BACK, B_START, B_A, B_B, B_X, B_Y, B_BLACK, B_WHITE, B_COUNT };

/* ---- where the labels go ----------------------------------------------------------------------------------- */

typedef struct {
    int8_t side;            /* -1 label on the left (right-aligned), 1 on the right */
    int16_t row;            /* the label's middle, picture ty */
    int16_t end;            /* the line's end beside the label, picture tx */
    int8_t npt;             /* the line from the button: points (tx, ty), the first on the button */
    int16_t pt[4][2];
} callout;

/* DualShock 4 */
static const callout s_ps[B_COUNT] = {
    [B_LT]    = { -1,   0,  40, 3, {{ 51, 12}, { 51,  1}, { 40,  1}} },
    [B_RT]    = {  1,   0, 216, 3, {{205, 12}, {205,  1}, {216,  1}} },
    [B_BLACK] = { -1,  16,  10, 3, {{ 47, 21}, { 41, 16}, { 10, 16}} },
    [B_WHITE] = {  1,  16, 246, 3, {{209, 21}, {215, 16}, {246, 16}} },
    [B_BACK]  = { -1,  30,  10, 3, {{ 85, 38}, { 79, 30}, { 10, 30}} },
    [B_START] = {  1,  30, 246, 3, {{171, 38}, {177, 30}, {246, 30}} },
    [B_Y]     = {  1,  46, 246, 3, {{198, 43}, {207, 46}, {246, 46}} },
    [B_B]     = {  1,  61, 246, 3, {{214, 58}, {223, 61}, {246, 61}} },
    [B_A]     = {  1,  76, 246, 3, {{198, 73}, {208, 76}, {246, 76}} },
    [B_X]     = {  1,  91, 246, 4, {{182, 58}, {187, 65}, {187, 91}, {246, 91}} },
    [B_R3]    = {  1, 108, 246, 3, {{164, 88}, {184, 108}, {246, 108}} },
    [B_L3]    = { -1,  92,  10, 3, {{ 92, 88}, { 84, 92}, { 10, 92}} },
};

/* Switch Pro Controller */
static const callout s_nin[B_COUNT] = {
    [B_LT]    = { -1,   0,  40, 3, {{ 51, 12}, { 51,  1}, { 40,  1}} },
    [B_RT]    = {  1,   0, 216, 3, {{205, 12}, {205,  1}, {216,  1}} },
    [B_BLACK] = { -1,  16,  10, 3, {{ 46, 21}, { 40, 16}, { 10, 16}} },
    [B_WHITE] = {  1,  16, 246, 3, {{210, 21}, {216, 16}, {246, 16}} },
    [B_BACK]  = { -1,  34,  10, 3, {{102, 42}, { 96, 34}, { 10, 34}} },
    [B_L3]    = { -1,  58,  10, 2, {{ 73, 58}, { 10, 58}} },
    [B_START] = {  1,  32, 246, 3, {{154, 42}, {162, 32}, {246, 32}} },
    [B_Y]     = {  1,  47, 246, 2, {{178, 47}, {246, 47}} },
    [B_B]     = {  1,  62, 246, 3, {{191, 60}, {198, 62}, {246, 62}} },
    [B_A]     = {  1,  77, 246, 3, {{178, 73}, {188, 77}, {246, 77}} },
    [B_X]     = {  1,  94, 246, 4, {{165, 60}, {168, 66}, {168, 94}, {246, 94}} },
    [B_R3]    = {  1, 110, 246, 3, {{150, 96}, {164, 110}, {246, 110}} },
};

/* DualSense */
static const callout s_ps5[B_COUNT] = {
    [B_LT]    = { -1,   0,  40, 3, {{ 47, 12}, { 47,  1}, { 40,  1}} },
    [B_RT]    = {  1,   0, 216, 3, {{209, 12}, {209,  1}, {216,  1}} },
    [B_BLACK] = { -1,  16,  10, 3, {{ 44, 21}, { 38, 16}, { 10, 16}} },
    [B_WHITE] = {  1,  16, 246, 3, {{212, 21}, {218, 16}, {246, 16}} },
    [B_BACK]  = { -1,  31,  10, 3, {{ 75, 36}, { 68, 31}, { 10, 31}} },
    [B_START] = {  1,  31, 246, 3, {{181, 36}, {188, 31}, {246, 31}} },
    [B_Y]     = {  1,  46, 246, 3, {{198, 44}, {206, 46}, {246, 46}} },
    [B_B]     = {  1,  61, 246, 3, {{214, 59}, {222, 61}, {246, 61}} },
    [B_A]     = {  1,  76, 246, 3, {{198, 73}, {207, 76}, {246, 76}} },
    [B_X]     = {  1,  91, 246, 4, {{183, 59}, {187, 65}, {187, 91}, {246, 91}} },
    [B_R3]    = {  1, 108, 246, 3, {{164, 86}, {184, 108}, {246, 108}} },
    [B_L3]    = { -1,  92,  10, 3, {{ 90, 86}, { 80, 92}, { 10, 92}} },
};

/* Joy-Cons in their grip */
static const callout s_joy[B_COUNT] = {
    [B_LT]    = { -1,   0,  40, 3, {{ 60, 13}, { 60,  1}, { 40,  1}} },
    [B_RT]    = {  1,   0, 216, 3, {{196, 13}, {196,  1}, {216,  1}} },
    [B_BLACK] = { -1,  16,  10, 3, {{ 64, 21}, { 58, 16}, { 10, 16}} },
    [B_WHITE] = {  1,  16, 246, 3, {{192, 21}, {198, 16}, {246, 16}} },
    [B_BACK]  = { -1,  31,  10, 3, {{ 87, 39}, { 81, 31}, { 10, 31}} },
    [B_L3]    = { -1,  62,  10, 2, {{ 75, 62}, { 10, 62}} },
    [B_START] = {  1,  31, 246, 3, {{171, 39}, {177, 31}, {246, 31}} },
    [B_Y]     = {  1,  46, 246, 3, {{182, 49}, {189, 46}, {246, 46}} },
    [B_B]     = {  1,  61, 246, 2, {{194, 61}, {246, 61}} },
    [B_A]     = {  1,  76, 246, 3, {{182, 73}, {189, 76}, {246, 76}} },
    [B_R3]    = {  1,  92, 246, 3, {{182, 103}, {195, 92}, {246, 92}} },
    [B_X]     = {  1, 118, 246, 4, {{170, 61}, {164, 67}, {164, 118}, {246, 118}} },
};

/* keyboard: a key cap at the first point, a short line to the label */
static const callout s_key[B_COUNT] = {
    [B_LT]    = { -1,  20,  22, 2, {{ 44,  20}, { 22,  20}} },
    [B_L3]    = { -1,  50,  22, 2, {{ 44,  50}, { 22,  50}} },
    [B_BACK]  = { -1,  80,  22, 2, {{ 44,  80}, { 22,  80}} },
    [B_START] = { -1, 110,  22, 2, {{ 44, 110}, { 22, 110}} },
    [B_RT]    = {  1,  20, 234, 2, {{212,  20}, {234,  20}} },
    [B_X]     = {  1,  40, 234, 2, {{212,  40}, {234,  40}} },
    [B_Y]     = {  1,  60, 234, 2, {{212,  60}, {234,  60}} },
    [B_B]     = {  1,  80, 234, 2, {{212,  80}, {234,  80}} },
    [B_A]     = {  1, 100, 234, 2, {{212, 100}, {234, 100}} },
    [B_BLACK] = {  1, 120, 234, 2, {{212, 120}, {234, 120}} },
    [B_WHITE] = {  1, 140, 234, 2, {{212, 140}, {234, 140}} },
    [B_R3]    = {  1, 160, 234, 2, {{212, 160}, {234, 160}} },
};

static const callout *callouts(int st)
{
    return st == ST_PS ? s_ps : st == ST_PS5 ? s_ps5 : st == ST_NIN ? s_nin : st == ST_JOY ? s_joy :
           st == ST_KEY ? s_key : NULL;
}

/* the key map control of each button (keyboard caps) */
static const int s_control[B_COUNT] = {
    [B_LT] = INPUT_LEFT_TRIGGER, [B_RT] = INPUT_RIGHT_TRIGGER, [B_L3] = INPUT_LEFT_THUMB,
    [B_R3] = INPUT_RIGHT_THUMB, [B_BACK] = INPUT_BACK, [B_START] = INPUT_START, [B_A] = INPUT_A,
    [B_B] = INPUT_B, [B_X] = INPUT_X, [B_Y] = INPUT_Y, [B_BLACK] = INPUT_BLACK, [B_WHITE] = INPUT_WHITE,
};

/* ---- the tag ------------------------------------------------------------------------------------------------- */

/* the button of each text block (0 = the description, -1) in panes 0-3 (Controller S) and 4-7 (Duke) */
static const int8_t s_block_s[13] = { -1, B_LT, B_L3, B_BACK, B_START, B_RT, B_X, B_Y, B_B, B_A, B_BLACK, B_WHITE, B_R3 };
static const int8_t s_block_d[13] = { -1, B_LT, B_L3, B_BACK, B_RT, B_WHITE, B_BLACK, B_Y, B_B, B_A, B_X, B_R3, B_START };

/* the map's own values, for the Xbox style: [pane][block] justification, top, left, bottom, right; bitmap */
typedef struct { int16_t just, t, l, b, r; } text_orig;
static const text_orig s_orig_s[13] = {
    {1, 159, 0, 75, 235}, {2, 36, -273, 16, -45}, {2, -34, -273, -54, -110}, {2, -55, -273, -75, -116},
    {2, -74, -273, -94, -120}, {1, 36, 41, 16, 268}, {1, 13, 93, -7, 268}, {1, -8, 104, -28, 268},
    {1, -29, 114, -49, 268}, {1, -51, 121, -71, 268}, {1, -72, 127, -92, 268}, {1, -94, 130, -114, 268},
    {1, -116, 130, -156, 268},
};
static const text_orig s_orig_d[13] = {
    {1, 159, 0, 75, 235}, {2, 36, -273, 16, -47}, {2, -34, -273, -54, -128}, {2, -98, -273, -118, -136},
    {1, 36, 49, 16, 268}, {1, 11, 106, -9, 268}, {1, -11, 121, -31, 268}, {1, -32, 130, -52, 268},
    {1, -54, 137, -74, 268}, {1, -76, 137, -96, 268}, {1, -98, 137, -118, 268}, {1, -120, 135, -160, 268},
    {2, -119, -273, -139, -136},
};

/* the three copies of the tag: its address in each map's tag data, the picture's tag id */
static const struct { uint32_t va, bitmap_id; } s_tags[] = {
    { 0x80204A00u, 0xE56F034Fu },     /* mainmenu.map */
    { 0x8044306Cu, 0xF0760F01u },     /* shared.map */
    { 0x805A6408u, 0x80611E2Cu },     /* single_player_shared.map */
};

static int tag_here(uint32_t va, uint32_t bitmap_id)
{
    uint32_t panes, bmps;
    if (MEM32(va + 0x20) != 8u || MEM32(va + 0x24) != va + 0x68u)
        return 0;
    panes = va + 0x68u;
    if (MEM32(panes + 0x1C) != 13u || MEM32(panes + 0x24) != 3u)
        return 0;
    bmps = MEM32(panes + 0x28);
    if (bmps < va || bmps >= va + 6680u)
        return 0;
    return MEM32(bmps + 2 * 0x38 + 0x1C) == bitmap_id;
}

static void put16(uint32_t a, int v) { MEM16(a) = (uint16_t)(int16_t)v; }

static void tag_apply(uint32_t va, int st)
{
    const callout *c = callouts(st);
    int k, j;
    for (k = 0; k < 8; k++) {
        uint32_t pane = va + 0x68u + (uint32_t)k * 0x4Cu;
        uint32_t texts = MEM32(pane + 0x20), bmp = MEM32(pane + 0x28) + 2 * 0x38;
        const int8_t *block = k < 4 ? s_block_s : s_block_d;
        const text_orig *orig = k < 4 ? s_orig_s : s_orig_d;
        if (texts < va || texts >= va + 6680u)
            continue;
        if (!c) {
            put16(bmp + 0x0A, k < 4 ? 0 : 1);
            put16(bmp + 0x0C, k < 4 ? -127 : -133);
            put16(bmp + 0x0E, 26);
        } else {
            put16(bmp + 0x0A, 0);
            put16(bmp + 0x0C, -127);
            put16(bmp + 0x0E, 26);
        }
        for (j = 0; j < 13; j++) {
            uint32_t t = texts + (uint32_t)j * 0x2Cu;
            int b = block[j];
            if (!c || b < 0) {
                put16(t + 0x00, orig[j].just);
                put16(t + 0x1C, orig[j].t); put16(t + 0x1E, orig[j].l);
                put16(t + 0x20, orig[j].b); put16(t + 0x22, orig[j].r);
                continue;
            }
            {
                const callout *o = &c[b];
                int y = 26 - o->row;
                put16(t + 0x1C, y + 10);
                put16(t + 0x20, y - 10);
                if (o->side < 0) {
                    put16(t + 0x00, 2);
                    put16(t + 0x1E, -273);
                    put16(t + 0x22, o->end - 127 - 3);
                } else {
                    put16(t + 0x00, 1);
                    put16(t + 0x1E, o->end - 127 + 3);
                    put16(t + 0x22, 268);
                }
            }
        }
    }
}

/* Game thread, every character drawn (h2_buttons.c): keep each loaded copy of the screen in the style. A map
 * loads its tags again from the file, so a copy found in the map's own state is set again. Cheap: a few reads. */
void h2_btn_layout_tick(int st)
{
    static int applied[3] = { -1, -1, -1 };
    static uint32_t stamp[3];
    size_t i;
    for (i = 0; i < sizeof s_tags / sizeof s_tags[0]; i++) {
        uint32_t va = s_tags[i].va, check;
        if (!tag_here(va, s_tags[i].bitmap_id)) {
            applied[i] = -1;
            continue;
        }
        /* first label block of pane 0: its top as last written (a reload brings back 36) */
        check = MEM32(MEM32(va + 0x68u + 0x20) + 0x2Cu + 0x1C);
        if (applied[i] == st && check == stamp[i])
            continue;
        tag_apply(va, st);
        applied[i] = st;
        stamp[i] = MEM32(MEM32(va + 0x68u + 0x20) + 0x2Cu + 0x1C);
    }
}

/* ---- drawing ---------------------------------------------------------------------------------------------- */

#define N 256               /* picture texels */
#define K 4                 /* output pixels per texel */
#define M (N * K)

static float *s_cv;         /* M*M*4: straight colour + alpha */

static float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }

static void over(int x, int y, float r, float g, float b, float a)
{
    float *p;
    if (a <= 0.0f || x < 0 || y < 0 || x >= M || y >= M)
        return;
    if (a > 1.0f) a = 1.0f;
    p = s_cv + ((size_t)y * M + x) * 4;
    {
        float na = a + p[3] * (1.0f - a);
        if (na > 0.0f) {
            p[0] = (r * a + p[0] * p[3] * (1.0f - a)) / na;
            p[1] = (g * a + p[1] * p[3] * (1.0f - a)) / na;
            p[2] = (b * a + p[2] * p[3] * (1.0f - a)) / na;
        }
        p[3] = na;
    }
}

/* signed distances in texels */
static float d_circle(float x, float y, float cx, float cy, float r) { return hypotf(x - cx, y - cy) - r; }
static float d_rrect(float x, float y, float cx, float cy, float hw, float hh, float r)
{
    float dx = fabsf(x - cx) - (hw - r), dy = fabsf(y - cy) - (hh - r);
    float ox = dx > 0 ? dx : 0, oy = dy > 0 ? dy : 0, in = dx > dy ? dx : dy;
    return hypotf(ox, oy) + (in < 0 ? in : 0) - r;
}
static float d_seg(float x, float y, float x0, float y0, float x1, float y1, float r)
{
    float px = x - x0, py = y - y0, bx = x1 - x0, by = y1 - y0, l = bx * bx + by * by;
    float t = l > 0 ? (px * bx + py * by) / l : 0;
    t = clampf(t, 0, 1);
    return hypotf(px - bx * t, py - by * t) - r;
}
static float smin(float a, float b, float k)
{
    float h = clampf(0.5f + 0.5f * (b - a) / k, 0, 1);
    return b * (1 - h) + a * h - k * h * (1 - h);
}

typedef float (*shape_fn)(float x, float y, const float *p);
static float sh_circle(float x, float y, const float *p) { return d_circle(x, y, p[0], p[1], p[2]); }
static float sh_ring(float x, float y, const float *p) { return fabsf(d_circle(x, y, p[0], p[1], p[2])) - p[3]; }
static float sh_rrect(float x, float y, const float *p) { return d_rrect(x, y, p[0], p[1], p[2], p[3], p[4]); }
static float sh_rrect_edge(float x, float y, const float *p) { return fabsf(d_rrect(x, y, p[0], p[1], p[2], p[3], p[4])) - p[5]; }
static float sh_seg(float x, float y, const float *p) { return d_seg(x, y, p[0], p[1], p[2], p[3], p[4]); }

/* fill a shape inside the texel box [x0,x1]x[y0,y1], colour by a vertical gradient (top colour c0 at y0, c1 at y1) */
static void paint(shape_fn f, const float *p, float x0, float y0, float x1, float y1,
                  const float *c0, const float *c1, float alpha)
{
    int X0 = (int)floorf(x0 * K) - 2, Y0 = (int)floorf(y0 * K) - 2, X1 = (int)ceilf(x1 * K) + 2, Y1 = (int)ceilf(y1 * K) + 2;
    int x, y;
    if (X0 < 0) X0 = 0;
    if (Y0 < 0) Y0 = 0;
    if (X1 > M) X1 = M;
    if (Y1 > M) Y1 = M;
    for (y = Y0; y < Y1; y++) {
        float ty = (y + 0.5f) / K, t = y1 > y0 ? clampf((ty - y0) / (y1 - y0), 0, 1) : 0;
        float r = c0[0] + (c1[0] - c0[0]) * t, g = c0[1] + (c1[1] - c0[1]) * t, b = c0[2] + (c1[2] - c0[2]) * t;
        for (x = X0; x < X1; x++) {
            float d = f((x + 0.5f) / K, ty, p);
            float cov = clampf(0.5f - d * K, 0, 1);
            if (cov > 0)
                over(x, y, r, g, b, cov * alpha);
        }
    }
}

static void fill1(shape_fn f, const float *p, float x0, float y0, float x1, float y1, const float *c, float a)
{
    paint(f, p, x0, y0, x1, y1, c, c, a);
}

/* ---- the controller bodies ---- */

/* A body is either an outline (the left half, from the top middle round the outside to the bottom middle, x 128
 * at both ends; mirrored for the right half and smoothed through every point) or, for the keyboard and the
 * mouse, rounded boxes. */
typedef struct {
    float top[6], grip_l[5], grip_r[5], bridge[6], k;
    const float (*half)[2];
    int nhalf;
} body_def;

/* DualShock 4 seen from the front: a flat top over the touch pad, the two wings with the d-pad and the face
 * buttons, long grips that hang down and slightly out, a shallow arch under the sticks between them */
static const float s_ps_half[][2] = {
    {128, 26.5f}, {100, 26.5f}, {80, 26.5f}, {74, 25}, {56, 24}, {44, 26}, {36, 31}, {29, 38}, {25, 48},
    {22, 62}, {20, 78}, {18, 94}, {18, 110}, {18, 124}, {20, 136}, {26, 145}, {36, 150}, {48, 150},
    {58, 145}, {64, 135}, {68, 123}, {72, 112}, {78, 106}, {90, 105}, {128, 105},
};
/* Switch Pro Controller from the front: rounder, shoulder humps at the corners, fuller grips that splay out,
 * a deep round arch between them */
static const float s_nin_half[][2] = {
    {128, 30}, {110, 29}, {96, 27}, {84, 23}, {66, 21}, {48, 22}, {36, 27}, {28, 36}, {23, 48}, {19, 64},
    {16, 82}, {13, 100}, {11, 118}, {11, 134}, {15, 148}, {24, 158}, {37, 163}, {50, 161}, {60, 153},
    {68, 140}, {76, 128}, {88, 121}, {104, 118}, {128, 117},
};

/* DualSense from the front: white wings that sweep down into long grips, a wide touch pad at the top, the
 * black middle panel with the sticks, a deep arch between the grips */
static const float s_ps5_half[][2] = {
    {128, 22}, {100, 22}, {80, 23}, {66, 25}, {50, 26}, {40, 28}, {32, 35}, {25, 46}, {21, 60}, {19, 75},
    {18, 90}, {18, 103}, {19, 118}, {21, 134}, {25, 146}, {31, 155}, {42, 159}, {53, 155}, {60, 145},
    {64, 133}, {69, 120}, {76, 112}, {86, 109}, {128, 109},
};
static const body_def s_ps5_body = {
    {0}, {0}, {0}, {0}, 0, s_ps5_half, (int)(sizeof s_ps5_half / sizeof s_ps5_half[0]),
};
/* its black middle panel, round the touch pad and down round the sticks */
static const float s_ps5_panel[][2] = {
    {128, 20}, {82, 20}, {80, 40}, {76, 62}, {72, 74}, {69, 86}, {70, 99}, {76, 108}, {88, 113}, {128, 114},
};

/* Joy-Cons in the grip: two upright halves either side of the grip block, rounded outer corners */
static const float s_joy_half[][2] = {
    {128, 23}, {100, 23}, {82, 22}, {70, 22}, {62, 24}, {57, 29}, {55, 37}, {54, 52}, {54, 150}, {55, 163},
    {59, 170}, {66, 174}, {82, 174}, {100, 173}, {128, 173},
};
static const body_def s_joy_body = {
    {0}, {0}, {0}, {0}, 0, s_joy_half, (int)(sizeof s_joy_half / sizeof s_joy_half[0]),
};

static const body_def s_ps_body = {
    {0}, {0}, {0}, {0}, 0, s_ps_half, (int)(sizeof s_ps_half / sizeof s_ps_half[0]),
};
static const body_def s_nin_body = {
    {0}, {0}, {0}, {0}, 0, s_nin_half, (int)(sizeof s_nin_half / sizeof s_nin_half[0]),
};

/* the outline as a closed polygon, smoothed (Catmull-Rom, 8 steps a span) */
#define POLY_MAX 512
static float s_poly[POLY_MAX][2];
static int s_npoly;

static void outline_build(const float (*h)[2], int n)
{
    float pts[128][2];
    int m = 0, i, j;
    for (i = 0; i < n && m < 128; i++) { pts[m][0] = h[i][0]; pts[m][1] = h[i][1]; m++; }
    for (i = n - 2; i >= 1 && m < 128; i--) { pts[m][0] = 256.0f - h[i][0]; pts[m][1] = h[i][1]; m++; }
    s_npoly = 0;
    for (i = 0; i < m; i++) {
        const float *p0 = pts[(i + m - 1) % m], *p1 = pts[i], *p2 = pts[(i + 1) % m], *p3 = pts[(i + 2) % m];
        for (j = 0; j < 8 && s_npoly < POLY_MAX; j++) {
            float t = j / 8.0f, t2 = t * t, t3 = t2 * t;
            int c;
            for (c = 0; c < 2; c++)
                s_poly[s_npoly][c] = 0.5f * (2 * p1[c] + (-p0[c] + p2[c]) * t + (2 * p0[c] - 5 * p1[c] + 4 * p2[c] - p3[c]) * t2 +
                                             (-p0[c] + 3 * p1[c] - 3 * p2[c] + p3[c]) * t3);
            s_npoly++;
        }
    }
}

static float d_poly(float x, float y)
{
    float best = 1e9f;
    int i, inside = 0;
    for (i = 0; i < s_npoly; i++) {
        const float *a = s_poly[i], *b = s_poly[(i + 1) % s_npoly];
        float d = d_seg(x, y, a[0], a[1], b[0], b[1], 0);
        if (d < best) best = d;
        if ((a[1] > y) != (b[1] > y) && x < a[0] + (y - a[1]) * (b[0] - a[0]) / (b[1] - a[1]))
            inside = !inside;
    }
    return inside ? -best : best;
}

static const body_def *s_body;
static float body_exact(float x, float y)
{
    const body_def *b = s_body;
    float d;
    if (b->half)
        return d_poly(x, y);
    d = d_rrect(x, y, b->top[0], b->top[1], b->top[2], b->top[3], b->top[4]);
    d = smin(d, d_seg(x, y, b->grip_l[0], b->grip_l[1], b->grip_l[2], b->grip_l[3], b->grip_l[4]), b->k);
    d = smin(d, d_seg(x, y, b->grip_r[0], b->grip_r[1], b->grip_r[2], b->grip_r[3], b->grip_r[4]), b->k);
    d = smin(d, d_rrect(x, y, b->bridge[0], b->bridge[1], b->bridge[2], b->bridge[3], b->bridge[4]), b->k);
    return d;
}

/* the body's distances on a half-texel grid, read bilinearly (an outline has hundreds of segments) */
#define G (N * 2 + 1)
static float *s_grid;
static float sh_body(float x, float y, const float *p)
{
    float gx = clampf(x * 2, 0, G - 1.001f), gy = clampf(y * 2, 0, G - 1.001f), fx, fy;
    int ix = (int)gx, iy = (int)gy;
    const float *r0 = s_grid + (size_t)iy * G + ix, *r1 = r0 + G;
    (void)p;
    fx = gx - ix; fy = gy - iy;
    return (r0[0] * (1 - fx) + r0[1] * fx) * (1 - fy) + (r1[0] * (1 - fx) + r1[1] * fx) * fy;
}
static float sh_body_edge(float x, float y, const float *p) { return fabsf(sh_body(x, y, p)) - p[0]; }

/* the game's look: a dark blue body lit from above, a pale rim and a soft blue glow around it */
static const float C_BODY_TOP[3] = { 0.16f, 0.22f, 0.30f }, C_BODY_BOT[3] = { 0.04f, 0.06f, 0.10f };
static const float C_RIM[3] = { 0.50f, 0.66f, 0.82f }, C_GLOW[3] = { 0.20f, 0.42f, 0.78f };
static const float C_PART[3] = { 0.07f, 0.09f, 0.13f }, C_PART_HI[3] = { 0.20f, 0.26f, 0.34f };
static const float C_LINE[3] = { 0.62f, 0.80f, 0.95f }, C_DOT[3] = { 0.72f, 0.87f, 1.0f };
static const float C_WHITE[3] = { 0.92f, 0.95f, 1.0f };

static void body(const body_def *b)
{
    float p[1] = { 0.55f };
    int x, y;
    s_body = b;
    if (!s_grid && !(s_grid = (float *)malloc((size_t)G * G * sizeof(float))))
        return;
    if (b->half)
        outline_build(b->half, b->nhalf);
    for (y = 0; y < G; y++)
        for (x = 0; x < G; x++)
            s_grid[(size_t)y * G + x] = body_exact(x * 0.5f, y * 0.5f);
    /* glow: outside the body, fading over 7 texels */
    for (y = 0; y < M; y++)
        for (x = 0; x < M; x++) {
            float d = sh_body((x + 0.5f) / K, (y + 0.5f) / K, NULL);
            if (d > 0 && d < 8)
                over(x, y, C_GLOW[0], C_GLOW[1], C_GLOW[2], 0.55f * expf(-d * 0.45f));
        }
    paint(sh_body, NULL, 0, 8, N, 196, C_BODY_TOP, C_BODY_BOT, 0.96f);
    fill1(sh_body_edge, p, 0, 0, N, N, C_RIM, 0.9f);
}

/* The DualShock 4's lower shell (the sticks and the grips, a separate darker part on the real pad): inside both
 * the body and this outline (same form as an outline: the left half, middle to middle). */
static const float s_ps_shell[][2] = {
    {128, 150}, {70, 138}, {50, 134}, {30, 130}, {12, 124}, {8, 220}, {128, 220},
};
static const float C_SHELL_TOP[3] = { 0.08f, 0.11f, 0.16f }, C_SHELL_BOT[3] = { 0.03f, 0.04f, 0.07f };

static float sh_shell(float x, float y, const float *p)
{
    float a = sh_body(x, y, p), b = d_poly(x, y);
    return a > b ? a : b;
}
static float sh_seam(float x, float y, const float *p)
{
    float a = sh_body(x, y, p), b = fabsf(d_poly(x, y)) - 0.4f;
    return a + 0.6f > b ? a + 0.6f : b;
}

static void shell(const float (*h)[2], int n)
{
    outline_build(h, n);
    paint(sh_shell, NULL, 0, 116, N, 160, C_SHELL_TOP, C_SHELL_BOT, 1);
    fill1(sh_seam, NULL, 0, 114, N, 140, C_RIM, 0.45f);
}

static void panel(const float (*h)[2], int n)
{
    outline_build(h, n);
    paint(sh_shell, NULL, 60, 16, 196, 118, C_SHELL_TOP, C_SHELL_BOT, 1);
    fill1(sh_seam, NULL, 60, 16, 196, 118, C_RIM, 0.45f);
}

/* a round button: dark well, a lit cap */
static void button(float cx, float cy, float r, const float *cap)
{
    float p[4] = { cx, cy, r + 1.2f, 0 }, q[4] = { cx, cy, r, 0.45f };
    float hi[3] = { cap[0] * 1.35f, cap[1] * 1.35f, cap[2] * 1.35f };
    fill1(sh_circle, p, cx - r - 2, cy - r - 2, cx + r + 2, cy + r + 2, C_PART, 1);
    p[2] = r;
    paint(sh_circle, p, cx - r, cy - r, cx + r, cy + r, hi, cap, 1);
    fill1(sh_ring, q, cx - r - 1, cy - r - 1, cx + r + 1, cy + r + 1, C_PART_HI, 0.8f);
}

static void stick(float cx, float cy, float r)
{
    float well[4] = { cx, cy, r, 0 }, rim[4] = { cx, cy, r, 0.5f }, cap[4] = { cx, cy, r * 0.68f, 0 };
    float ring[4] = { cx, cy, r * 0.68f, 0.55f }, top[4] = { cx, cy, r * 0.42f, 0.4f };
    fill1(sh_circle, well, cx - r, cy - r, cx + r, cy + r, C_PART, 1);
    fill1(sh_ring, rim, cx - r - 1, cy - r - 1, cx + r + 1, cy + r + 1, C_RIM, 0.55f);
    paint(sh_circle, cap, cx - r, cy - r * 0.7f, cx + r, cy + r * 0.7f, C_PART_HI, C_PART, 1);
    fill1(sh_ring, ring, cx - r, cy - r, cx + r, cy + r, C_RIM, 0.6f);
    fill1(sh_ring, top, cx - r, cy - r, cx + r, cy + r, C_PART_HI, 0.7f);
}

static void rrect(float cx, float cy, float hw, float hh, float r, const float *c, float a)
{
    float p[5] = { cx, cy, hw, hh, r };
    fill1(sh_rrect, p, cx - hw, cy - hh, cx + hw, cy + hh, c, a);
}
static void rrect_rim(float cx, float cy, float hw, float hh, float r, const float *c, float a)
{
    float p[6] = { cx, cy, hw, hh, r, 0.45f };
    fill1(sh_rrect_edge, p, cx - hw - 1, cy - hh - 1, cx + hw + 1, cy + hh + 1, c, a);
}
static void seg(float x0, float y0, float x1, float y1, float w, const float *c, float a)
{
    float p[5] = { x0, y0, x1, y1, w };
    fill1(sh_seg, p, (x0 < x1 ? x0 : x1) - w - 1, (y0 < y1 ? y0 : y1) - w - 1,
          (x0 > x1 ? x0 : x1) + w + 1, (y0 > y1 ? y0 : y1) + w + 1, c, a);
}
static void dot(float cx, float cy, float r, const float *c, float a)
{
    float p[3] = { cx, cy, r };
    fill1(sh_circle, p, cx - r - 1, cy - r - 1, cx + r + 1, cy + r + 1, c, a);
}

/* 5x7 letters (the same as h2_buttons.c's) */
static const struct { char c; uint8_t row[7]; } s_font5[] = {
    {'A',{14,17,17,31,17,17,17}},{'B',{30,17,17,30,17,17,30}},{'C',{14,17,16,16,16,17,14}},
    {'D',{30,17,17,17,17,17,30}},{'E',{31,16,16,30,16,16,31}},{'F',{31,16,16,30,16,16,16}},
    {'G',{14,17,16,23,17,17,15}},{'H',{17,17,17,31,17,17,17}},{'I',{14,4,4,4,4,4,14}},
    {'J',{7,2,2,2,2,18,12}},{'K',{17,18,20,24,20,18,17}},{'L',{16,16,16,16,16,16,31}},
    {'M',{17,27,21,21,17,17,17}},{'N',{17,25,21,19,17,17,17}},{'O',{14,17,17,17,17,17,14}},
    {'P',{30,17,17,30,16,16,16}},{'Q',{14,17,17,17,21,18,13}},{'R',{30,17,17,30,20,18,17}},
    {'S',{15,16,16,14,1,1,30}},{'T',{31,4,4,4,4,4,4}},{'U',{17,17,17,17,17,17,14}},
    {'V',{17,17,17,17,17,10,4}},{'W',{17,17,17,21,21,21,10}},{'X',{17,17,10,4,10,17,17}},
    {'Y',{17,17,10,4,4,4,4}},{'Z',{31,1,2,4,8,16,31}},
    {'0',{14,17,19,21,25,17,14}},{'1',{4,12,4,4,4,4,14}},{'2',{14,17,1,2,4,8,31}},
    {'3',{30,1,1,14,1,1,30}},{'4',{2,6,10,18,31,2,2}},{'5',{31,16,30,1,1,17,14}},
    {'6',{6,8,16,30,17,17,14}},{'7',{31,1,2,4,8,8,8}},{'8',{14,17,17,14,17,17,14}},
    {'9',{14,17,17,15,1,2,12}},{'+',{0,4,4,31,4,4,0}},{'-',{0,0,0,31,0,0,0}},
    {'.',{0,0,0,0,0,12,12}},{',',{0,0,0,0,12,4,8}},{'/',{1,1,2,4,8,16,16}},
    {';',{0,12,12,0,12,4,8}},{'\'',{4,4,8,0,0,0,0}},{'[',{14,8,8,8,8,8,14}},{']',{14,2,2,2,2,2,14}},
    {'=',{0,0,31,0,31,0,0}},{'`',{8,4,2,0,0,0,0}},{'\\',{16,16,8,4,2,1,1}},
};

static void text(const char *s, float cx, float cy, float dot_sz, const float *c)
{
    int n = (int)strlen(s), i, row, col;
    float x0 = cx - (n * 6 - 1) * dot_sz / 2, y0 = cy - 3.5f * dot_sz;
    for (i = 0; i < n; i++) {
        size_t f;
        const uint8_t *gl = NULL;
        char ch = s[i] >= 'a' && s[i] <= 'z' ? (char)(s[i] - 32) : s[i];
        for (f = 0; f < sizeof s_font5 / sizeof s_font5[0]; f++)
            if (s_font5[f].c == ch) gl = s_font5[f].row;
        if (!gl)
            continue;
        for (row = 0; row < 7; row++)
            for (col = 0; col < 5; col++)
                if (gl[row] & (16 >> col)) {
                    float p[5] = { x0 + (i * 6 + col + 0.5f) * dot_sz, y0 + (row + 0.5f) * dot_sz,
                                   dot_sz * 0.5f, dot_sz * 0.5f, dot_sz * 0.12f };
                    fill1(sh_rrect, p, p[0] - dot_sz, p[1] - dot_sz, p[0] + dot_sz, p[1] + dot_sz, c, 1);
                }
    }
}

/* the callout lines and their dots; a face button's line starts at its edge (rad), so its symbol shows */
static int s_bare;           /* drawing the Edit Profile picture: the controller alone, no lines or key caps */

static void lines(const callout *c, const float *rad)
{
    int b, i;
    if (s_bare)
        return;
    for (b = 0; b < B_COUNT; b++) {
        float x0, y0;
        if (!c[b].npt)
            continue;
        x0 = c[b].pt[0][0];
        y0 = c[b].pt[0][1];
        if (rad[b] > 0) {
            float dx = c[b].pt[1][0] - x0, dy = c[b].pt[1][1] - y0, l = hypotf(dx, dy);
            if (l > 0) { x0 += dx / l * rad[b]; y0 += dy / l * rad[b]; }
        }
        seg(x0, y0, c[b].pt[1][0], c[b].pt[1][1], 0.55f, C_LINE, 0.95f);
        for (i = 1; i + 1 < c[b].npt; i++)
            seg(c[b].pt[i][0], c[b].pt[i][1], c[b].pt[i + 1][0], c[b].pt[i + 1][1], 0.55f, C_LINE, 0.95f);
        dot(x0, y0, rad[b] > 0 ? 1.8f : 2.2f, C_DOT, 1);
    }
}

/* where each line starts: the button's edge for face buttons, small buttons and shoulders' ends */
static const float s_ps_rad[B_COUNT] = { [B_A] = 7.5f, [B_B] = 7.5f, [B_X] = 7.5f, [B_Y] = 7.5f };
static const float s_nin_rad[B_COUNT] = { [B_A] = 6.5f, [B_B] = 6.5f, [B_X] = 6.5f, [B_Y] = 6.5f };
static const float s_joy_rad[B_COUNT] = { [B_A] = 6.0f, [B_B] = 6.0f, [B_X] = 6.0f, [B_Y] = 6.0f };

/* a round recess (the DualShock 4's d-pad and face button wells, its raised stick rings) */
static void well(float cx, float cy, float r, const float *c, float rim_a)
{
    float p[3] = { cx, cy, r }, q[4] = { cx, cy, r, 0.5f };
    fill1(sh_circle, p, cx - r - 1, cy - r - 1, cx + r + 1, cy + r + 1, c, 1);
    fill1(sh_ring, q, cx - r - 1, cy - r - 1, cx + r + 1, cy + r + 1, C_RIM, rim_a);
}

static void draw_ps(void)
{
    static const float tri[3] = { 0.25f, 0.85f, 0.66f }, cir[3] = { 1.0f, 0.42f, 0.45f },
                       sq[3] = { 0.94f, 0.55f, 0.85f }, crs[3] = { 0.49f, 0.68f, 0.95f };
    static const float C_WELL[3] = { 0.10f, 0.13f, 0.19f }, C_RAISED[3] = { 0.13f, 0.17f, 0.24f };
    int i;
    /* L2/R2 behind the body, L1/R1 on its top corners */
    rrect(60, 14, 13, 6, 5, C_PART_HI, 1); rrect_rim(60, 14, 13, 6, 5, C_RIM, 0.7f);
    rrect(196, 14, 13, 6, 5, C_PART_HI, 1); rrect_rim(196, 14, 13, 6, 5, C_RIM, 0.7f);
    rrect(60, 22, 14, 4, 3.5f, C_PART_HI, 1); rrect_rim(60, 22, 14, 4, 3.5f, C_RIM, 0.7f);
    rrect(196, 22, 14, 4, 3.5f, C_PART_HI, 1); rrect_rim(196, 22, 14, 4, 3.5f, C_RIM, 0.7f);
    body(&s_ps_body);
    shell(s_ps_shell, (int)(sizeof s_ps_shell / sizeof s_ps_shell[0]));
    text("L2", 64, 14, 0.8f, C_WHITE); text("R2", 192, 14, 0.8f, C_WHITE);
    /* the touch pad, Share and Options beside it; the speaker, PS button and light slot below */
    rrect(128, 46.5f, 35, 17.5f, 4, C_PART, 1); rrect_rim(128, 46.5f, 35, 17.5f, 4, C_RIM, 0.6f);
    rrect(85, 38, 2.6f, 5, 2.5f, C_PART_HI, 1); rrect_rim(85, 38, 2.6f, 5, 2.5f, C_RIM, 0.6f);
    rrect(171, 38, 2.6f, 5, 2.5f, C_PART_HI, 1); rrect_rim(171, 38, 2.6f, 5, 2.5f, C_RIM, 0.6f);
    for (i = 0; i < 9; i++)
        dot(119 + (i % 5) * 4.5f + (i >= 5 ? 2.25f : 0), i >= 5 ? 74 : 71, 0.8f, C_PART_HI, 1);
    rrect(128, 102.5f, 9, 2, 1.5f, C_PART_HI, 1);
    /* d-pad and face buttons each in a round well */
    well(59, 57, 25, C_WELL, 0.55f);
    well(198, 57, 25, C_WELL, 0.55f);
    for (i = 0; i < 4; i++) {
        float dx = i == 2 ? -12.0f : i == 3 ? 12.0f : 0, dy = i == 0 ? -12.0f : i == 1 ? 12.0f : 0;
        float hw = dx != 0 ? 7.0f : 4.8f, hh = dx != 0 ? 4.8f : 7.0f;
        rrect(59 + dx, 57 + dy, hw, hh, 2, C_PART_HI, 1);
        rrect_rim(59 + dx, 57 + dy, hw, hh, 2, C_RIM, 0.5f);
    }
    button(198, 43, 7, C_PART); button(182, 58, 7, C_PART); button(214, 58, 7, C_PART); button(198, 73, 7, C_PART);
    seg(198, 39.4f, 194, 46.2f, 0.75f, tri, 1); seg(198, 39.4f, 202, 46.2f, 0.75f, tri, 1);
    seg(194, 46.2f, 202, 46.2f, 0.75f, tri, 1);
    { float k[4] = { 214, 58, 3.5f, 0.75f }; fill1(sh_ring, k, 209, 53, 219, 63, cir, 1); }
    { float k[6] = { 182, 58, 3.2f, 3.2f, 0.5f, 0.72f }; fill1(sh_rrect_edge, k, 177, 53, 187, 63, sq, 1); }
    seg(194.8f, 69.8f, 201.2f, 76.2f, 0.75f, crs, 1); seg(201.2f, 69.8f, 194.8f, 76.2f, 0.75f, crs, 1);
    /* the sticks on raised rings, the PS button between them */
    well(92, 88, 19, C_RAISED, 0.6f);
    well(164, 88, 19, C_RAISED, 0.6f);
    stick(92, 88, 13); stick(164, 88, 13);
    button(128, 88, 5.5f, C_PART_HI);
    lines(s_ps, s_ps_rad);
}

static void draw_ps5(void)
{
    static const float tri[3] = { 0.25f, 0.85f, 0.66f }, cir[3] = { 1.0f, 0.42f, 0.45f },
                       sq[3] = { 0.94f, 0.55f, 0.85f }, crs[3] = { 0.49f, 0.68f, 0.95f };
    int i;
    /* L2/R2 behind, L1/R1 on the shoulders */
    rrect(57, 13, 15, 7, 6, C_PART_HI, 1); rrect_rim(57, 13, 15, 7, 6, C_RIM, 0.7f);
    rrect(199, 13, 15, 7, 6, C_PART_HI, 1); rrect_rim(199, 13, 15, 7, 6, C_RIM, 0.7f);
    rrect(56, 22, 15, 4, 3.5f, C_PART_HI, 1); rrect_rim(56, 22, 15, 4, 3.5f, C_RIM, 0.7f);
    rrect(200, 22, 15, 4, 3.5f, C_PART_HI, 1); rrect_rim(200, 22, 15, 4, 3.5f, C_RIM, 0.7f);
    body(&s_ps5_body);
    panel(s_ps5_panel, (int)(sizeof s_ps5_panel / sizeof s_ps5_panel[0]));
    text("L2", 61, 12, 0.85f, C_WHITE); text("R2", 195, 12, 0.85f, C_WHITE);
    /* the wide touch pad, narrower at the bottom */
    {
        float p[6] = { 128, 44, 43, 21, 5, 0 };
        fill1(sh_rrect, p, 84, 22, 172, 66, C_PART, 1);
        p[5] = 0.5f;
        fill1(sh_rrect_edge, p, 83, 21, 173, 67, C_RIM, 0.6f);
    }
    /* Create and Options: small slanted pills beside the touch pad */
    seg(74, 33, 76, 39, 1.6f, C_PART_HI, 1); seg(180, 39, 182, 33, 1.6f, C_PART_HI, 1);
    /* speaker, PS button, mute button */
    for (i = 0; i < 9; i++)
        dot(118 + (i % 5) * 4.5f + (i >= 5 ? 2.25f : 0), i >= 5 ? 75.5f : 72, 0.8f, C_PART_HI, 1);
    button(128, 88, 4.5f, C_PART_HI);
    rrect(128, 99, 4, 1.4f, 1.3f, C_PART_HI, 1);
    /* d-pad: four arrow keys round a middle point */
    for (i = 0; i < 4; i++) {
        float dx = i == 2 ? -12.0f : i == 3 ? 12.0f : 0, dy = i == 0 ? -12.0f : i == 1 ? 12.0f : 0;
        float hw = dx != 0 ? 7.0f : 5.0f, hh = dx != 0 ? 5.0f : 7.0f;
        rrect(57 + dx, 58 + dy, hw, hh, 2.5f, C_PART_HI, 1);
        rrect_rim(57 + dx, 58 + dy, hw, hh, 2.5f, C_RIM, 0.55f);
    }
    button(198, 44, 7, C_PART); button(183, 59, 7, C_PART); button(214, 59, 7, C_PART); button(198, 73, 7, C_PART);
    seg(198, 40.2f, 194, 47, 0.75f, tri, 1); seg(198, 40.2f, 202, 47, 0.75f, tri, 1);
    seg(194, 47, 202, 47, 0.75f, tri, 1);
    { float k[4] = { 214, 59, 3.5f, 0.75f }; fill1(sh_ring, k, 209, 54, 219, 64, cir, 1); }
    { float k[6] = { 183, 59, 3.2f, 3.2f, 0.5f, 0.72f }; fill1(sh_rrect_edge, k, 178, 54, 188, 64, sq, 1); }
    seg(194.8f, 69.8f, 201.2f, 76.2f, 0.75f, crs, 1); seg(201.2f, 69.8f, 194.8f, 76.2f, 0.75f, crs, 1);
    stick(90, 86, 17); stick(164, 86, 17);
    lines(s_ps5, s_ps_rad);
}

/* one of the grip's handles: a thick band from the top of a Joy-Con round the outside to its bottom */
static void handle(int side)
{
    static const float h[9][2] = { {66, 30}, {60, 34}, {45, 52}, {37, 78}, {34, 106}, {37, 134}, {45, 156}, {60, 170}, {66, 174} };
    float pts[64][2];
    int i, j, n = 0, pass;
    for (i = 1; i + 2 < 9; i++)                 /* Catmull-Rom through the inner points, 8 steps a span */
        for (j = 0; j <= 8 && n < 64; j++) {
            float t = j / 8.0f, t2 = t * t, t3 = t2 * t;
            int c;
            if (j == 8 && i + 3 < 9) continue;
            for (c = 0; c < 2; c++) {
                const float a = h[i - 1][c], b = h[i][c], d = h[i + 1][c], e = h[i + 2][c];
                pts[n][c] = 0.5f * (2 * b + (-a + d) * t + (2 * a - 5 * b + 4 * d - e) * t2 + (-a + 3 * b - 3 * d + e) * t3);
            }
            if (side > 0) pts[n][0] = 256 - pts[n][0];
            n++;
        }
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i + 1 < n; i++)
            seg(pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1], pass ? 3.9f : 4.6f,
                pass ? C_PART : C_RIM, pass ? 1.0f : 0.85f);
}

static void draw_joy(void)
{
    static const float C_GRIP[3] = { 0.06f, 0.08f, 0.12f };
    /* the handles behind; ZL/ZR behind the top corners, L/R on them */
    handle(-1); handle(1);
    rrect(68, 14, 11, 5.5f, 4.5f, C_PART_HI, 1); rrect_rim(68, 14, 11, 5.5f, 4.5f, C_RIM, 0.7f);
    rrect(188, 14, 11, 5.5f, 4.5f, C_PART_HI, 1); rrect_rim(188, 14, 11, 5.5f, 4.5f, C_RIM, 0.7f);
    rrect(73, 21.5f, 14, 2.8f, 2.5f, C_PART_HI, 1); rrect_rim(73, 21.5f, 14, 2.8f, 2.5f, C_RIM, 0.7f);
    rrect(183, 21.5f, 14, 2.8f, 2.5f, C_PART_HI, 1); rrect_rim(183, 21.5f, 14, 2.8f, 2.5f, C_RIM, 0.7f);
    body(&s_joy_body);
    text("ZL", 72, 14, 0.8f, C_WHITE); text("ZR", 184, 14, 0.8f, C_WHITE);
    /* the grip block between the Joy-Cons */
    rrect(128.5f, 98, 30, 75, 2, C_GRIP, 1);
    seg(98, 24, 98, 172, 0.5f, C_RIM, 0.7f); seg(159, 24, 159, 172, 0.5f, C_RIM, 0.7f);
    /* left Joy-Con: minus, stick, four arrow buttons, capture */
    rrect(87, 39, 3.4f, 1.2f, 1.1f, C_WHITE, 0.9f);
    stick(75, 62, 12);
    button(75, 90, 5.2f, C_PART); button(63, 102, 5.2f, C_PART); button(87, 102, 5.2f, C_PART); button(75, 114, 5.2f, C_PART);
    rrect(83, 130, 2.8f, 2.8f, 0.6f, C_PART_HI, 1); rrect_rim(83, 130, 2.8f, 2.8f, 0.6f, C_RIM, 0.6f);
    /* right Joy-Con: plus, X Y A B, stick, home */
    rrect(171, 39, 3.4f, 1.2f, 1.1f, C_WHITE, 0.9f); rrect(171, 39, 1.2f, 3.4f, 1.1f, C_WHITE, 0.9f);
    button(182, 49, 5.5f, C_PART); button(170, 61, 5.5f, C_PART); button(194, 61, 5.5f, C_PART); button(182, 73, 5.5f, C_PART);
    text("X", 182, 49, 1.05f, C_WHITE); text("Y", 170, 61, 1.05f, C_WHITE);
    text("A", 194, 61, 1.05f, C_WHITE); text("B", 182, 73, 1.05f, C_WHITE);
    stick(182, 103, 12);
    button(174, 129, 3.6f, C_PART_HI);
    lines(s_joy, s_joy_rad);
}

static void draw_nin(void)
{
    /* ZL/ZR behind, L/R on the shoulders */
    rrect(62, 13, 15, 7, 6, C_PART_HI, 1); rrect_rim(62, 13, 15, 7, 6, C_RIM, 0.7f);
    rrect(194, 13, 15, 7, 6, C_PART_HI, 1); rrect_rim(194, 13, 15, 7, 6, C_RIM, 0.7f);
    rrect(62, 23, 18, 4.5f, 4, C_PART_HI, 1); rrect_rim(62, 23, 18, 4.5f, 4, C_RIM, 0.7f);
    rrect(194, 23, 18, 4.5f, 4, C_PART_HI, 1); rrect_rim(194, 23, 18, 4.5f, 4, C_RIM, 0.7f);
    body(&s_nin_body);
    text("ZL", 66, 12, 0.85f, C_WHITE); text("ZR", 190, 12, 0.85f, C_WHITE);
    /* minus and plus near the top middle, capture and home below them */
    rrect(102, 42, 3.6f, 1.2f, 1.1f, C_WHITE, 0.9f);
    rrect(154, 42, 3.6f, 1.2f, 1.1f, C_WHITE, 0.9f); rrect(154, 42, 1.2f, 3.6f, 1.1f, C_WHITE, 0.9f);
    rrect(112, 56, 3.5f, 3.5f, 1, C_PART_HI, 1); rrect_rim(112, 56, 3.5f, 3.5f, 1, C_RIM, 0.6f);
    button(144, 56, 4.2f, C_PART_HI);
    /* left stick high, d-pad low; face buttons high, right stick low */
    stick(73, 58, 16);
    { float w[3] = { 104, 92, 15 }; fill1(sh_circle, w, 88, 76, 120, 108, C_PART, 1); }
    rrect(104, 92, 12, 4.3f, 1.5f, C_PART_HI, 1); rrect(104, 92, 4.3f, 12, 1.5f, C_PART_HI, 1);
    rrect_rim(104, 92, 12, 4.3f, 1.5f, C_RIM, 0.35f); rrect_rim(104, 92, 4.3f, 12, 1.5f, C_RIM, 0.35f);
    button(178, 47, 6, C_PART); button(165, 60, 6, C_PART); button(191, 60, 6, C_PART); button(178, 73, 6, C_PART);
    text("X", 178, 47, 1.25f, C_WHITE); text("Y", 165, 60, 1.25f, C_WHITE);
    text("A", 191, 60, 1.25f, C_WHITE); text("B", 178, 73, 1.25f, C_WHITE);
    stick(150, 96, 15);
    lines(s_nin, s_nin_rad);
}

static void draw_key(void)
{
    static const float key_top[3] = { 0.86f, 0.88f, 0.92f }, key_txt[3] = { 0.08f, 0.08f, 0.10f };
    int b, r, i;
    /* a keyboard and a mouse in the middle, in the game's blue */
    {
        static const body_def kb = { { 120, 78, 62, 34, 6 }, { 120, 78, 120, 78, 1 }, { 120, 78, 120, 78, 1 },
                                     { 120, 78, 2, 2, 1 }, 1 };
        body(&kb);
    }
    for (r = 0; r < 4; r++)
        for (i = 0; i < 9; i++) {
            float x = 72 + i * 12 + (r & 1) * 4, y = 56 + r * 13;
            rrect(x, y, 4.6f, 4.6f, 1.2f, C_PART_HI, 0.9f);
        }
    rrect(120, 108, 30, 4, 1.2f, C_PART_HI, 0.9f);
    {
        static const body_def ms = { { 120, 150, 16, 22, 15 }, { 120, 150, 120, 150, 1 }, { 120, 150, 120, 150, 1 },
                                     { 120, 150, 2, 2, 1 }, 1 };
        body(&ms);
        seg(120, 128, 120, 146, 0.45f, C_RIM, 0.8f);
        seg(104, 146, 136, 146, 0.45f, C_RIM, 0.6f);
    }
    /* a cap per control with the key it is bound to */
    for (b = 0; b < B_COUNT && !s_bare; b++) {
        const callout *c = &s_key[b];
        char lab[8];
        float cx = c->pt[0][0] + (c->side < 0 ? 4.0f : -4.0f), cy = c->pt[0][1];
        int n;
        seg(c->pt[0][0], c->pt[0][1], c->pt[1][0], c->pt[1][1], 0.55f, C_LINE, 0.95f);
        if (!h2_btn_key_label(s_control[b], lab, sizeof lab))
            snprintf(lab, sizeof lab, "-");
        n = (int)strlen(lab);
        {
            float hw = n <= 1 ? 7.0f : n == 2 ? 9.0f : 12.0f;
            rrect(cx, cy, hw, 7.5f, 2, C_RIM, 1);
            rrect(cx, cy - 0.5f, hw - 1, 6.3f, 1.6f, key_top, 1);
            text(lab, cx, cy - 0.5f, n >= 3 ? 1.0f : 1.3f, key_txt);
        }
    }
}

/* ---- the images -------------------------------------------------------------------------------------------- */

static uint8_t *s_img[ST_COUNT];
static CRITICAL_SECTION s_lock;
static volatile LONG s_lock_init;

static void lock(void)
{
    if (InterlockedCompareExchange(&s_lock_init, 1, 0) == 0) {
        InitializeCriticalSection(&s_lock);
        InterlockedExchange(&s_lock_init, 2);
    }
    while (s_lock_init != 2)
        Sleep(0);
    EnterCriticalSection(&s_lock);
}

/* The picture for a style, M x M RGBA8 (straight alpha), drawn once; NULL for the Xbox style. Its texel size is
 * the game's 256 x 256: the renderer uses it with 2 more levels above the game's. */
const uint8_t *h2_btn_layout_image(int st, int *size)
{
    uint8_t *img;
    size_t i;
    *size = M;
    if (st <= ST_XBOX || st >= ST_COUNT)
        return NULL;
    lock();
    img = s_img[st];
    if (!img && (s_cv || (s_cv = (float *)malloc((size_t)M * M * 4 * sizeof(float))))) {
        DWORD t0 = GetTickCount();
        memset(s_cv, 0, (size_t)M * M * 4 * sizeof(float));
        if (st == ST_PS) draw_ps();
        else if (st == ST_PS5) draw_ps5();
        else if (st == ST_NIN) draw_nin();
        else if (st == ST_JOY) draw_joy();
        else draw_key();
        if ((img = (uint8_t *)malloc((size_t)M * M * 4)) != NULL) {
            for (i = 0; i < (size_t)M * M; i++) {
                const float *p = s_cv + i * 4;
                img[i * 4 + 0] = (uint8_t)(clampf(p[0], 0, 1) * 255 + 0.5f);
                img[i * 4 + 1] = (uint8_t)(clampf(p[1], 0, 1) * 255 + 0.5f);
                img[i * 4 + 2] = (uint8_t)(clampf(p[2], 0, 1) * 255 + 0.5f);
                img[i * 4 + 3] = (uint8_t)(clampf(p[3], 0, 1) * 255 + 0.5f);
            }
            s_img[st] = img;
        }
        fprintf(stderr, "[BUTTONS] layout picture for style %d drawn in %lu ms\n", st, GetTickCount() - t0);
    }
    LeaveCriticalSection(&s_lock);
    return img;
}

/* The controller alone (no label lines or key caps) in s_cv for a style; its box of drawn pixels in bb (x0, y0,
 * x1, y1). 0 when nothing was drawn. Called with the lock held. */
static int draw_bare(int st, int bb[4])
{
    int x, y;
    memset(s_cv, 0, (size_t)M * M * 4 * sizeof(float));
    s_bare = 1;
    if (st == ST_PS) draw_ps();
    else if (st == ST_PS5) draw_ps5();
    else if (st == ST_NIN) draw_nin();
    else if (st == ST_JOY) draw_joy();
    else draw_key();
    s_bare = 0;
    bb[0] = bb[1] = M; bb[2] = bb[3] = -1;
    for (y = 0; y < M; y++)
        for (x = 0; x < M; x++)
            if (s_cv[((size_t)y * M + x) * 4 + 3] > 0.02f) {
                if (x < bb[0]) bb[0] = x;
                if (x > bb[2]) bb[2] = x;
                if (y < bb[1]) bb[1] = y;
                if (y > bb[3]) bb[3] = y;
            }
    return bb[2] >= bb[0];
}

/* s_cv's drawing (box bb) fitted into the box bx0, by0, bw, bh of a W x H RGBA8 image (straight alpha), centred,
 * keeping its shape; 3x3 samples a pixel, a little brighter so it reads like the game's blueprint drawings. */
static void fit_bare(const int bb[4], uint8_t *img, int W, int H, float bx0, float by0, float bw, float bh)
{
    int x, y;
    float sw = (float)(bb[2] - bb[0] + 1), sh = (float)(bb[3] - bb[1] + 1);
    float sc = bw / sw < bh / sh ? bw / sw : bh / sh;      /* output pixels per drawing pixel */
    float ox = bx0 + (bw - sw * sc) * 0.5f, oy = by0 + (bh - sh * sc) * 0.5f;
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++) {
            float acc[4] = { 0, 0, 0, 0 };
            int i, j, c;
            for (j = 0; j < 3; j++)
                for (i = 0; i < 3; i++) {
                    float sx = (x + (i + 0.5f) / 3 - ox) / sc + bb[0], sy = (y + (j + 0.5f) / 3 - oy) / sc + bb[1];
                    int ix = (int)floorf(sx - 0.5f), iy = (int)floorf(sy - 0.5f), dx, dy;
                    float fx = sx - 0.5f - ix, fy = sy - 0.5f - iy;
                    for (dy = 0; dy < 2; dy++)
                        for (dx = 0; dx < 2; dx++) {
                            int px = ix + dx, py = iy + dy;
                            float w = (dx ? fx : 1 - fx) * (dy ? fy : 1 - fy) / 9.0f;
                            const float *q;
                            if (px < 0 || py < 0 || px >= M || py >= M)
                                continue;
                            q = s_cv + ((size_t)py * M + px) * 4;
                            for (c = 0; c < 3; c++)
                                acc[c] += q[c] * q[3] * w;    /* premultiplied while filtering */
                            acc[3] += q[3] * w;
                        }
                }
            if (acc[3] > 0.0005f) {
                uint8_t *o = img + ((size_t)y * W + x) * 4;
                for (c = 0; c < 3; c++)
                    o[c] = (uint8_t)(clampf(acc[c] / acc[3] * 1.25f + 0.03f, 0, 1) * 255 + 0.5f);
                o[3] = (uint8_t)(clampf(acc[3], 0, 1) * 255 + 0.5f);
            }
        }
}

/* The Edit Profile screen's picture (edit_profile bitmap 0: a Controller S drawn in glowing lines, in the box
 * x 2-172, y 2-150 of 256 x 256): the same controller as the Button Layout picture without its lines, fitted into
 * that box. M x M RGBA8, straight alpha. */
static uint8_t *s_prof[ST_COUNT];

const uint8_t *h2_btn_profile_image(int st, int *size)
{
    uint8_t *img;
    *size = M;
    if (st <= ST_XBOX || st >= ST_COUNT)
        return NULL;
    lock();
    img = s_prof[st];
    if (!img && (s_cv || (s_cv = (float *)malloc((size_t)M * M * 4 * sizeof(float))))) {
        DWORD t0 = GetTickCount();
        int bb[4];
        if (draw_bare(st, bb) && (img = (uint8_t *)calloc((size_t)M * M, 4)) != NULL) {
            fit_bare(bb, img, M, M, 2.0f * K, 2.0f * K, 170.0f * K, 148.0f * K);
            s_prof[st] = img;
        }
        fprintf(stderr, "[BUTTONS] profile picture for style %d drawn in %lu ms\n", st, GetTickCount() - t0);
    }
    LeaveCriticalSection(&s_lock);
    return img;
}

/* The player join screens' controller (ui\...\4way_multiplayer_signin\controller_signin, issue #53; mainmenu only):
 * bitmap 1, a Controller S (87 x 71 A8R8G8B8, the pad in x 4-83, y 4-67), and bitmap 2, a Duke (84 x 71, the pad
 * in x 3-81, y 5-67), each a glowing blue outline over a dark body. Drawn at SIGN_K times their size: the style's
 * controller fitted into the pad's box with a soft blue glow around it. Bitmap 0 (an outline with a question mark,
 * no controller yet) keeps the game's picture. W x H RGBA8, straight alpha; NULL for the Xbox style. */
#define SIGN_K 4
static uint8_t *s_sign[2][ST_COUNT];

const uint8_t *h2_btn_signin_image(int st, int duke, int *w, int *h)
{
    static const int box[2][6] = { { 87, 71, 4, 4, 79, 63 }, { 84, 71, 3, 5, 78, 62 } };   /* size, pad box */
    const int *b = box[duke ? 1 : 0];
    const int W = b[0] * SIGN_K, H = b[1] * SIGN_K;
    uint8_t *img;
    *w = W;
    *h = H;
    if (st <= ST_XBOX || st >= ST_COUNT)
        return NULL;
    lock();
    img = s_sign[duke ? 1 : 0][st];
    if (!img && (s_cv || (s_cv = (float *)malloc((size_t)M * M * 4 * sizeof(float))))) {
        DWORD t0 = GetTickCount();
        int bb[4];
        float *glow = NULL, *tmp = NULL;
        if (draw_bare(st, bb) && (img = (uint8_t *)calloc((size_t)W * H, 4)) != NULL &&
            (glow = (float *)calloc((size_t)W * H, sizeof(float))) != NULL &&
            (tmp = (float *)calloc((size_t)W * H, sizeof(float))) != NULL) {
            int x, y, pass, r = SIGN_K;     /* glow: three box blurs of the drawing's alpha, about 2 game texels wide */
            fit_bare(bb, img, W, H, (float)(b[2] * SIGN_K), (float)(b[3] * SIGN_K), (float)(b[4] * SIGN_K),
                     (float)(b[5] * SIGN_K));
            for (x = 0; x < W * H; x++)
                glow[x] = img[x * 4 + 3] / 255.0f;
            for (pass = 0; pass < 3; pass++) {
                for (y = 0; y < H; y++) {                           /* across */
                    float sum = 0;
                    int n = 0;
                    for (x = -r; x < W + r; x++) {
                        if (x + r < W) { sum += glow[y * W + x + r]; n++; }
                        if (x - r - 1 >= 0) { sum -= glow[y * W + x - r - 1]; n--; }
                        if (x >= 0 && x < W) tmp[y * W + x] = sum / (2 * r + 1);
                    }
                }
                for (x = 0; x < W; x++) {                           /* down */
                    float sum = 0;
                    for (y = -r; y < H + r; y++) {
                        if (y + r < H) sum += tmp[(y + r) * W + x];
                        if (y - r - 1 >= 0) sum -= tmp[(y - r - 1) * W + x];
                        if (y >= 0 && y < H) glow[y * W + x] = sum / (2 * r + 1);
                    }
                }
            }
            for (x = 0; x < W * H; x++) {                           /* the drawing over the glow */
                uint8_t *o = img + (size_t)x * 4;
                float a = o[3] / 255.0f, g = clampf(glow[x] * 1.6f, 0, 1) * 0.85f;
                float oa = a + g * (1 - a);
                static const float gc[3] = { 0.30f, 0.62f, 1.0f };
                int c;
                if (oa <= 0.0005f)
                    continue;
                for (c = 0; c < 3; c++)
                    o[c] = (uint8_t)(clampf((o[c] / 255.0f * a + gc[c] * g * (1 - a)) / oa, 0, 1) * 255 + 0.5f);
                o[3] = (uint8_t)(clampf(oa, 0, 1) * 255 + 0.5f);
            }
            s_sign[duke ? 1 : 0][st] = img;
        } else {
            free(img);
            img = NULL;
        }
        free(glow);
        free(tmp);
        fprintf(stderr, "[BUTTONS] join picture (%s) for style %d drawn in %lu ms\n", duke ? "Duke" : "Controller S", st,
                GetTickCount() - t0);
    }
    LeaveCriticalSection(&s_lock);
    return img;
}

/* The pictures take a few seconds to draw on a slow phone: drawn on a thread of their own as soon as the style is
 * known (the renderers call h2_btn_prepare at a flip) and shown once h2_btn_ready says so; till then the game's own
 * picture stays. kind: 0 Button Layout, 1 Edit Profile, 2 join Controller S, 3 join Duke. */
static volatile LONG s_prep_style = -1;

static DWORD WINAPI prep_thread(LPVOID arg)
{
    int st = (int)(intptr_t)arg, size, w, h;
    h2_btn_layout_image(st, &size);
    h2_btn_profile_image(st, &size);
    h2_btn_signin_image(st, 0, &w, &h);
    h2_btn_signin_image(st, 1, &w, &h);
    return 0;
}

void h2_btn_prepare(int st)
{
    HANDLE t;
    if (st <= ST_XBOX || st >= ST_COUNT || InterlockedExchange(&s_prep_style, st) == st)
        return;
    if ((t = CreateThread(NULL, 0, prep_thread, (LPVOID)(intptr_t)st, 0, NULL)) != NULL)
        CloseHandle(t);
}

int h2_btn_ready(int st, int kind)
{
    if (st <= ST_XBOX || st >= ST_COUNT || kind < 0 || kind > 3)
        return 1;
    /* no lock: the drawing thread holds it for seconds; a pointer is stored once its picture is whole */
    return *(void *volatile *)(kind == 0 ? (void **)&s_img[st] : kind == 1 ? (void **)&s_prof[st]
                                         : (void **)&s_sign[kind - 2][st]) != NULL;
}

/* The keyboard picture shows the key map: drawn again when it changes (h2_buttons.c on a key map reload). */
void h2_btn_layout_forget_keys(void)
{
    lock();
    free(s_img[ST_KEY]);
    s_img[ST_KEY] = NULL;
    InterlockedExchange(&s_prep_style, -1);     /* h2_btn_prepare draws it again */
    LeaveCriticalSection(&s_lock);
}
