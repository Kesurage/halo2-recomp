/* linux_menu.c - the Linux game's settings menu (the PC's F1 menu, overlay.c; the Android app's dialog), drawn by
 * the game itself so it works with only a controller (Steam Deck Game Mode has no other way in) and under gamescope.
 *
 * Opened by Back held with Start (the Deck's View + Menu), or F1. Pad: D-pad or left stick to move and change, A to
 * press, B or Start to close. Keyboard: arrows, Enter (or Z) to press, Esc (or X, Backspace) to close, F1.
 *
 * The menu is a picture drawn here in software (RGBA8, the type from menu_font.h) and copied over each frame the
 * game presents (vk_output.c overlay_draw, through vkr_desktop_overlay); it is redrawn only when it changes. The FPS
 * counter (the "Show FPS" setting) is a second, small picture in the top left corner.
 *
 * Threads: input arrives on the main thread (app_linux.c's event loop: linux_menu_event); the pictures are drawn on
 * the presenting thread (vkr_desktop_overlay). s_lock covers the state both use. Settings are changed on the main
 * thread (android/app_menu.c app_menu_setting_set: applied, saved to settings.txt). */
#include <SDL3/SDL.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/gpu/vk/vk_overlay.h"
#include "menu_font.h"

/* android/app_menu.c */
int app_menu_setting_count(void);
const char *app_menu_setting(int i, int *value, int *lo, int *hi, int *step);
void app_menu_setting_set(int i, int value);
int app_menu_match_display_x100(void);
void app_menu_shown(int on);
void app_menu_set_value(const char *name, int value);
/* app_linux.c */
int app_linux_fullscreen(int set);      /* -1: ask; 0/1: set; returns the state, -1 when it cannot change */
extern uint32_t halo2_gpu_flip_count(void);
/* gpu/vk/port/part1.c: the first start's shader build (rc_prebuild_start) */
int halo2_shader_build_status(int *done, int *total);
void halo2_shader_build_background(void);

/* ---- the rows ---- */
enum { R_SETTING, R_FULLSCREEN, R_CLOSE, R_QUIT };
typedef struct { int kind, setting; } Row;
static Row s_rows[24];
static int s_nrows;

typedef struct { const char *name, *label, *help; } Text;
static const Text TEXTS[] = {
    { "resolution", "Resolution",
      "Match display draws at the screen's own height (Steam Deck: 1.67x). 1x, the Xbox's 480 lines, is the "
      "lightest; up to 5x is sharper than the screen, for fast GPUs." },
    { "frame_rate", "Frame rate",
      "60 fps adds a frame between each of the game's own (smooth motion). 30 fps is the Xbox's speed and the "
      "lightest on battery." },
    { "show_fps", "Show FPS", "The frames per second in the top left corner." },
    { "hires_textures", "Hi-res textures",
      "The hi-res texture pack, when it is in the install folder (textures/)." },
    { "fov", "Field of view", "How wide the view is in first person. The Xbox's is 70." },
    { "center_crosshair", "Centred crosshair",
      "The crosshair in the middle of the screen instead of the Xbox's lower position." },
    { "motion_blur", "Motion blur", "The blur when turning quickly." },
    { "cutscene_fill", "Full-screen cutscenes",
      "Cutscenes fill the screen instead of showing the black bars of the Xbox's widescreen picture." },
    { "share_shaders", "Share new shaders",
      "On: new shaders this PC builds are sent to the project, so later versions build them at the start. "
      "Only shader settings are sent: nothing about you or this PC." },
};
static const char *SHARE_NO_HELP = "Nothing is sent. You can change this later in this menu (Share new shaders).";
/* the one-time firewall question (firewall_linux.c) */
int h2_fw_blocked(void);
int h2_fw_allow(void);
void h2_fw_remember(const char *what);
const char *h2_fw_command(void);
const char *h2_fw_tool(void);
static char s_fw_no_help[200];
static volatile int s_fw_done, s_fw_refull;     /* the allow thread finished; full screen comes back then */
static const Text T_FULLSCREEN = { "", "Full screen", "The game fills the screen, or runs in a window. F11 or "
                                   "Alt+Enter switch too." };
static const Text T_CLOSE = { "", "CLOSE MENU", "Back to the game." };
static const Text T_QUIT = { "", "QUIT GAME", "Quit Halo 2. A campaign continues from its last checkpoint." };

static const Text *setting_text(const char *name)
{
    size_t i;
    for (i = 0; i < sizeof TEXTS / sizeof TEXTS[0]; i++)
        if (!strcmp(TEXTS[i].name, name)) return &TEXTS[i];
    return NULL;
}

static void rows_build(void)
{
    int i, n = app_menu_setting_count();
    s_nrows = 0;
    for (i = 0; i < n && s_nrows < 20; i++) {
        const char *name = app_menu_setting(i, NULL, NULL, NULL, NULL);
        if (name && setting_text(name)) {       /* bot: not a Linux menu row */
            s_rows[s_nrows].kind = R_SETTING;
            s_rows[s_nrows++].setting = i;
        }
    }
    if (app_linux_fullscreen(-1) >= 0) s_rows[s_nrows++].kind = R_FULLSCREEN;
    s_rows[s_nrows++].kind = R_CLOSE;
    s_rows[s_nrows++].kind = R_QUIT;
}

