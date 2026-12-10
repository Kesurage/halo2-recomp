/* BC1-5 and BC7 to RGBA8 (vk_bc.h). */
#include "vk_bc.h"
#include <string.h>

static void rgb565(uint16_t c, uint8_t *o)
{
    uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    o[0] = (uint8_t)((r << 3) | (r >> 2));
    o[1] = (uint8_t)((g << 2) | (g >> 4));
    o[2] = (uint8_t)((b << 3) | (b >> 2));
    o[3] = 255;
}

/* the colour half of a BC1/2/3 block; `opaque4` forces the four-colour mode (BC2/3) */
static void color_block(const uint8_t *b, uint8_t px[16][4], int opaque4)
{
    uint8_t pal[4][4];
    uint16_t c0 = (uint16_t)(b[0] | (b[1] << 8)), c1 = (uint16_t)(b[2] | (b[3] << 8));
    uint32_t idx = (uint32_t)b[4] | ((uint32_t)b[5] << 8) | ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 24);
    int i, k;
    rgb565(c0, pal[0]);
    rgb565(c1, pal[1]);
    if (c0 > c1 || opaque4) {
        for (k = 0; k < 3; k++) {
            pal[2][k] = (uint8_t)((2 * pal[0][k] + pal[1][k] + 1) / 3);
            pal[3][k] = (uint8_t)((pal[0][k] + 2 * pal[1][k] + 1) / 3);
        }
        pal[2][3] = pal[3][3] = 255;
    } else {
        for (k = 0; k < 3; k++) pal[2][k] = (uint8_t)((pal[0][k] + pal[1][k]) / 2);
        pal[2][3] = 255;
        pal[3][0] = pal[3][1] = pal[3][2] = pal[3][3] = 0;
    }
    for (i = 0; i < 16; i++) memcpy(px[i], pal[(idx >> (2 * i)) & 3], 4);
}

/* a BC4 channel (also BC3 alpha, BC5 red/green) */
static void channel_block(const uint8_t *b, uint8_t out[16])
{
    uint8_t pal[8];
    uint64_t bits = 0;
    int i;
    pal[0] = b[0];
    pal[1] = b[1];
    if (pal[0] > pal[1])
        for (i = 1; i < 7; i++) pal[i + 1] = (uint8_t)(((7 - i) * pal[0] + i * pal[1] + 3) / 7);
    else {
        for (i = 1; i < 5; i++) pal[i + 1] = (uint8_t)(((5 - i) * pal[0] + i * pal[1] + 2) / 5);
        pal[6] = 0;
        pal[7] = 255;
    }
    for (i = 0; i < 6; i++) bits |= (uint64_t)b[2 + i] << (8 * i);
    for (i = 0; i < 16; i++) out[i] = pal[(bits >> (3 * i)) & 7];
}

/* ---- BC7 ---- */
typedef struct { const uint8_t *p; uint32_t pos; } Bits;
static uint32_t getb(Bits *s, uint32_t n)
{
    uint32_t v = 0, i;
    for (i = 0; i < n; i++, s->pos++) v |= (uint32_t)((s->p[s->pos >> 3] >> (s->pos & 7)) & 1) << i;
    return v;
}

static const uint16_t bc7_p2[64] = {
    0xCCCC,0x8888,0xEEEE,0xECC8,0xC880,0xFEEC,0xFEC8,0xEC80,0xC800,0xFFEC,0xFE80,0xE800,0xFFE8,0xFF00,0xFFF0,0xF000,
    0xF710,0x008E,0x7100,0x08CE,0x008C,0x7310,0x3100,0x8CCE,0x088C,0x3110,0x6666,0x366C,0x17E8,0x0FF0,0x718E,0x399C,
    0xAAAA,0xF0F0,0x5A5A,0x33CC,0x3C3C,0x55AA,0x9696,0xA55A,0x73CE,0x13C8,0x324C,0x3BDC,0x6996,0xC33C,0x9966,0x0660,
    0x0272,0x04E4,0x4E40,0x2720,0xC936,0x936C,0x39C6,0x639C,0x9336,0x9CC6,0x817E,0xE718,0xCCF0,0x0FCC,0x7744,0xEE22 };
