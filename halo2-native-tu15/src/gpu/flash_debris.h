/* The flashlight on loose debris (GitHub issue #40). Halo 2 never lit it: paper and rubbish stayed black in the
 * beam, on the console too.
 *
 * The game draws these small pieces (its decorators) with one vertex program that only knows a colour baked for
 * each piece, and gives them no draw in the flashlight's passes. It does send the flashlight with every draw of
 * those passes: c[31] position, c[33]/c[34] the beam's sides, c[35] its axis (pointing back) and fade-out, c[37]
 * colour. flash_note() remembers it relative to the view it was drawn for, since the debris comes first in a
 * frame; flash_debris() places it in the current view and hands it to the debris program (gpu_vsh_debris_light)
 * in c[188..191], which that program does not use. Included by both back ends. */
#ifndef FLASH_DEBRIS_H
#define FLASH_DEBRIS_H
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct { uint32_t gen, used; float half, eye[3], pos[3], dir[3], cone, slope, fade, col[3]; } FlashSeen;
static FlashSeen s_flash[4];            /* one a view (split screen) */
static FlashSeen *s_flash_cur;          /* the one whose passes are being drawn */

static float flash_dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

/* a draw of a light pass: keep the light if it is the one the player carries */
static void flash_note(const float (*k)[4], uint32_t gen)
{
    float o[3], len = sqrtf(flash_dot(k[35], k[35])), side = sqrtf(flash_dot(k[33], k[33]));
    int i, slot = 0;
    for (i = 0; i < 3; i++) o[i] = k[31][i] - k[7][i];
    if (k[31][3] != 1.0f || !(len > 0.02f && len < 5.0f) || !(side > 0.02f && side < 20.0f)
        || !(flash_dot(o, o) < 0.5f) || !(flash_dot(k[35], k[6]) > 0.9f * len)) {
        s_flash_cur = NULL;             /* another light: its draws are not the flashlight's (flash_add) */
        return;
    }
    for (i = 0; i < 4; i++) {
        float d[3] = { k[7][0] - s_flash[i].eye[0], k[7][1] - s_flash[i].eye[1], k[7][2] - s_flash[i].eye[2] };
        if (s_flash[i].used && gen - s_flash[i].gen < 4 && flash_dot(d, d) < 1.0f) { slot = i; break; }
        if (!s_flash[i].used || gen - s_flash[i].gen > gen - s_flash[slot].gen) slot = i;
    }
    {
        FlashSeen *f = &s_flash[slot];
        if (f->gen != gen || !f->used)
            f->half = 1.0f;
        f->used = 1;
        f->gen = gen;
        s_flash_cur = f;
        for (i = 0; i < 3; i++) {       /* in the view's own right, up and back */
            f->eye[i] = k[7][i];
            f->pos[i] = flash_dot(o, k[4 + i]);
            f->dir[i] = -flash_dot(k[35], k[4 + i]) / len;
            f->col[i] = k[37][i];
        }
        f->cone = 2.0f * side / len;    /* times the tangent off the axis: 1 at the beam's edge */
        f->slope = len;
        f->fade = k[35][3];
    }
}

/* A draw adding the light to a surface (after the passes flash_note sees). Up to half brightness the game sends
 * twice the colour and leaves out the doubling in the last combiner stage, so a fade is not even in c[37] alone. */
static void flash_add(const Nv2aCombiner *rc, uint32_t gen)
{
    unsigned n = rc->control & 15;
    if (!s_flash_cur || s_flash_cur->gen != gen || rc->final0 != 0x0C330000u || n < 1 || n > 8)
        return;
    s_flash_cur->half = ((rc->color_ocw[n - 1] >> 15) & 7) == 2 ? 1.0f : 0.5f;
}

/* The flashlight for a debris draw into out[0..3]; 0 when there is none */
static int flash_debris(const float (*k)[4], uint32_t gen, float out[4][4])
{
    int i, j;
    for (i = 0; i < 4; i++) {
        const FlashSeen *f = &s_flash[i];
        float d[3] = { k[7][0] - f->eye[0], k[7][1] - f->eye[1], k[7][2] - f->eye[2] };
        if (!f->used || gen - f->gen > 1 || flash_dot(d, d) > 1.0f)
            continue;
        for (j = 0; j < 3; j++) {
            out[0][j] = k[7][j] + f->pos[0] * k[4][j] + f->pos[1] * k[5][j] + f->pos[2] * k[6][j];
            out[1][j] = f->dir[0] * k[4][j] + f->dir[1] * k[5][j] + f->dir[2] * k[6][j];
            out[3][j] = f->col[j] * f->half;
        }
        out[0][3] = f->cone;
        out[1][3] = f->slope;
        out[2][0] = f->fade; out[2][1] = out[2][2] = out[2][3] = 0.0f;
        out[3][3] = 1.0f;
        return 1;
    }
    return 0;
}
#endif