static const Text *row_text(int r)
{
    if (s_rows[r].kind == R_SETTING) return setting_text(app_menu_setting(s_rows[r].setting, NULL, NULL, NULL, NULL));
    if (s_rows[r].kind == R_FULLSCREEN) return &T_FULLSCREEN;
    return s_rows[r].kind == R_CLOSE ? &T_CLOSE : &T_QUIT;
}

static void value_text(int r, char *out, size_t n)
{
    int v, lo, hi, step;
    const char *name;
    out[0] = 0;
    if (s_rows[r].kind == R_FULLSCREEN) { snprintf(out, n, "%s", app_linux_fullscreen(-1) > 0 ? "On" : "Off"); return; }
    if (s_rows[r].kind != R_SETTING) return;
    name = app_menu_setting(s_rows[r].setting, &v, &lo, &hi, &step);
    if (!strcmp(name, "resolution")) {
        if (v == 1) snprintf(out, n, "Match display (%.2fx)", app_menu_match_display_x100() / 100.0);
        else if (v >= 2 && !(v & 1)) snprintf(out, n, "%d.5x", v / 2);     /* 2 = 1.5x, 4 = 2.5x ... */
        else snprintf(out, n, "%dx", v >= 2 ? (v + 1) / 2 : 1);          /* 0 = 1x, 3 = 2x ... 9 = 5x */
    } else if (!strcmp(name, "frame_rate")) snprintf(out, n, "%d fps", v ? 60 : 30);
    else if (!strcmp(name, "fov")) snprintf(out, n, "%d\xB0", v);
    else if (lo == 0 && hi == 1) snprintf(out, n, "%s", v ? "On" : "Off");
    else snprintf(out, n, "%d", v);
}

/* ---- state (s_lock) ---- */
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static int s_open;              /* the menu shows */
static int s_releasing;         /* closed, the game still held until the pad is let go */
static int s_sel;               /* the selected row */
static int s_quit;              /* a Yes/No prompt shows: 1 quit (No by default), 2 the one-time "share new shaders?"
                                   (Yes first, as Android's), 3 the one-time "allow System Link through the
                                   firewall?" (Yes first); s_quit_yes: Yes selected */
static int s_quit_yes;
static int s_dirty = 1;
static int s_keyboard_style;    /* the prompts show keys (the last input was the keyboard) */
static int s_hold_dir;          /* a held direction (1 up, 2 down, 3 left, 4 right) repeats */
static uint64_t s_hold_next;
static int s_stick_dir;         /* the left stick's direction as a held direction */

/* ---- drawing ---- */
static uint8_t *s_px;
static uint32_t s_w, s_h;
static float s_u;               /* pixels per design unit (the design is 900 x 600) */

#define RGB(r, g, b) ((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16))
/* halo_ui.c's colours */
#define C_BG_TOP    RGB(14, 52, 104)
#define C_BG_BOT    RGB(3, 13, 32)
#define C_PANEL     RGB(6, 24, 54)
#define C_EDGE      RGB(38, 92, 156)
#define C_BAND_EDGE RGB(70, 140, 214)
#define C_LIT       RGB(20, 74, 140)
#define C_LIT_EDGE  RGB(130, 206, 255)
#define C_WHITE     RGB(242, 246, 251)
#define C_TEXT      RGB(210, 224, 240)
#define C_DIM       RGB(120, 150, 186)
#define C_CYAN      RGB(130, 206, 255)
#define C_YELLOW    RGB(236, 214, 96)
#define C_HELP_BG   RGB(5, 18, 40)
#define C_HELP_EDGE RGB(26, 56, 96)
#define C_TRACE     RGB(17, 54, 102)

static int U(float v) { return (int)lroundf(v * s_u); }

static void put(int x, int y, uint32_t c, int a)
{
    uint8_t *p;
    if (x < 0 || y < 0 || (uint32_t)x >= s_w || (uint32_t)y >= s_h || a <= 0) return;
    p = s_px + ((size_t)y * s_w + (size_t)x) * 4;
    if (a >= 255) { p[0] = c & 255; p[1] = (c >> 8) & 255; p[2] = (c >> 16) & 255; }
    else {
        p[0] = (uint8_t)(p[0] + (((int)(c & 255) - p[0]) * a) / 255);
        p[1] = (uint8_t)(p[1] + (((int)((c >> 8) & 255) - p[1]) * a) / 255);
        p[2] = (uint8_t)(p[2] + (((int)((c >> 16) & 255) - p[2]) * a) / 255);
    }
    p[3] = 255;
}

static void fill(int x0, int y0, int x1, int y1, uint32_t c)
{
    int x, y;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++) put(x, y, c, 255);
}

/* a box with its top left and bottom right corners cut (the Halo 2 menus' shape), cut px; edge drawn w px wide */
static int chamfer_in(int x, int y, int x0, int y0, int x1, int y1, int cut)
{
    if (x < x0 || x >= x1 || y < y0 || y >= y1) return 0;
    if ((x - x0) + (y - y0) < cut) return 0;
    if ((x1 - 1 - x) + (y1 - 1 - y) < cut) return 0;
    return 1;
}
static void chamfer(int x0, int y0, int x1, int y1, int cut, uint32_t inside, uint32_t edge, int w)
{
    int x, y;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++) {
            if (!chamfer_in(x, y, x0, y0, x1, y1, cut)) continue;
            put(x, y, chamfer_in(x, y, x0 + w, y0 + w, x1 - w, y1 - w, cut > w ? cut - w / 2 : 0) ? inside : edge, 255);
        }
}