static const uint32_t bc7_p3[64] = {
    0xAA685050,0x6A5A5040,0x5A5A4200,0x5450A0A8,0xA5A50000,0xA0A05050,0x5555A0A0,0x5A5A5050,0xAA550000,0xAA555500,
    0xAAAA5500,0x90909090,0x94949494,0xA4A4A4A4,0xA9A59450,0x2A0A4250,0xA5945040,0x0A425054,0xA5A5A500,0x55A0A0A0,
    0xA8A85454,0x6A6A4040,0xA4A45000,0x1A1A0500,0x0050A4A4,0xAAA59090,0x14696914,0x69691400,0xA08585A0,0xAA821414,
    0x50A4A450,0x6A5A0200,0xA9A58000,0x5090A0A8,0xA8A09050,0x24242424,0x00AA5500,0x24924924,0x24499224,0x50A50A50,
    0x500AA550,0xAAAA4444,0x66660000,0xA5A0A5A0,0x50A050A0,0x69286928,0x44AAAA44,0x66666600,0xAA444444,0x54A854A8,
    0x95809580,0x96969600,0xA85454A8,0x80959580,0xAA141414,0x96960000,0xAAAA1414,0xA05050A0,0xA0A5A5A0,0x96000000,
    0x40804080,0xA9A8A9A8,0xAAAAAA44,0x2A4A5254 };
static const uint8_t bc7_a2[64] = {
    15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15, 2, 8, 2, 2, 8, 8,15, 2, 8, 2, 2, 8, 8, 2, 2,
    15,15, 6, 8, 2, 8,15,15, 2, 8, 2, 2, 2,15,15, 6, 6, 2, 6, 8,15,15, 2, 2,15,15,15,15,15, 2, 2,15 };
static const uint8_t bc7_a3a[64] = {
     3, 3,15,15, 8, 3,15,15, 8, 8, 6, 6, 6, 5, 3, 3, 3, 3, 8,15, 3, 3, 6,10, 5, 8, 8, 6, 8, 5,15,15,
     8,15, 3, 5, 6,10, 8,15,15, 3,15, 5,15,15,15,15, 3,15, 5, 5, 5, 8, 5,10, 5,10, 8,13,15,12, 3, 3 };
static const uint8_t bc7_a3b[64] = {
    15, 8, 8, 3,15,15, 3, 8,15,15,15,15,15,15,15, 8,15, 8,15, 3,15, 8,15, 8, 3,15, 6,10,15,15,10, 8,
    15, 3,15,10,10, 8, 9,10, 6,15, 8,15, 3, 6, 6, 8,15, 3,15,15,15,15,15,15,15,15,15,15, 3,15,15, 8 };
static const uint8_t w2[4] = { 0, 21, 43, 64 };
static const uint8_t w3[8] = { 0, 9, 18, 27, 37, 46, 55, 64 };
static const uint8_t w4[16] = { 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 };

static uint8_t interp(uint8_t a, uint8_t b, uint32_t idx, uint32_t bits)
{
    uint32_t w = bits == 2 ? w2[idx] : bits == 3 ? w3[idx] : w4[idx];
    return (uint8_t)(((64 - w) * a + w * b + 32) >> 6);
}

