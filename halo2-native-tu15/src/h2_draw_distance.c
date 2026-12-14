/*
 * h2_draw_distance.c -- the draw distance setting (GitHub issue #29).
 *
 * Hand-written. Every model tag (hlmt) says how far its objects are drawn: +0x28 the distance where the object is
 * gone, +0x2C where it starts to fade (world units; Master Chief and Elites 40/30-35, crates 20-110, a Warthog
 * 165/155), and +0x34..+0x44 the distances past which it drops to its lower levels of detail (L1 super low .. L5
 * super high; a panel truck 50/30/15/10, a semi trailer 165/155/145/15 under its 185 disappear distance). The
 * setting scales all seven in the loaded map's tags by the same factor, so objects stay drawn and detailed further
 * away (issue #29: the detailed truck on Metropolis only showed within 10 units). The game's own values are kept and put back
 * at 100% and in Xbox Live and XLink Kai games (as the FOV setting does), where seeing further would be an edge.
 *
 * Runs on the game thread once a frame (h2_interp_render_begin): a scan of the tag table at most twice a second,
 * and at once when the setting changes. A map load replaces the tag data, which the scan sees as values that are
 * not the ones it wrote: those are the new map's own.
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gen/recomp_types.h"

#define TAG_INSTANCES  0x4F0414u            /* -> the tag table: 16 bytes a tag (group, index, data, size) */
#define GROUP_HLMT     0x686C6D74u          /* 'hlmt' */
#define N_FIELDS       7
static const uint32_t s_off[N_FIELDS] = { 0x28, 0x2C, 0x34, 0x38, 0x3C, 0x40, 0x44 };

int g_h2_draw_distance = 100;               /* settings.c: percent, 100 the game's own */
int h2_mouse_live_rules(void);              /* h2_mouse.c: Xbox Live's rules apply now */

typedef struct {
    uint32_t data;                          /* the tag's data address; 0 free */
    float orig[N_FIELDS];                   /* the map's own values */
    float wrote[N_FIELDS];                  /* what this file put there */
} model;

static model *s_models;
static int s_cap, s_count;

static float getf(uint32_t a) { float v; uint32_t u = MEM32(a); memcpy(&v, &u, 4); return v; }
static void putf(uint32_t a, float v) { uint32_t u; memcpy(&u, &v, 4); MEM32(a) = u; }

static model *find_model(uint32_t data)
{
    int i;
    for (i = 0; i < s_count; i++)
        if (s_models[i].data == data)
            return &s_models[i];
    if (s_count == s_cap) {
        int cap = s_cap ? s_cap * 2 : 1024;
        model *m = (model *)realloc(s_models, (size_t)cap * sizeof *m);
        if (!m)
            return NULL;
        s_models = m;
        s_cap = cap;
    }
    memset(&s_models[s_count], 0, sizeof s_models[0]);
    s_models[s_count].data = data;
    return &s_models[s_count++];
}

static int sane(const float *v)
{
    int i;
    for (i = 0; i < N_FIELDS; i++)
        if (!(v[i] >= 0.0f && v[i] < 100000.0f))
            return 0;
    return 1;
}

static int apply(float f)
{
    uint32_t table = MEM32(TAG_INSTANCES), i;
    int n = 0, k;
    if (table < 0x10000u || table >= 0x84000000u)
        return 0;
    for (i = 0; i < 0x10000u; i++) {
        uint32_t e = table + i * 16u, d;
        float cur[N_FIELDS], want[N_FIELDS];
        model *m;
        int fresh = 0, diff = 0;
        if ((MEM32(e + 4) & 0xFFFFu) != i)
            break;                          /* past the last tag */
        if (MEM32(e) != GROUP_HLMT)
            continue;
        d = MEM32(e + 8);
        if (d < 0x10000u || d >= 0x84000000u)
            continue;
        for (k = 0; k < N_FIELDS; k++)
            cur[k] = getf(d + s_off[k]);
        if (!(m = find_model(d)))
            break;
        for (k = 0; k < N_FIELDS; k++)
            if (cur[k] != m->wrote[k])
                fresh = 1;
        if (fresh) {                        /* not what was written here: a new map's own values */
            if (!sane(cur))
                continue;
            memcpy(m->orig, cur, sizeof cur);
        }
        for (k = 0; k < N_FIELDS; k++)
            want[k] = m->orig[k] * f;
        for (k = 0; k < N_FIELDS; k++)
            if (want[k] != cur[k]) {
                putf(d + s_off[k], want[k]);
                diff = 1;
            }
        memcpy(m->wrote, want, sizeof want);
        n += diff;
    }
    return n;
}

void h2_draw_distance_frame(void)
{
    static DWORD next;
    static float last_f;
    int pct = h2_mouse_live_rules() ? 100 : g_h2_draw_distance;
    float f = (float)(pct < 50 ? 50 : pct > 1000 ? 1000 : pct) / 100.0f;
    DWORD now = GetTickCount();
    int n;
    if (f == last_f && (int)(now - next) < 0)
        return;
    next = now + 500;
    if (f == 1.0f && last_f == 1.0f)
        return;                             /* the game's own and nothing of ours to put back */
    n = apply(f);
    if (f != last_f || n)
        fprintf(stderr, "[DRAW] draw distance %d%%: %d model(s) changed\n", (int)(f * 100.0f + 0.5f), n);
    last_f = f;
}