static const MfGlyph *glyph(unsigned c)
{
    if (c >= 32 && c <= 126) return &mf_glyphs[c - 32];
    if (c >= 160 && c <= 255) return &mf_glyphs[95 + c - 160];
    return &mf_glyphs['?' - 32];
}

/* the text's width at size px (the line's height) */
static float text_w(const char *s, float px)
{
    float w = 0, k = px / MF_PX;
    for (; *s; s++) w += glyph((unsigned char)*s)->adv4 * 0.25f * k;
    return w;
}

/* the glyphs scaled from 48 px: each target pixel averages the source area it covers (a box filter) */
static float text(float x, int top, const char *s, float px, uint32_t c)
{
    float k = px / MF_PX;
    for (; *s; s++) {
        const MfGlyph *g = glyph((unsigned char)*s);
        if (g->w && g->h) {
            float gx = x + g->x * k, gy = top + g->y * k;
            int tx0 = (int)floorf(gx), ty0 = (int)floorf(gy);
            int tx1 = (int)ceilf(gx + g->w * k), ty1 = (int)ceilf(gy + g->h * k);
            int tx, ty;
            const uint8_t *bits = mf_bits + g->off;
            for (ty = ty0; ty < ty1; ty++)
                for (tx = tx0; tx < tx1; tx++) {
                    /* source rectangle of this target pixel */
                    float sx0 = (tx - gx) / k, sy0 = (ty - gy) / k, sx1 = (tx + 1 - gx) / k, sy1 = (ty + 1 - gy) / k;
                    int ix0 = (int)floorf(sx0), iy0 = (int)floorf(sy0), ix1 = (int)ceilf(sx1), iy1 = (int)ceilf(sy1);
                    float sum = 0, area = 0;
                    int ix, iy;
                    for (iy = iy0; iy < iy1; iy++)
                        for (ix = ix0; ix < ix1; ix++) {
                            float ox = fminf(sx1, ix + 1.0f) - fmaxf(sx0, (float)ix);
                            float oy = fminf(sy1, iy + 1.0f) - fmaxf(sy0, (float)iy);
                            float a;
                            if (ox <= 0 || oy <= 0) continue;
                            a = ox * oy;
                            area += a;
                            if (ix >= 0 && iy >= 0 && ix < g->w && iy < g->h) sum += bits[iy * g->w + ix] * a;
                        }
                    if (area > 0) put(tx, ty, c, (int)(sum / area + 0.5f));
                }
        }
        x += g->adv4 * 0.25f * k;
    }
    return x;
}

/* words wrapped into the width; returns the lines drawn */
static int text_wrap(int x, int top, int width, const char *s, float px, uint32_t c, int line_h, int max_lines)
{
    char line[256];
    int lines = 0;
    while (*s && lines < max_lines) {
        size_t n = 0, last_space = 0;
        while (s[n] && n < sizeof line - 1) {
            memcpy(line, s, n + 1);
            line[n + 1] = 0;
            if (s[n] == ' ') last_space = n;
            if (text_w(line, px) > width && last_space) { n = last_space; break; }
            n++;
        }
        memcpy(line, s, n);
        line[n] = 0;
        text((float)x, top + lines * line_h, line, px, c);
        lines++;
        s += n;
        while (*s == ' ') s++;
    }
    return lines;
}

/* a controller button (a filled circle with its letter) or a key cap; returns the x after it */
static int prompt(int x, int top, int size, const char *pad_letter, uint32_t pad_colour, const char *key,
                  const char *what)
{
    float px = size * 0.62f;
    if (!s_keyboard_style) {
        int r = size / 2, cx = x + r, cy = top + r, xx, yy;
        for (yy = -r; yy <= r; yy++)
            for (xx = -r; xx <= r; xx++) {
                float d = sqrtf((float)(xx * xx + yy * yy));
                if (d <= r) put(cx + xx, cy + yy, pad_colour, d > r - 1 ? (int)((r - d) * 255) : 255);
            }
        text(cx - text_w(pad_letter, px) / 2, top + (int)(size * 0.16f), pad_letter, px, RGB(255, 255, 255));
        x += size;
    } else {
        int w = (int)text_w(key, px) + U(10);
        chamfer(x, top, x + w, top + size, U(3), RGB(20, 40, 70), C_DIM, U(1.5f) > 0 ? U(1.5f) : 1);
        text(x + U(5), top + (int)(size * 0.16f), key, px, C_WHITE);
        x += w;
    }
    x += U(6);
    return (int)text((float)x, top + (int)(size * 0.14f), what, size * 0.66f, C_TEXT) + U(22);
}