static void bc7_block(const uint8_t *blk, uint8_t px[16][4])
{
    static const struct { uint8_t ns, pb, rb, isb, cb, ab, epb, spb, ib, ib2; } M[8] = {
        {3,4,0,0,4,0,1,0,3,0}, {2,6,0,0,6,0,0,1,3,0}, {3,6,0,0,5,0,0,0,2,0}, {2,6,0,0,7,0,1,0,2,0},
        {1,0,2,1,5,6,0,0,2,3}, {1,0,2,0,7,8,0,0,2,2}, {1,0,0,0,7,7,1,0,4,0}, {2,6,0,0,5,5,1,0,2,0} };
    Bits s = { blk, 0 };
    uint32_t mode = 0, part = 0, rot = 0, isel = 0, i, c, e;
    uint8_t ep[6][4];
    uint32_t ns, nep;
    while (mode < 8 && !getb(&s, 1)) mode++;
    if (mode == 8) { memset(px, 0, 64); return; }
    ns = M[mode].ns;
    nep = ns * 2;
    part = getb(&s, M[mode].pb);
    rot = getb(&s, M[mode].rb);
    isel = getb(&s, M[mode].isb);
    for (c = 0; c < 3; c++)
        for (e = 0; e < nep; e++) ep[e][c] = (uint8_t)getb(&s, M[mode].cb);
    for (e = 0; e < nep; e++) ep[e][3] = M[mode].ab ? (uint8_t)getb(&s, M[mode].ab) : 255;
    {
        uint32_t cb = M[mode].cb, ab = M[mode].ab;
        if (M[mode].epb || M[mode].spb) {
            uint32_t p[6];
            for (e = 0; e < nep; e++) p[e] = M[mode].epb ? getb(&s, 1) : 0;
            if (M[mode].spb) { uint32_t a = getb(&s, 1), b = getb(&s, 1); p[0] = p[1] = a; p[2] = p[3] = b; }
            for (e = 0; e < nep; e++) {
                for (c = 0; c < 3; c++) ep[e][c] = (uint8_t)((ep[e][c] << 1) | p[e]);
                if (ab) ep[e][3] = (uint8_t)((ep[e][3] << 1) | p[e]);
            }
            cb++;
            if (ab) ab++;
        }
        for (e = 0; e < nep; e++) {
            for (c = 0; c < 3; c++) ep[e][c] = (uint8_t)((ep[e][c] << (8 - cb)) | (ep[e][c] >> (2 * cb - 8)));
            if (ab) ep[e][3] = (uint8_t)((ep[e][3] << (8 - ab)) | (ep[e][3] >> (2 * ab - 8)));
        }
    }
    {
        uint32_t ib = M[mode].ib, ib2 = M[mode].ib2;
        uint32_t idx[16], idx2[16];
        for (i = 0; i < 16; i++) {
            uint32_t sub = ns == 2 ? (bc7_p2[part] >> i) & 1 : ns == 3 ? (bc7_p3[part] >> (2 * i)) & 3 : 0;
            int anchor = i == 0 || (ns == 2 && sub == 1 && i == bc7_a2[part]) ||
                         (ns == 3 && ((sub == 1 && i == bc7_a3a[part]) || (sub == 2 && i == bc7_a3b[part])));
            idx[i] = getb(&s, anchor ? ib - 1 : ib);
        }
        if (ib2)
            for (i = 0; i < 16; i++) idx2[i] = getb(&s, i == 0 ? ib2 - 1 : ib2);
        for (i = 0; i < 16; i++) {
            uint32_t sub = ns == 2 ? (bc7_p2[part] >> i) & 1 : ns == 3 ? (bc7_p3[part] >> (2 * i)) & 3 : 0;
            uint8_t *a = ep[2 * sub], *b = ep[2 * sub + 1];
            uint32_t ci = idx[i], ai = idx[i], cbits = ib, abits = ib;
            if (ib2) {
                if (isel) { ci = idx2[i]; cbits = ib2; }
                else { ai = idx2[i]; abits = ib2; }
            }
            for (c = 0; c < 3; c++) px[i][c] = interp(a[c], b[c], ci, cbits);
            px[i][3] = interp(a[3], b[3], ai, abits);
            if (rot) { uint8_t t = px[i][3]; px[i][3] = px[i][rot - 1]; px[i][rot - 1] = t; }
        }
    }
}

void vkd_bc_decode(int bc, const uint8_t *src, uint32_t pitch, uint32_t w, uint32_t h, uint8_t *out,
                   uint32_t out_pitch)
{
    uint32_t bx, by, bw = (w + 3) / 4, bh = (h + 3) / 4, bsize = (bc == 1 || bc == 4) ? 8 : 16, i;
    for (by = 0; by < bh; by++)
        for (bx = 0; bx < bw; bx++) {
            const uint8_t *b = src + (size_t)by * pitch + (size_t)bx * bsize;
            uint8_t px[16][4], ch[16], ch2[16];
            switch (bc) {
            case 1: color_block(b, px, 0); break;
            case 2:
                color_block(b + 8, px, 1);
                for (i = 0; i < 16; i++) { uint32_t a = (b[i / 2] >> ((i & 1) * 4)) & 15; px[i][3] = (uint8_t)(a * 17); }
                break;
            case 3:
                color_block(b + 8, px, 1);
                channel_block(b, ch);
                for (i = 0; i < 16; i++) px[i][3] = ch[i];
                break;
            case 4:
                channel_block(b, ch);
                for (i = 0; i < 16; i++) { px[i][0] = ch[i]; px[i][1] = px[i][2] = 0; px[i][3] = 255; }
                break;
            case 5:
                channel_block(b, ch);
                channel_block(b + 8, ch2);
                for (i = 0; i < 16; i++) { px[i][0] = ch[i]; px[i][1] = ch2[i]; px[i][2] = 0; px[i][3] = 255; }
                break;
            default: bc7_block(b, px); break;
            }
            for (i = 0; i < 16; i++)
                memcpy(out + (size_t)(by * 4 + i / 4) * out_pitch + (size_t)(bx * 4 + i % 4) * 4, px[i], 4);
        }
}
