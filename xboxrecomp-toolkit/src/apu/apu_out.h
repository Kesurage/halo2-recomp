/*
 * APU output stage: the mixbins the voice processor filled, turned into what
 * the host plays. On an Xbox the GP DSP program does this (crosstalk bins,
 * I3DL2 reverb, the speaker mix) and the EP encodes it; both are stubs here,
 * so this stage stands in for them.
 */
#ifndef APU_OUT_H
#define APU_OUT_H

#include <stdint.h>

/* Speaker setup: what apu_out_frame makes. */
enum {
    APU_OUT_STEREO = 0,      /* two speakers: a downmix of the 5.1 bed */
    APU_OUT_HEADPHONES = 1,  /* headphones: the 5.1 bed placed around the head (binaural) */
    APU_OUT_SURROUND = 2,    /* 5.1 speakers: six channels to the device */
};

extern volatile int   g_apu_out_mode;     /* APU_OUT_*; set by the host */
extern volatile float g_apu_out_master;   /* linear gain on everything, 0..1 */
extern volatile int   g_apu_out_reverb;   /* 1: the I3DL2 send (bin 10) goes through a room reverb */

/* One 32-sample frame. Writes the stereo (or binaural) mix into st and the
 * six-channel mix (FL FR C LFE BL BR) into six; either may be NULL. */
void apu_out_frame(const float mixbins[][32], int nbins, int16_t st[][2], int16_t six[][6]);

#endif
