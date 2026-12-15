/* vk_etc.c - ETC2 texture compression for GPUs without BC (Android: Mali, Adreno).
 *
 * Hi-res texture packs are BC7; decoded to RGBA8 they read 4 bytes a texel, and on the onn tablet (Mali-G57, 2x
 * resolution) that bandwidth cost ~14 ms of GPU a frame (16-bit textures halved it: 59 -> 45 ms). ETC2 is the
 * compressed format every Android GPU reads: ETC2 RGB 0.5 bytes a texel for opaque textures, ETC2 RGBA8 (EAC alpha)
 * 1 byte with alpha.
 *
 * The encoder is quick rather than exhaustive (it runs on the texture loader threads, once per texture; the result is
 * kept on disk by vk_tex_pack.c): ETC1 individual and differential modes, both flips, all 8 tables, each pixel's
 * modifier chosen along the grey axis (exact when no channel clamps), the base colour the half's average. Alpha:
 * EAC, base the block's midpoint, the multiplier from its range, all 16 tables. */
#include <stdint.h>
#include <string.h>

static const int s_etc_tab[8][2] = { { 2, 8 }, { 5, 17 }, { 9, 29 }, { 13, 42 }, { 18, 60 }, { 24, 80 }, { 33, 106 }, { 47, 183 } };
static const int s_eac_tab[16][8] = {
    { -3, -6, -9, -15, 2, 5, 8, 14 }, { -3, -7, -10, -13, 2, 6, 9, 12 }, { -2, -5, -8, -13, 1, 4, 7, 12 },
    { -2, -4, -6, -13, 1, 3, 5, 12 }, { -3, -6, -8, -12, 2, 5, 7, 11 }, { -3, -7, -9, -11, 2, 6, 8, 10 },
    { -4, -7, -8, -11, 3, 6, 7, 10 }, { -3, -5, -8, -11, 2, 4, 7, 10 }, { -2, -6, -8, -10, 1, 5, 7, 9 },
    { -2, -5, -8, -10, 1, 4, 7, 9 }, { -2, -4, -8, -10, 1, 3, 7, 9 }, { -2, -5, -7, -10, 1, 4, 6, 9 },
    { -3, -4, -7, -10, 2, 3, 6, 9 }, { -1, -2, -3, -10, 0, 1, 2, 9 }, { -4, -6, -8, -9, 3, 5, 7, 8 },
    { -3, -5, -7, -9, 2, 4, 6, 8 } };

static int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

/* one half block (8 pixels, px[i][0..2]) against base colour b: the best table, its error and per-pixel indices.
 * Unclamped, a pixel's error is a constant plus (d - 3m)^2 / 3, d its summed offset from the base and m the modifier,
 * so the table and modifiers are chosen on d alone; the exact error (clamping) is counted for the winner only. */
static unsigned half_fit(const int px[8][3], const int b[3], int *table, unsigned idx[8])
{
    int d[8], ad[8], i, t, bt = 0;
    unsigned best = ~0u, err = 0;
    for (i = 0; i < 8; i++) {
        d[i] = (px[i][0] - b[0]) + (px[i][1] - b[1]) + (px[i][2] - b[2]);
        ad[i] = d[i] < 0 ? -d[i] : d[i];
    }
    for (t = 0; t < 8; t++) {
        const int a3 = 3 * s_etc_tab[t][0], c3 = 3 * s_etc_tab[t][1], mid = a3 + c3;
        unsigned e = 0;
        for (i = 0; i < 8; i++) {
            int r = 2 * ad[i] > mid ? ad[i] - c3 : ad[i] - a3;
            e += (unsigned)(r * r);
        }
        if (e < best) { best = e; bt = t; }
    }
    {
        const int a = s_etc_tab[bt][0], c = s_etc_tab[bt][1], mid = 3 * (a + c);
        for (i = 0; i < 8; i++) {
            int large = 2 * ad[i] > mid, neg = d[i] < 0, m = large ? c : a, ch;
            if (neg) m = -m;
            idx[i] = (unsigned)(large + 2 * neg);       /* 0 +a, 1 +c, 2 -a, 3 -c */
            for (ch = 0; ch < 3; ch++) {
                int e = px[i][ch] - clamp255(b[ch] + m);
                err += (unsigned)(e * e);
            }
        }
    }
    *table = bt;
    return err;
}