static void draw_menu(void)
{
    int pw = (int)s_w, ph = (int)s_h, r, y, cut = U(30);
    int list_top = U(86), lx = U(46), rx = pw - U(46);
    /* the rows share the room between the title and the help box (a gap before CLOSE MENU) */
    int row_h = (ph - U(130) - list_top - U(8)) / (s_nrows ? s_nrows : 1);
    char v[96];
    const Text *t;

    memset(s_px, 0, (size_t)s_w * s_h * 4);
    /* the panel: a top-to-bottom gradient inside a bright edge, with faint lines across */
    {
        int ew = U(2.5f) > 1 ? U(2.5f) : 2, x;
        for (y = 0; y < ph; y++) {
            float f = (float)y / (ph - 1);
            uint32_t c = RGB((int)((C_BG_TOP & 255) * (1 - f) + (C_BG_BOT & 255) * f),
                             (int)(((C_BG_TOP >> 8) & 255) * (1 - f) + ((C_BG_BOT >> 8) & 255) * f),
                             (int)(((C_BG_TOP >> 16) & 255) * (1 - f) + ((C_BG_BOT >> 16) & 255) * f));
            for (x = 0; x < pw; x++) {
                if (!chamfer_in(x, y, 0, 0, pw, ph, cut)) continue;
                put(x, y, chamfer_in(x, y, ew, ew, pw - ew, ph - ew, cut - ew / 2) ? c : C_BAND_EDGE, 255);
            }
        }
        for (r = 0; r < 5; r++) {
            int yy = ph / 3 + r * U(40);
            fill(U(24), yy, pw - U(24), yy + 1, C_TRACE);
        }
    }

    /* title */
    text((float)U(40), U(22), "SETTINGS", (float)U(36), C_WHITE);
    {
        const char *s = "HALO 2 RECOMP";
        text(pw - U(40) - text_w(s, (float)U(18)), U(34), s, (float)U(18), C_DIM);
    }
    fill(U(36), U(72), pw - U(36), U(72) + (U(2) > 0 ? U(2) : 1), C_BAND_EDGE);

    /* rows */
    for (r = 0; r < s_nrows; r++) {
        int top = list_top + r * row_h + (s_rows[r].kind >= R_CLOSE ? U(8) : 0);
        int sel = r == s_sel && !s_quit;
        float px = row_h * 0.58f > U(21) ? (float)U(21) : row_h * 0.58f;
        int ty = top + (int)((row_h - U(4) - px * 1.17f) / 2);
        t = row_text(r);
        if (sel)
            chamfer(U(32), top, pw - U(32), top + row_h - U(4), U(8), C_LIT, C_LIT_EDGE, U(1.5f) > 0 ? U(1.5f) : 1);
        text((float)lx, ty, t->label, px, s_rows[r].kind >= R_CLOSE ? (sel ? C_YELLOW : C_CYAN)
                                                                              : (sel ? C_WHITE : C_TEXT));
        value_text(r, v, sizeof v);
        if (v[0]) {
            float w = text_w(v, px);
            float vx = rx - w - (sel ? U(22) : 0);
            text(vx, ty, v, px, sel ? C_WHITE : C_CYAN);
            if (sel) {
                text(vx - U(22), ty, "<", px, C_CYAN);
                text((float)(rx - U(14)), ty, ">", px, C_CYAN);
            }
        }
    }

    /* the help box */
    {
        int top = ph - U(122), bot = ph - U(56);
        chamfer(U(32), top, pw - U(32), bot, U(8), C_HELP_BG, C_HELP_EDGE, U(1.5f) > 0 ? U(1.5f) : 1);
        t = s_quit ? NULL : row_text(s_sel);
        text_wrap(U(46), top + U(10), pw - U(92),
                  t ? t->help : s_quit == 2 ? (s_quit_yes ? setting_text("share_shaders")->help : SHARE_NO_HELP)
                  : s_quit == 3 ? (s_quit_yes ? "Your system asks for your password (a window may open behind the "
                                   "game), then System Link games from other machines show up." : s_fw_no_help)
                  : "",
                  (float)U(17), C_DIM, U(23), 2);
    }

    /* the prompts */
    {
        int top = ph - U(44), size = U(26), x = U(40);
        x = prompt(x, top, size, "A", RGB(60, 160, 60), "Enter", s_quit ? "Select" : "Change");
        x = prompt(x, top, size, "B", RGB(190, 50, 40), "Esc", s_quit ? "Back" : "Close");
        if (!s_quit) {
            text((float)x, top + (int)(size * 0.14f), s_keyboard_style ? "Arrows: move and change" :
                 "D-pad: move and change", size * 0.66f, C_DIM);
        }
    }

    /* the quit prompt over the list */
    if (s_quit) {
        int share = s_quit >= 2, fw = s_quit == 3;
        int bw = U(share ? 600 : 440), bh = U(share ? 250 : 170), bx = (pw - bw) / 2, by = U(share ? 110 : 160), i;
        const char *q = fw ? "Allow System Link through the firewall?" : share ? "Share new shaders?" : "Quit Halo 2?";
        chamfer(bx, by, bx + bw, by + bh, U(18), C_PANEL, C_LIT_EDGE, U(2) > 0 ? U(2) : 1);
        text(bx + (bw - text_w(q, (float)U(26))) / 2, by + U(22), q, (float)U(26), C_WHITE);
        if (fw) {
            char m[240];
            snprintf(m, sizeof m, "This PC's firewall (%s) blocks the answers of other machines, so their System Link "
                     "games and servers do not show here. Yes opens UDP port 30740 for the game.", h2_fw_tool());
            text_wrap(bx + U(30), by + U(66), bw - U(60), m, (float)U(17), C_TEXT, U(23), 3);
        } else if (share)
            text_wrap(bx + U(30), by + U(66), bw - U(60),
                      "Shaders the game builds while you play can be sent to the project, so later versions "
                      "have them ready and the game stutters less for everyone.", (float)U(17), C_TEXT, U(23), 3);
        for (i = 0; i < 2; i++) {
            const char *s = i ? (fw ? "YES, ALLOW" : share ? "YES, SHARE" : "YES") : "NO";
            int w = U(share ? 180 : 140), x0 = bx + bw / 2 + (i ? U(20) : -U(20) - w);
            int y0 = by + bh - U(78), on = s_quit_yes == i;
            chamfer(x0, y0, x0 + w, y0 + U(44), U(8), on ? C_LIT : C_HELP_BG, on ? C_LIT_EDGE : C_EDGE,
                    U(1.5f) > 0 ? U(1.5f) : 1);
            text(x0 + (w - text_w(s, (float)U(22))) / 2, y0 + U(10), s, (float)U(22), on ? C_YELLOW : C_TEXT);
        }
    }
}

