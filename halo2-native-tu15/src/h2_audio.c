/*
 * Audio settings (issue #37 follow-up, 2026-12-17): volume by category, the
 * speaker setup and the room reverb.
 *
 * Volume by category: a sound's gain in dB comes from sub_0021F780 and
 * sub_0021F7F0 (its sound class's gain bounds plus its scale's); the hook
 * there (analysis/apply-gen-patches.py 56) records the class byte in
 * g_h2_snd_cls and adds g_h2_class_db[class]. Halo 2's 54 sound classes
 * (sound\sound_classes, sncl) fall into four sliders here: music, dialogue,
 * ambient and effects (everything else). Master is the output stage's gain
 * (xboxrecomp-toolkit apu_out.c), so it also covers the menus' sounds.
 *
 * Speaker setup: stereo, headphones (the 5.1 bed placed around the head) or
 * 5.1 speakers (six channels to the device). For headphones and 5.1 the game
 * is told the console is set to Dolby Digital (XC_AUDIO 0x10002), so it pans
 * its 3D sounds front and back and puts dialogue in the center; the game reads
 * that once, at its start. Stereo keeps the console's stereo setting.
 */
#include <math.h>
#include <stdint.h>

#include "settings.h"

uint8_t g_h2_snd_cls;            /* the class of the sound whose gain is being worked out */
float   g_h2_class_db[64];       /* dB added to a class's gain: its category's slider */

/* xboxrecomp-toolkit */
extern volatile int   g_apu_out_mode;
extern volatile float g_apu_out_master;
extern volatile int   g_apu_out_reverb;
extern volatile unsigned long g_xbox_audio_flags;
void xa2_set_channels(int channels);

enum { CAT_EFFECTS, CAT_MUSIC, CAT_DIALOGUE, CAT_AMBIENT };

static int class_category(int c)
{
    switch (c) {
    case 32: case 38:                               /* music, cinematic_music */
        return CAT_MUSIC;
    case 19: case 45: case 46: case 47: case 48:    /* unit_dialog, cortana_mission, cortana_cinematic,
                                                     * mission_dialog, cinematic_dialog */
        return CAT_DIALOGUE;
    case 29: case 33: case 34: case 37:             /* device_stationary, ambient_nature, ambient_machinery,
                                                     * object_looping */
        return CAT_AMBIENT;
    default:
        return CAT_EFFECTS;
    }
}

/* A slider's percent as a gain: squared, so the middle of the slider sounds
 * like the middle (50% is -12 dB); 0 is silent. */
static float pct_gain(int pct)
{
    float g;
    if (pct <= 0) return 0.0f;
    if (pct > 100) pct = 100;
    g = pct / 100.0f;
    return g * g;
}

static float pct_db(int pct)
{
    float g = pct_gain(pct);
    return g > 0.0f ? 20.0f * log10f(g) : -200.0f;
}

void h2_audio_apply(const Halo2Settings *s, int at_start)
{
    float db[4];
    int c, sp = s->speakers;
    if (sp < 0 || sp > 2) sp = 0;
    db[CAT_EFFECTS]  = pct_db(s->vol_effects);
    db[CAT_MUSIC]    = pct_db(s->vol_music);
    db[CAT_DIALOGUE] = pct_db(s->vol_dialogue);
    db[CAT_AMBIENT]  = pct_db(s->vol_ambient);
    for (c = 0; c < 64; c++)
        g_h2_class_db[c] = db[class_category(c)];
    g_apu_out_master = pct_gain(s->vol_master);
    g_apu_out_reverb = s->reverb ? 1 : 0;
    g_apu_out_mode = sp;
    xa2_set_channels(sp == 2 ? 6 : 2);
    if (at_start)                                   /* the game reads it once */
        g_xbox_audio_flags = sp ? 0x10002ul : 0ul;
}
