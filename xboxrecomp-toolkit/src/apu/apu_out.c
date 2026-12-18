/*
 * APU output stage (see apu_out.h).
 *
 * The XDK DirectSound mixbin layout, as Halo 2 fills it (measured with
 * RECOMP_APU_BINSTATS on the Armory, 2026-12-17):
 *
 *   0 / 1   front left / right (2D voices: menus, music)
 *   2       center (dialogue)
 *   3       LFE
 *   4 / 5   back left / right
 *   6 / 7   front left / right of the 3D voices (the "crosstalk" bins)
 *   8 / 9   back left / right of the 3D voices
 *   10      the I3DL2 (room reverb) send, mono
 *   11..31  effect sends; no Halo 2 voice uses them
 *
 * The old passthrough summed even bins to the left and odd bins to the
 * right, so the center (dialogue), the LFE and the reverb send all played
 * in the left ear only, and the reverb send played dry.
 *
 * Here the bins become a 5.1 bed (FL FR C LFE BL BR); the reverb send goes
 * through a room reverb whose output joins the four corner channels; then
 * the bed is played as stereo (an ITU downmix), as headphones (each speaker
 * placed around the head with a spherical-head model), or as six channels.
 */
#include "apu_out.h"

#include <math.h>
#include <string.h>

#define FS      48000.0f
#define N       32

volatile int   g_apu_out_mode = APU_OUT_STEREO;
volatile float g_apu_out_master = 1.0f;
volatile int   g_apu_out_reverb = 1;

enum { FL, FR, C, LFE, BL, BR, NCH };

/* ---- room reverb: an 8-line feedback delay network --------------------- */

#define RV_LINES 8
#define RV_MAXLEN 3000
#define RV_PRE 2048
static const int rv_len[RV_LINES] = { 1153, 1327, 1559, 1801, 2053, 2311, 2633, 2971 };
static float rv_buf[RV_LINES][RV_MAXLEN];
static int   rv_pos[RV_LINES];
static float rv_lp[RV_LINES];
static float rv_g[RV_LINES];
static float rv_pre[RV_PRE];
static int   rv_pre_pos;
static int   rv_ready;

#define RV_RT60     1.4f      /* seconds, a mid-sized room */
#define RV_DAMP     0.35f     /* high frequencies die faster than lows */
#define RV_PREDELAY 576       /* 12 ms before the tail */
#define RV_OUT      0.40f     /* tail ~6 dB under the send, each channel */

/* early reflections: delay (samples) and gain into FL, FR, BL, BR */
static const struct { int d; float g[4]; } rv_er[] = {
    { 336,  { 0.50f, 0.20f, 0.10f, 0.05f } },   /* 7 ms */
    { 528,  { 0.20f, 0.45f, 0.05f, 0.10f } },   /* 11 ms */
    { 816,  { 0.10f, 0.05f, 0.35f, 0.15f } },   /* 17 ms */
    { 1104, { 0.05f, 0.10f, 0.15f, 0.35f } },   /* 23 ms */
    { 1392, { 0.25f, 0.25f, 0.10f, 0.10f } },   /* 29 ms */
};

static void rv_init(void)
{
    int i;
    for (i = 0; i < RV_LINES; i++)
        rv_g[i] = powf(10.0f, -3.0f * rv_len[i] / (RV_RT60 * FS));
    rv_ready = 1;
}