/* the picture's rows outside the cut corners, as rectangles (the presenter copies only these) */
static void corner_rects(VkrOverlay *o, int cut)
{
    int step = cut / 10 > 2 ? cut / 10 : 2, n = 0, y;
    int pw = (int)o->w, ph = (int)o->h;
    /* top band: rows 0..cut, the left edge moving in from cut to 0 */
    for (y = 0; y < cut && n < VKR_OVERLAY_RECTS - 4; y += step) {
        int y1 = y + step > cut ? cut : y + step;
        o->rect[n][0] = cut - y1 + 1 > 0 ? cut - y1 + 1 : 0; o->rect[n][1] = y; o->rect[n][2] = pw; o->rect[n][3] = y1;
        n++;
    }
    o->rect[n][0] = 0; o->rect[n][1] = cut; o->rect[n][2] = pw; o->rect[n][3] = ph - cut;
    n++;
    for (y = ph - cut; y < ph && n < VKR_OVERLAY_RECTS; y += step) {
        int y1 = y + step > ph ? ph : y + step;
        int dy = y - (ph - cut);    /* 0 at the band's top */
        o->rect[n][0] = 0; o->rect[n][1] = y; o->rect[n][2] = pw - dy; o->rect[n][3] = y1;
        n++;
    }
    o->nrect = n;
}

/* ---- the FPS counter ---- */
static uint8_t *s_fps_px;
static uint32_t s_fps_w, s_fps_h;
static int s_fps_shown = -1;
static uint32_t s_fps_frames;
static uint64_t s_fps_t;

static int fps_setting(void)
{
    int i, n = app_menu_setting_count(), v = 0;
    for (i = 0; i < n; i++) {
        const char *name = app_menu_setting(i, &v, NULL, NULL, NULL);
        if (name && !strcmp(name, "show_fps")) return v;
    }
    return 0;
}

static int fps_overlay(uint32_t sh, VkrOverlay *o)
{
    uint64_t now = SDL_GetTicks();
    uint32_t f = halo2_gpu_flip_count();
    int dirty = 0;
    float k = sh / 800.0f;
    uint32_t w = (uint32_t)(96 * k), h = (uint32_t)(34 * k);
    if (w < 60) w = 60;
    if (h < 22) h = 22;
    if (!s_fps_t) { s_fps_t = now; s_fps_frames = f; }
    if (now - s_fps_t >= 500) {
        int fps = (int)((f - s_fps_frames) * 1000.0 / (double)(now - s_fps_t) + 0.5);
        s_fps_t = now;
        s_fps_frames = f;
        if (fps != s_fps_shown) { s_fps_shown = fps; dirty = 1; }
    }
    if (w != s_fps_w || h != s_fps_h || !s_fps_px) {
        free(s_fps_px);
        s_fps_px = (uint8_t *)malloc((size_t)w * h * 4);
        if (!s_fps_px) return 0;
        s_fps_w = w; s_fps_h = h;
        dirty = 1;
    }
    if (dirty) {
        uint8_t *keep = s_px;
        uint32_t kw = s_w, kh = s_h;
        char t[32];
        s_px = s_fps_px; s_w = w; s_h = h;
        memset(s_px, 0, (size_t)w * h * 4);
        fill(0, 0, (int)w, (int)h, RGB(4, 14, 32));
        fill(0, 0, (int)w, 2, C_BAND_EDGE);
        if (s_fps_shown >= 0) snprintf(t, sizeof t, "%d FPS", s_fps_shown);
        else snprintf(t, sizeof t, "-- FPS");
        text((w - text_w(t, h * 0.6f)) / 2, (int)(h * 0.2f), t, h * 0.6f, s_fps_shown >= 50 ? C_CYAN :
             s_fps_shown >= 28 ? C_WHITE : C_YELLOW);
        s_px = keep; s_w = kw; s_h = kh;
    }
    o->px = s_fps_px; o->w = w; o->h = h; o->pitch = w * 4;
    o->x = (int32_t)(10 * k); o->y = (int32_t)(10 * k);
    o->dirty = dirty;
    o->nrect = 0;
    return 1;
}

/* ---- the first start's shader build (as the PC's "PREPARING SHADERS", overlay.c draw_build) ---- */
static uint8_t *s_bld_px;
static uint32_t s_bld_w, s_bld_h;
static int s_bld_done = -1;
static volatile int s_bld_showing;