/* pixel (x, y) of the block -> which half (flip 0: left/right, flip 1: top/bottom) and its slot there */
static void half_pixels(const uint8_t blk[16][4], int flip, int half, int px[8][3], int pos[8])
{
    int n = 0, x, y;
    for (x = 0; x < 4; x++)
        for (y = 0; y < 4; y++) {
            int h = flip ? (y >= 2) : (x >= 2);
            if (h != half) continue;
            px[n][0] = blk[y * 4 + x][0];
            px[n][1] = blk[y * 4 + x][1];
            px[n][2] = blk[y * 4 + x][2];
            pos[n] = x * 4 + y;
            n++;
        }
}

static void put64(uint8_t *o, uint64_t v)
{
    int i;
    for (i = 0; i < 8; i++) o[i] = (uint8_t)(v >> (56 - 8 * i));
}

/* ETC2 RGB block (ETC1 modes only: they decode the same in ETC2 as long as differential mode never overflows) */
static void etc_rgb_block(const uint8_t blk[16][4], uint8_t out[8])
{
    uint64_t best_bits = 0;
    unsigned best = ~0u;
    int flip;
    for (flip = 0; flip < 2; flip++) {
        int px[2][8][3], pos[2][8], avg[2][3], h, ch, mode;
        for (h = 0; h < 2; h++) {
            int i;
            half_pixels(blk, flip, h, px[h], pos[h]);
            for (ch = 0; ch < 3; ch++) {
                int s = 0;
                for (i = 0; i < 8; i++) s += px[h][i][ch];
                avg[h][ch] = (s + 4) / 8;
            }
        }
        for (mode = 0; mode < 2; mode++) {          /* 0 individual (444 + 444), 1 differential (555 + 333 delta) */
            int q[2][3], b[2][3], ok = 1, t[2];
            unsigned idx[2][8], err = 0;
            for (h = 0; h < 2; h++)
                for (ch = 0; ch < 3; ch++) {
                    if (mode == 0) {
                        q[h][ch] = (avg[h][ch] * 15 + 127) / 255;
                        b[h][ch] = q[h][ch] << 4 | q[h][ch];
                    } else {
                        q[h][ch] = (avg[h][ch] * 31 + 127) / 255;
                        b[h][ch] = q[h][ch] << 3 | q[h][ch] >> 2;
                    }
                }
            if (mode == 1)
                for (ch = 0; ch < 3; ch++) {
                    int dlt = q[1][ch] - q[0][ch];
                    if (dlt < -4 || dlt > 3) { ok = 0; break; }
                }
            if (!ok) continue;
            for (h = 0; h < 2; h++) {
                err += half_fit((const int (*)[3])px[h], b[h], &t[h], idx[h]);
                if (err >= best) break;
            }
            if (err < best) {
                uint64_t v = 0;
                unsigned msb = 0, lsb = 0;
                int i;
                best = err;
                if (mode == 0)
                    v = (uint64_t)q[0][0] << 60 | (uint64_t)q[1][0] << 56 | (uint64_t)q[0][1] << 52 |
                        (uint64_t)q[1][1] << 48 | (uint64_t)q[0][2] << 44 | (uint64_t)q[1][2] << 40;
                else
                    v = (uint64_t)q[0][0] << 59 | (uint64_t)((q[1][0] - q[0][0]) & 7) << 56 |
                        (uint64_t)q[0][1] << 51 | (uint64_t)((q[1][1] - q[0][1]) & 7) << 48 |
                        (uint64_t)q[0][2] << 43 | (uint64_t)((q[1][2] - q[0][2]) & 7) << 40 | (uint64_t)1 << 33;
                v |= (uint64_t)t[0] << 37 | (uint64_t)t[1] << 34 | (uint64_t)flip << 32;
                for (h = 0; h < 2; h++)
                    for (i = 0; i < 8; i++) {
                        /* index bits: msb = modifier is negative, lsb = the large one */
                        unsigned k = idx[h][i], m = (k == 2 || k == 3), l = (k == 1 || k == 3);
                        msb |= m << pos[h][i];
                        lsb |= l << pos[h][i];
                    }
                best_bits = v | (uint64_t)msb << 16 | lsb;
            }
        }
    }
    put64(out, best_bits);
}