/* in: the mono send; out: FL FR BL BR */
static void rv_sample(float in, float out[4])
{
    float o[RV_LINES], v[RV_LINES], a, b;
    int i, k, h;

    rv_pre[rv_pre_pos] = in;
    {
        int p = rv_pre_pos - RV_PREDELAY;
        if (p < 0) p += RV_PRE;
        in = rv_pre[p];
    }
    out[0] = out[1] = out[2] = out[3] = 0.0f;
    for (k = 0; k < (int)(sizeof rv_er / sizeof rv_er[0]); k++) {
        int p = rv_pre_pos - rv_er[k].d;
        float s;
        if (p < 0) p += RV_PRE;
        s = rv_pre[p];
        out[0] += s * rv_er[k].g[0]; out[1] += s * rv_er[k].g[1];
        out[2] += s * rv_er[k].g[2]; out[3] += s * rv_er[k].g[3];
    }
    rv_pre_pos = (rv_pre_pos + 1) % RV_PRE;

    for (i = 0; i < RV_LINES; i++) {
        o[i] = rv_buf[i][rv_pos[i]];
        rv_lp[i] = o[i] * (1.0f - RV_DAMP) + rv_lp[i] * RV_DAMP;
        v[i] = rv_lp[i];
    }
    /* Hadamard mix, in place (butterflies), then 1/sqrt(8) */
    for (h = 1; h < RV_LINES; h <<= 1)
        for (i = 0; i < RV_LINES; i += h << 1)
            for (k = i; k < i + h; k++) {
                a = v[k]; b = v[k + h];
                v[k] = a + b; v[k + h] = a - b;
            }
    for (i = 0; i < RV_LINES; i++) {
        rv_buf[i][rv_pos[i]] = in * 0.35355339f + rv_g[i] * v[i] * 0.35355339f;
        if (++rv_pos[i] >= rv_len[i]) rv_pos[i] = 0;
    }
    /* four outputs from four other Hadamard rows: uncorrelated tails */
    out[0] += RV_OUT * ( o[0] - o[1] + o[2] - o[3] + o[4] - o[5] + o[6] - o[7]);
    out[1] += RV_OUT * ( o[0] + o[1] - o[2] - o[3] + o[4] + o[5] - o[6] - o[7]);
    out[2] += RV_OUT * ( o[0] - o[1] - o[2] + o[3] + o[4] - o[5] - o[6] + o[7]);
    out[3] += RV_OUT * ( o[0] + o[1] + o[2] + o[3] - o[4] - o[5] - o[6] - o[7]);
}

/* ---- headphones: five speakers around a spherical head ----------------- */

/* Each speaker reaches each ear through a delay (the interaural time
 * difference, Woodworth) and a one-pole/one-zero head-shadow filter (Brown
 * and Duda's spherical head): bright on the near side, dull on the far side.
 * The back speakers lose a little treble as the outer ear shades them. */
#define HP_SPK 5
#define HP_DMAX 64
static const float hp_az[HP_SPK] = { -30.0f, 30.0f, 0.0f, -110.0f, 110.0f };   /* FL FR C BL BR */
static const int   hp_ch[HP_SPK] = { FL, FR, C, BL, BR };
typedef struct { int delay; float b0, b1, a1, x1, y1; float back, lp; } HpPath;
static HpPath hp[HP_SPK][2];
static float hp_hist[HP_SPK][HP_DMAX];
static int   hp_pos;
static int   hp_ready;

static void hp_init(void)
{
    const float pi = 3.14159265f, a = 0.0875f, c = 343.0f;
    const float w0 = c / a;                 /* rad/s */
    const float T = 1.0f / FS;
    int s, e;
    for (s = 0; s < HP_SPK; s++)
        for (e = 0; e < 2; e++) {
            HpPath *p = &hp[s][e];
            float ear = e ? 90.0f : -90.0f;
            float th = fabsf(hp_az[s] - ear);   /* angle from the ear's axis, degrees */
            float alpha, k, itd;
            if (th > 180.0f) th = 360.0f - th;
            alpha = (1.0f + 0.1f / 2.0f) + (1.0f - 0.1f / 2.0f) * cosf(th / 150.0f * pi);
            /* H(s) = (alpha s + 2 w0) / (s + 2 w0), bilinear with k = 2/T */
            k = 2.0f / T;
            {
                float n0 = alpha * k + 2.0f * w0, n1 = -alpha * k + 2.0f * w0;
                float d0 = k + 2.0f * w0,          d1 = -k + 2.0f * w0;
                p->b0 = n0 / d0; p->b1 = n1 / d0; p->a1 = d1 / d0;
            }
            /* the far ear hears it later: (a/c)(theta + sin theta) for the
             * angle past the side, theta in radians */
            {
                float az = hp_az[s] * pi / 180.0f;
                float side = e ? -sinf(az) : sinf(az);     /* > 0: this is the far ear */
                float th2 = asinf(fabsf(sinf(az)));
                itd = side > 0.0f ? (a / c) * (th2 + sinf(th2)) : 0.0f;
            }
            p->delay = (int)(itd * FS + 0.5f);
            if (p->delay >= HP_DMAX) p->delay = HP_DMAX - 1;
            p->back = fabsf(hp_az[s]) > 90.0f ? 0.55f : 0.0f;   /* pinna shade: lowpass mix */
            p->x1 = p->y1 = p->lp = 0.0f;
        }
    hp_ready = 1;
}