static int build_overlay(uint32_t sw, uint32_t sh, VkrOverlay *o)
{
    int done = 0, total = 0, dirty = 0;
    float k;
    uint32_t w, h;
    if (!halo2_shader_build_status(&done, &total)) { s_bld_showing = 0; s_bld_done = -1; return 0; }
    s_bld_showing = 1;
    k = sh / 640.0f;
    if (sw / 960.0f < k) k = sw / 960.0f;
    w = (uint32_t)(560 * k); h = (uint32_t)(220 * k);
    if (w != s_bld_w || h != s_bld_h || !s_bld_px) {
        free(s_bld_px);
        s_bld_px = (uint8_t *)malloc((size_t)w * h * 4);
        if (!s_bld_px) return 0;
        s_bld_w = w; s_bld_h = h;
        dirty = 1;
    }
    if (done != s_bld_done) { s_bld_done = done; dirty = 1; }
    if (dirty) {
        uint8_t *keep = s_px;
        uint32_t kw = s_w, kh = s_h;
        float ku = s_u;
        char line[64];
        int bx0, bx1, by, fillx;
        s_px = s_bld_px; s_w = w; s_h = h; s_u = k;
        memset(s_px, 0, (size_t)w * h * 4);
        chamfer(0, 0, (int)w, (int)h, U(22), C_PANEL, C_BAND_EDGE, U(2) > 1 ? U(2) : 2);
        {
            const char *t = "PREPARING SHADERS";
            text((w - text_w(t, (float)U(28))) / 2, U(18), t, (float)U(28), C_WHITE);
            t = "Building shaders so the game plays smoothly.";
            text((w - text_w(t, (float)U(17))) / 2, U(62), t, (float)U(17), C_TEXT);
        }
        bx0 = U(40); bx1 = (int)w - U(40); by = U(96);
        fill(bx0, by, bx1, by + U(22), RGB(16, 44, 86));
        fillx = total > 0 ? bx0 + (int)((double)(bx1 - bx0) * done / total) : bx0;
        fill(bx0, by, fillx, by + U(22), C_CYAN);
        snprintf(line, sizeof line, "%d of %d", done, total);
        text((w - text_w(line, (float)U(17))) / 2, U(126), line, (float)U(17), C_WHITE);
        {
            const char *t = "First start only. B or Esc: play now, the rest builds behind.";
            text((w - text_w(t, (float)U(14))) / 2, (int)h - U(40), t, (float)U(14), C_DIM);
        }
        s_px = keep; s_w = kw; s_h = kh; s_u = ku;
    }
    o->px = s_bld_px; o->w = w; o->h = h; o->pitch = w * 4;
    o->x = (int32_t)(sw - w) / 2; o->y = (int32_t)(sh - h) / 2;
    o->dirty = dirty;
    corner_rects(o, (int)(22 * k));
    return 1;
}

/* ---- input, on the main thread ---- */
static void close_menu(void)
{
    s_open = 0;
    s_quit = 0;
    s_releasing = 1;            /* the game reads a neutral pad until this press is let go (linux_menu_event) */
    s_hold_dir = 0;
    s_dirty = 1;
}

static int pads_released(void)
{
    int n = 0, i, b;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    int idle = 1;
    for (i = 0; ids && i < n && idle; i++) {
        SDL_Gamepad *gp = SDL_GetGamepadFromID(ids[i]);
        if (!gp) continue;
        for (b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && idle; b++)
            if (SDL_GetGamepadButton(gp, (SDL_GamepadButton)b)) idle = 0;
        if (abs(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX)) > 12000 ||
            abs(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY)) > 12000 ||
            SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 8000 ||
            SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 8000)
            idle = 0;
    }
    SDL_free(ids);
    return idle;
}

static void change(int dir)
{
    Row *row = &s_rows[s_sel];
    if (row->kind == R_SETTING) {
        int v, lo, hi, step;
        const char *name = app_menu_setting(row->setting, &v, &lo, &hi, &step);
        if (!strcmp(name, "resolution") && hi > 1) {
            /* the list: Match display (1), then 1x (0), 1.5x (2) ... 5x (9); no wrap */
            static const int ORD[] = { 1, 0, 2, 3, 4, 5, 6, 7, 8, 9 };
            int i, pos = 0, n = (int)(sizeof ORD / sizeof ORD[0]);
            for (i = 0; i < n; i++) if (ORD[i] == v) pos = i;
            pos += dir;
            if (pos < 0) pos = 0;
            if (pos >= n) pos = n - 1;
            app_menu_setting_set(row->setting, ORD[pos]);
            s_dirty = 1;
            return;
        }
        v += dir * step;
        if (hi - lo == 1) v = v > hi ? lo : (v < lo ? hi : v);     /* a switch wraps */
        if (v < lo) v = lo;
        if (v > hi) v = hi;
        app_menu_setting_set(row->setting, v);
    } else if (row->kind == R_FULLSCREEN) {
        app_linux_fullscreen(!(app_linux_fullscreen(-1) > 0));
    }
    s_dirty = 1;
}

static void share_answer(int yes)
{
    app_menu_set_value("share_shaders", yes);
    app_menu_set_value("share_asked", 1);
    fprintf(stderr, "[SHARE] the player said %s\n", yes ? "yes" : "no");
    close_menu();
}

