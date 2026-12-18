/* lcd_draw.h - drawing for the Pi's 240x240 LCD HAT: a framebuffer, boxes, scaled DejaVu Sans Bold, comic lettering.
 * Shared by the hub (lcd_hub_main.c) and the servers' screens; static functions, included once per program part.
 * The includer defines W, H and the two colours comic lettering uses: C_INK (outline) and C_RED (shadow). */
#ifndef LCD_DRAW_H
#define LCD_DRAW_H
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef MF_PX                /* DejaVu Sans Bold at 48 px, scaled down here. A program may include a larger font of the */
#include "lcd_font.h"        /* same layout first (the Halo 2 game's adds CJK glyphs): only mf_glyphs[0..190] (Latin-1) */
#endif                       /* and their x, y, w, h, adv4, off fields are read here. */
#define LCD_UNUSED __attribute__((unused))   /* each program part uses some of these */

static uint16_t s_fb[W * H];
static uint8_t s_mask[W * H];          /* comic lettering is drawn here first, then outlined */
static int s_to_mask;
static LCD_UNUSED uint16_t rgb(uint32_t c) { return (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F)); }
static LCD_UNUSED void fill(int x0, int y0, int x1, int y1, uint32_t c)
{
    uint16_t v = rgb(c);
    int x, y;
    for (y = y0 < 0 ? 0 : y0; y < y1 && y < H; y++)
        for (x = x0 < 0 ? 0 : x0; x < x1 && x < W; x++) s_fb[y * W + x] = v;
}
static LCD_UNUSED void put(int x, int y, uint32_t c, int a)
{
    uint16_t d;
    int r, g, b;
    if (x < 0 || y < 0 || x >= W || y >= H || a <= 0) return;
    if (a > 255) a = 255;
    if (s_to_mask) { if (a > s_mask[y * W + x]) s_mask[y * W + x] = (uint8_t)a; return; }
    d = s_fb[y * W + x];
    r = ((d >> 11) & 31) * 255 / 31; g = ((d >> 5) & 63) * 255 / 63; b = (d & 31) * 255 / 31;
    r += (((int)(c >> 16 & 255) - r) * a) / 255;
    g += (((int)(c >> 8 & 255) - g) * a) / 255;
    b += (((int)(c & 255) - b) * a) / 255;
    s_fb[y * W + x] = rgb((uint32_t)(r << 16 | g << 8 | b));
}
static LCD_UNUSED const MfGlyph *glyph(unsigned c)
{
    if (c >= 32 && c <= 126) return &mf_glyphs[c - 32];
    if (c >= 160 && c <= 255) return &mf_glyphs[95 + c - 160];
    return &mf_glyphs['?' - 32];
}
static LCD_UNUSED float text_w(const char *s, float px)
{
    float w = 0, k = px / MF_PX;
    for (; *s; s++) w += glyph((unsigned char)*s)->adv4 * 0.25f * k;
    return w;
}
static LCD_UNUSED float text(float x, int top, const char *s, float px, uint32_t c)
{
    float k = px / MF_PX;
    for (; *s; s++) {
        const MfGlyph *g = glyph((unsigned char)*s);
        if (g->w && g->h) {
            float gx = x + g->x * k, gy = top + g->y * k;
            int tx0 = (int)floorf(gx), ty0 = (int)floorf(gy), tx1 = (int)ceilf(gx + g->w * k), ty1 = (int)ceilf(gy + g->h * k);
            int tx, ty;
            const uint8_t *bits = mf_bits + g->off;
            for (ty = ty0; ty < ty1; ty++)
                for (tx = tx0; tx < tx1; tx++) {
                    float sx0 = (tx - gx) / k, sy0 = (ty - gy) / k, sx1 = (tx + 1 - gx) / k, sy1 = (ty + 1 - gy) / k;
                    int ix0 = (int)floorf(sx0), iy0 = (int)floorf(sy0), ix1 = (int)ceilf(sx1), iy1 = (int)ceilf(sy1), ix, iy;
                    float sum = 0, area = 0;
                    for (iy = iy0; iy < iy1; iy++)
                        for (ix = ix0; ix < ix1; ix++) {
                            float ox = fminf(sx1, ix + 1.0f) - fmaxf(sx0, (float)ix);
                            float oy = fminf(sy1, iy + 1.0f) - fmaxf(sy0, (float)iy);
                            if (ox <= 0 || oy <= 0) continue;
                            area += ox * oy;
                            if (ix >= 0 && iy >= 0 && ix < g->w && iy < g->h) sum += bits[iy * g->w + ix] * ox * oy;
                        }
                    if (area > 0) put(tx, ty, c, (int)(sum / area + 0.5f));
                }
        }
        x += g->adv4 * 0.25f * k;
    }
    return x;
}
static LCD_UNUSED void text_fit(int x, int top, int maxw, const char *s, float px, uint32_t c)
{
    char b[80];
    size_t n;
    snprintf(b, sizeof b, "%s", s);
    for (n = strlen(b); n > 2 && text_w(b, px) > maxw; n--) { b[n - 3] = '.'; b[n - 2] = '.'; b[n - 1] = 0; }
    text(x, top, b, px, c);
}
static LCD_UNUSED uint32_t mix(uint32_t a, uint32_t b, int t, int n)
{
    uint32_t o = 0;
    int k;
    for (k = 0; k < 24; k += 8) {
        int x = (int)(a >> k & 255), y = (int)(b >> k & 255);
        o |= (uint32_t)(x + (y - x) * t / n) << k;
    }
    return o;
}
/* a rounded box, as the game's windows: its fill, then an edge ew pixels wide (NO_FILL: the edge only) */
#define NO_FILL 0xFF000000u
static LCD_UNUSED void rbox(int x0, int y0, int x1, int y1, int r, uint32_t f, uint32_t e, int ew)
{
    int x, y;
    for (y = y0 < 0 ? 0 : y0; y < y1 && y < H; y++)
        for (x = x0 < 0 ? 0 : x0; x < x1 && x < W; x++) {
            float px = x + 0.5f, py = y + 0.5f, in, a;
            float cx = px < x0 + r ? x0 + r : px > x1 - r ? x1 - r : px;
            float cy = py < y0 + r ? y0 + r : py > y1 - r ? y1 - r : py;
            float d = hypotf(px - cx, py - cy);
            in = d > 0 ? r - d : fminf(fminf(px - x0, x1 - px), fminf(py - y0, y1 - py));
            a = in + 0.5f;
            if (a <= 0) continue;
            if (a > 1) a = 1;
            if (f != NO_FILL) put(x, y, f, (int)(a * 255));
            if (ew > 0) { float b = ew - in + 0.5f; if (b > 0) put(x, y, e, (int)(a * (b > 1 ? 1 : b) * 255)); }
        }
}
static LCD_UNUSED void disc(float cx, float cy, float r, uint32_t c)
{
    int x, y;
    for (y = (int)(cy - r - 1); y <= (int)(cy + r + 1); y++)
        for (x = (int)(cx - r - 1); x <= (int)(cx + r + 1); x++) {
            float a = r + 0.5f - hypotf(x + 0.5f - cx, y + 0.5f - cy);
            if (a > 0) put(x, y, c, (int)((a > 1 ? 1 : a) * 255));
        }
}
/* the game's comic halftone: dots on a grid, growing toward one corner */
static LCD_UNUSED void halftone(int x0, int y0, int x1, int y1, uint32_t c, int cell, int grow_right, int grow_down)
{
    int w = x1 - x0, h = y1 - y0, x, y, row = 0;
    for (y = y0; y < y1; y += cell, row++)
        for (x = x0 + ((row & 1) ? cell / 2 : 0); x < x1; x += cell) {
            int tx = grow_right ? (x - x0) * 100 / w : (x1 - x) * 100 / w;
            int ty = grow_down ? (y - y0) * 100 / h : (y1 - y) * 100 / h;
            float rad = cell * (tx + ty) / 400.0f;
            if (rad > cell / 2.0f) rad = cell / 2.0f;
            if (rad >= 0.6f) disc((float)x, (float)y, rad, c);
        }
}
static LCD_UNUSED void tri(int cx, int cy, int s, int dir, uint32_t c)        /* an arrowhead: dir -1 left, 1 right */
{
    int x, y;
    for (y = -s; y <= s; y++)
        for (x = 0; x <= s - abs(y); x++) put(dir > 0 ? cx - s / 2 + x : cx + s / 2 - x, cy + y, c, 255);
}
static LCD_UNUSED void diamond(int cx, int cy, int r, uint32_t c)
{
    int x, y;
    for (y = -r; y <= r; y++)
        for (x = -r; x <= r; x++) if (abs(x) + abs(y) <= r) put(cx + x, cy + y, c, 255);
}
/* the game's comic lettering: letters with a dark outline, over a red shadow */
static LCD_UNUSED void comic_pass(int bx0, int by0, int bx1, int by1, int dx, int dy, uint32_t c, int o)
{
    int x, y, i, j;
    for (y = by0; y < by1; y++)
        for (x = bx0; x < bx1; x++) {
            int sx = x - dx, sy = y - dy, m = 0, f = 0;
            for (j = -o; j <= o; j++)
                for (i = -o; i <= o; i++) {
                    int u = sx + i, v = sy + j;
                    if (u >= bx0 && v >= by0 && u < bx1 && v < by1 && s_mask[v * W + u] > m) m = s_mask[v * W + u];
                }
            if (sx >= bx0 && sy >= by0 && sx < bx1 && sy < by1) f = s_mask[sy * W + sx];
            if (m) put(x, y, C_INK, m);
            if (f) put(x, y, c, f);
        }
}
static LCD_UNUSED void comic(float x, int top, const char *s, float px, uint32_t c, int o)
{
    int sh = o + (o + 1) / 2, pad = o + sh + 1, y;
    int bx0 = (int)x - pad, by0 = top - pad, bx1 = (int)(x + text_w(s, px)) + pad + 1, by1 = top + (int)(px * 1.3f) + pad;
    if (bx0 < 0) bx0 = 0;
    if (by0 < 0) by0 = 0;
    if (bx1 > W) bx1 = W;
    if (by1 > H) by1 = H;
    if (bx1 <= bx0 || by1 <= by0) return;
    for (y = by0; y < by1; y++) memset(&s_mask[y * W + bx0], 0, (size_t)(bx1 - bx0));
    s_to_mask = 1; text(x, top, s, px, 0); s_to_mask = 0;
    comic_pass(bx0, by0, bx1, by1, sh, sh, C_RED, o);
    comic_pass(bx0, by0, bx1, by1, 0, 0, c, o);
}
static LCD_UNUSED void fit(char *b, size_t bn, const char *s, int maxw, float px)
{
    size_t n;
    snprintf(b, bn, "%s", s);
    for (n = strlen(b); n > 2 && text_w(b, px) > maxw; n--) { b[n - 3] = '.'; b[n - 2] = '.'; b[n - 1] = 0; }
}
static LCD_UNUSED void comic_fit(int x, int top, int maxw, const char *s, float px, uint32_t c, int o)
{
    char b[80];
    fit(b, sizeof b, s, maxw, px);
    comic((float)x, top, b, px, c, o);
}
static LCD_UNUSED void comic_mid(int cx, int top, int maxw, const char *s, float px, uint32_t c, int o)   /* centred on cx */
{
    char b[80];
    fit(b, sizeof b, s, maxw, px);
    comic(cx - text_w(b, px) / 2, top, b, px, c, o);
}
#endif