static float hp_path(HpPath *p, float x)
{
    float y = p->b0 * x + p->b1 * p->x1 - p->a1 * p->y1;
    p->x1 = x; p->y1 = y;
    if (p->back > 0.0f) {
        p->lp += 0.45f * (y - p->lp);          /* ~4 kHz one-pole */
        y = y * (1.0f - p->back) + p->lp * p->back;
    }
    return y;
}

/* ---- the frame --------------------------------------------------------- */

static int16_t to16(float v)
{
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    return (int16_t)(v * 32767.0f);
}

void apu_out_frame(const float mixbins[][32], int nbins, int16_t st[][2], int16_t six[][6])
{
    const int mode = g_apu_out_mode, reverb = g_apu_out_reverb;
    const float master = g_apu_out_master;
    const float k707 = 0.70710678f;
    int i, b;

    if (!rv_ready) rv_init();
    if (!hp_ready) hp_init();

    for (i = 0; i < N; i++) {
        float ch[NCH], send = 0.0f, rv[4];
        ch[FL]  = mixbins[0][i] + (nbins > 6 ? mixbins[6][i] : 0.0f);
        ch[FR]  = mixbins[1][i] + (nbins > 7 ? mixbins[7][i] : 0.0f);
        ch[C]   = nbins > 2 ? mixbins[2][i] : 0.0f;
        ch[LFE] = nbins > 3 ? mixbins[3][i] : 0.0f;
        ch[BL]  = (nbins > 4 ? mixbins[4][i] : 0.0f) + (nbins > 8 ? mixbins[8][i] : 0.0f);
        ch[BR]  = (nbins > 5 ? mixbins[5][i] : 0.0f) + (nbins > 9 ? mixbins[9][i] : 0.0f);
        if (nbins > 10) send = mixbins[10][i];
        for (b = 11; b < nbins; b++) {          /* effect sends: as before, even left, odd right */
            if (b & 1) ch[FR] += mixbins[b][i];
            else       ch[FL] += mixbins[b][i];
        }
        if (reverb) {
            rv_sample(send, rv);
            ch[FL] += rv[0]; ch[FR] += rv[1]; ch[BL] += rv[2]; ch[BR] += rv[3];
        } else {                                /* dry, centred: no longer left only */
            ch[FL] += send * k707; ch[FR] += send * k707;
        }
        for (b = 0; b < NCH; b++) ch[b] *= master;

        if (six) {
            for (b = 0; b < NCH; b++) six[i][b] = to16(ch[b]);
        }
        if (st) {
            float l, r;
            if (mode == APU_OUT_HEADPHONES) {
                int s, j;
                l = r = 0.0f;
                for (s = 0; s < HP_SPK; s++) hp_hist[s][hp_pos] = ch[hp_ch[s]];
                for (s = 0; s < HP_SPK; s++)
                    for (j = 0; j < 2; j++) {
                        int p = hp_pos - hp[s][j].delay;
                        float y;
                        if (p < 0) p += HP_DMAX;
                        y = hp_path(&hp[s][j], hp_hist[s][p]);
                        if (j) r += y; else l += y;
                    }
                hp_pos = (hp_pos + 1) % HP_DMAX;
                l = l * 0.75f + ch[LFE] * 0.5f;
                r = r * 0.75f + ch[LFE] * 0.5f;
            } else {                            /* ITU stereo downmix */
                l = ch[FL] + k707 * ch[C] + k707 * ch[BL] + 0.5f * ch[LFE];
                r = ch[FR] + k707 * ch[C] + k707 * ch[BR] + 0.5f * ch[LFE];
            }
            st[i][0] = to16(l);
            st[i][1] = to16(r);
        }
    }
}