static void *fw_allow_thread(void *arg)
{
    (void)arg;
    h2_fw_allow();
    s_fw_done = 1;
    return NULL;
}

static void fw_answer(int yes)
{
    fprintf(stderr, "[FIREWALL] the player said %s\n", yes ? "yes" : "no");
    close_menu();
    if (yes) {
        pthread_t t;
        /* the password window is the system's: out of full screen while it shows (back when it is done) */
        if (app_linux_fullscreen(-1) == 1 && app_linux_fullscreen(0) == 0) s_fw_refull = 1;
        if (pthread_create(&t, NULL, fw_allow_thread, NULL) == 0) pthread_detach(t);
    } else {
        h2_fw_remember("the player said no in the game");
    }
}

static void press(void)
{
    if (s_quit == 3) { fw_answer(s_quit_yes); return; }
    if (s_quit == 2) { share_answer(s_quit_yes); return; }
    if (s_quit) {
        if (s_quit_yes) {
            SDL_Event e;
            memset(&e, 0, sizeof e);
            e.type = SDL_EVENT_QUIT;
            fprintf(stderr, "[MENU] quit\n");
            SDL_PushEvent(&e);
        }
        s_quit = 0;
        s_dirty = 1;
        return;
    }
    switch (s_rows[s_sel].kind) {
    case R_CLOSE: close_menu(); break;
    case R_QUIT: s_quit = 1; s_quit_yes = 0; s_dirty = 1; break;
    default: change(+1); break;
    }
}

static void back(void)
{
    if (s_quit == 3) fw_answer(0);
    else if (s_quit == 2) share_answer(0);
    else if (s_quit) { s_quit = 0; s_dirty = 1; }
    else close_menu();
}

/* dir: 1 up, 2 down, 3 left, 4 right */
static void move(int dir)
{
    if (s_quit) {
        if (dir == 3 || dir == 4) { s_quit_yes = dir == 4; s_dirty = 1; }
        return;
    }
    if (dir == 1) s_sel = (s_sel + s_nrows - 1) % s_nrows;
    else if (dir == 2) s_sel = (s_sel + 1) % s_nrows;
    else change(dir == 3 ? -1 : +1);
    s_dirty = 1;
}

static void hold(int dir)
{
    s_hold_dir = dir;
    if (dir) {
        move(dir);
        s_hold_next = SDL_GetTicks() + 400;
    }
}

static void open_menu(void)
{
    if (s_open) return;
    rows_build();
    s_open = 1;
    s_releasing = 0;
    s_quit = 0;
    s_sel = 0;
    s_dirty = 1;
    s_stick_dir = 0;
    s_hold_dir = 0;
    app_menu_shown(1);
}

void app_menu_request(void)
{
    pthread_mutex_lock(&s_lock);
    open_menu();
    pthread_mutex_unlock(&s_lock);
}

int linux_menu_open(void) { return s_open; }

/* shader_share.c's one-time question: 1 when it shows now, 0 while the menu or the shader build is up */
int linux_menu_ask_share(void)
{
    int shown = 0;
    pthread_mutex_lock(&s_lock);
    if (!s_open && !s_releasing && !s_bld_showing) {
        open_menu();
        s_quit = 2;
        s_quit_yes = 1;
        shown = 1;
        fprintf(stderr, "[SHARE] asking the player\n");
    }
    pthread_mutex_unlock(&s_lock);
    return shown;
}

/* the one-time firewall question: 1 when it shows now, 0 while the menu or the shader build is up */
static int linux_menu_ask_firewall(void)
{
    int shown = 0;
    pthread_mutex_lock(&s_lock);
    if (!s_open && !s_releasing && !s_bld_showing) {
        snprintf(s_fw_no_help, sizeof s_fw_no_help, "Other machines' games will not show. To allow it later, in a "
                 "terminal: %s", h2_fw_command());
        open_menu();
        s_quit = 3;
        s_quit_yes = 1;
        shown = 1;
        fprintf(stderr, "[FIREWALL] asking the player\n");
    }
    pthread_mutex_unlock(&s_lock);
    return shown;
}

/* 20 s after the start (past the start screens), once: a firewall that drops System Link answers is asked about */
static void *fw_check_thread(void *arg)
{
    (void)arg;
    sleep(20);
    if (!h2_fw_blocked()) return NULL;
    fprintf(stderr, "[FIREWALL] %s is on and may drop System Link answers (UDP 30740); by hand: %s\n",
            h2_fw_tool(), h2_fw_command());
    while (!linux_menu_ask_firewall()) sleep(3);
    return NULL;
}

void linux_menu_firewall_start(void)
{
    pthread_t t;
    if (pthread_create(&t, NULL, fw_check_thread, NULL) == 0) pthread_detach(t);
}