/* EAC alpha block */
static void eac_alpha_block(const uint8_t blk[16][4], uint8_t out[8])
{
    int mn = 255, mx = 0, i, t, mult;
    uint64_t best_bits = 0;
    unsigned best = ~0u;
    for (i = 0; i < 16; i++) {
        if (blk[i][3] < mn) mn = blk[i][3];
        if (blk[i][3] > mx) mx = blk[i][3];
    }
    if (mn == mx) {     /* flat: table 13 has a 0 entry (index 4) */
        uint64_t v = (uint64_t)mn << 56 | (uint64_t)1 << 52 | (uint64_t)13 << 48;
        for (i = 0; i < 16; i++) v |= (uint64_t)4 << (45 - 3 * i);
        put64(out, v);
        return;
    }
    for (t = 0; t < 16; t++) {
        int lo = s_eac_tab[t][3], hi = s_eac_tab[t][7], span = hi - lo, m0;
        m0 = (mx - mn + span - 1) / span;
        for (mult = m0; mult <= m0; mult++) {
            int base, bi;
            if (mult < 1) mult = 1;
            if (mult > 15) mult = 15;
            base = clamp255((mn + mx + 1) / 2 - (lo + hi) * mult / 2);
            for (bi = 0; bi < 1; bi++) {
                int bs = base;
                unsigned err = 0;
                uint64_t v = (uint64_t)bs << 56 | (uint64_t)mult << 52 | (uint64_t)t << 48;
                for (i = 0; i < 16 && err < best; i++) {
                    int x = i / 4, y = i % 4, a = blk[y * 4 + x][3], k, bk = 0;
                    unsigned be = ~0u;
                    for (k = 0; k < 8; k++) {
                        int e = a - clamp255(bs + s_eac_tab[t][k] * mult);
                        unsigned ee = (unsigned)(e * e);
                        if (ee < be) { be = ee; bk = k; }
                    }
                    err += be;
                    v |= (uint64_t)bk << (45 - 3 * i);      /* pixel order: down each column */
                }
                if (err < best) { best = err; best_bits = v; }
            }
        }
    }
    put64(out, best_bits);
}

/* RGBA8 (pitch bytes a row) -> ETC2 blocks, row by row of 4x4 blocks: 8 bytes a block (RGB) or 16 (alpha, then RGB) */
void vkr_etc2_encode(const uint8_t *rgba, uint32_t pitch, uint32_t w, uint32_t h, int alpha, uint8_t *out)
{
    uint32_t bx, by, bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (by = 0; by < bh; by++)
        for (bx = 0; bx < bw; bx++) {
            uint8_t blk[16][4];
            uint32_t x, y;
            for (y = 0; y < 4; y++)
                for (x = 0; x < 4; x++) {
                    uint32_t sx = bx * 4 + x, sy = by * 4 + y;
                    if (sx >= w) sx = w - 1;        /* edge blocks repeat the last texel */
                    if (sy >= h) sy = h - 1;
                    memcpy(blk[y * 4 + x], rgba + (size_t)sy * pitch + (size_t)sx * 4, 4);
                }
            if (alpha) {
                eac_alpha_block((const uint8_t (*)[4])blk, out);
                out += 8;
            }
            etc_rgb_block((const uint8_t (*)[4])blk, out);
            out += 8;
        }
}