/* An event from the main loop. Returns 1 when the menu took it (the game must not see it). */
int linux_menu_event(const SDL_Event *e)
{
    if (s_fw_done && s_fw_refull) { s_fw_refull = 0; app_linux_fullscreen(1); }
    int took = 0;
    pthread_mutex_lock(&s_lock);
    if (s_bld_showing && !s_open &&
        ((e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && (e->gbutton.button == SDL_GAMEPAD_BUTTON_EAST ||
                                                     e->gbutton.button == SDL_GAMEPAD_BUTTON_START ||
                                                     e->gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH)) ||
         (e->type == SDL_EVENT_KEY_DOWN && (e->key.key == SDLK_ESCAPE || e->key.key == SDLK_RETURN)))) {
        halo2_shader_build_background();       /* play now; the rest builds at idle priority */
        s_bld_showing = 0;
        fprintf(stderr, "[MENU] shader build sent to the background\n");
        took = 1;
    } else if (e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_F1 && !e->key.repeat) {
        s_keyboard_style = 1;
        if (s_open) close_menu(); else open_menu();
        took = 1;
    } else if (s_open) {
        switch (e->type) {
        case SDL_EVENT_KEY_DOWN:
            s_keyboard_style = 1;
            switch (e->key.key) {
            case SDLK_UP: case SDLK_W: move(1); break;
            case SDLK_DOWN: case SDLK_S: move(2); break;
            case SDLK_LEFT: case SDLK_A: move(3); break;
            case SDLK_RIGHT: case SDLK_D: move(4); break;
            case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: case SDLK_Z:
                if (!e->key.repeat) press();
                break;
            case SDLK_ESCAPE: case SDLK_BACKSPACE: case SDLK_X:
                if (!e->key.repeat) back();
                break;
            default: break;
            }
            took = 1;
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            if (s_keyboard_style) { s_keyboard_style = 0; s_dirty = 1; }
            switch (e->gbutton.button) {
            case SDL_GAMEPAD_BUTTON_DPAD_UP: hold(1); break;
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN: hold(2); break;
            case SDL_GAMEPAD_BUTTON_DPAD_LEFT: hold(3); break;
            case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: hold(4); break;
            case SDL_GAMEPAD_BUTTON_SOUTH: press(); break;
            case SDL_GAMEPAD_BUTTON_EAST: case SDL_GAMEPAD_BUTTON_START: back(); break;
            default: break;
            }
            took = 1;
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
            if (e->gbutton.button >= SDL_GAMEPAD_BUTTON_DPAD_UP && e->gbutton.button <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT)
                s_hold_dir = 0;
            took = 1;
            break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            if (e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX || e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
                SDL_Gamepad *gp = SDL_GetGamepadFromID(e->gaxis.which);
                int x = gp ? SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX) : 0;
                int y = gp ? SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY) : 0;
                int dir = 0;
                if (abs(y) > 20000 && abs(y) >= abs(x)) dir = y < 0 ? 1 : 2;
                else if (abs(x) > 20000) dir = x < 0 ? 3 : 4;
                else if (abs(x) < 12000 && abs(y) < 12000) dir = 0;
                else dir = s_stick_dir;     /* between the thresholds: as it was */
                if (dir != s_stick_dir) {
                    s_stick_dir = dir;
                    hold(dir);
                }
            }
            took = 1;
            break;
        default: break;
        }
    } else if (s_releasing) {
        if (pads_released()) {
            s_releasing = 0;
            app_menu_shown(0);
        }
    }
    pthread_mutex_unlock(&s_lock);
    return took;
}

/* ---- the pictures, on the presenting thread (vk_output.c) ---- */
int vkr_desktop_overlay(uint32_t sw, uint32_t sh, VkrOverlay *o, int max)
{
    int n = 0;
    pthread_mutex_lock(&s_lock);
    if (s_releasing && !s_open) {   /* the pad may be let go with no event (a disconnect): look again */
        static uint64_t next;
        uint64_t now = SDL_GetTicks();
        if (now >= next) {
            next = now + 100;
            if (pads_released()) { s_releasing = 0; app_menu_shown(0); }
        }
    }
    if (s_open && s_hold_dir && SDL_GetTicks() >= s_hold_next) {
        move(s_hold_dir);
        s_hold_next = SDL_GetTicks() + 110;
    }
    if (s_open && n < max) {
        /* the panel: 3:2, most of the screen's height, at the window's own pixel size */
        uint32_t ph = (uint32_t)(sh * 0.86f), pw = (uint32_t)(ph * 1.5f);
        if (pw > sw * 0.94f) { pw = (uint32_t)(sw * 0.94f); ph = (uint32_t)(pw / 1.5f); }
        if (pw < 300 || ph < 200) { pw = sw; ph = sh; }
        if (pw != s_w || ph != s_h || !s_px) {
            free(s_px);
            s_px = (uint8_t *)malloc((size_t)pw * ph * 4);
            s_w = pw; s_h = ph;
            s_u = ph / 600.0f;
            s_dirty = 1;
        }
        if (s_px) {
            VkrOverlay *ov = &o[n++];
            if (s_dirty) draw_menu();
            ov->px = s_px; ov->w = pw; ov->h = ph; ov->pitch = pw * 4;
            ov->x = (int32_t)(sw - pw) / 2;
            ov->y = (int32_t)(sh - ph) / 2;
            ov->dirty = s_dirty;
            corner_rects(ov, U(30));
            s_dirty = 0;
        }
    }
    if (!s_open && n < max)
        n += build_overlay(sw, sh, &o[n]);
    else
        s_bld_showing = 0;
    if (n < max && fps_setting())
        n += fps_overlay(sh, &o[n]);
    else {
        s_fps_t = 0;
        s_fps_shown = -1;
    }
    pthread_mutex_unlock(&s_lock);
    return n;
}
