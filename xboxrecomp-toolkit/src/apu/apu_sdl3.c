/**
 * SDL3 Audio Output Backend (POSIX hosts built with XBOXRECOMP_SDL3)
 *
 * The same xa2_* contract as apu_sdl2.c, on SDL3's audio streams: the APU
 * frame thread hands over one EP period at a time (SDL_PutAudioStreamData),
 * SDL's device thread pulls from the stream, and the pacer reads how much is
 * still queued (SDL_GetAudioStreamQueued). The device buffer size is asked
 * for with SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, the knob SDL3 has instead of
 * SDL2's SDL_AudioSpec.samples.
 *
 * Headless runs (RECOMP_HEADLESS=1) use SDL's "dummy" driver unless
 * SDL_AUDIODRIVER is already set, as apu_sdl2.c does.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apu_xaudio2.h"

#if !defined(_WIN32) && defined(XBOXRECOMP_SDL3)

#include <SDL3/SDL.h>
#include <time.h>

#define SDLA_SAMPLE_RATE   48000
#define SDLA_CHANNELS      2
#define SDLA_BUF_SAMPLES_DEFAULT 512
#define SDLA_NUM_BUFS_DEFAULT    4
#define SDLA_BUF_SAMPLES_MIN     128
#define SDLA_BUF_SAMPLES_MAX     4096
#define SDLA_NUM_BUFS_MIN        2
#define SDLA_NUM_BUFS_MAX        8
#define SDLA_FRAME_BYTES   (SDLA_CHANNELS * (int)sizeof(int16_t))

static SDL_AudioStream *g_stream;
static int       g_buf_samples = SDLA_BUF_SAMPLES_DEFAULT;
static int       g_num_bufs    = SDLA_NUM_BUFS_DEFAULT;
static int       g_initialized;
static int       g_audio_opened;    /* this backend brought SDL audio up */
static int       g_frames_written;  /* periods handed to the stream */
static unsigned  g_underruns;
static uint64_t  g_samples_queued;  /* samples handed to the stream, ever */
static int       g_dry;
static int64_t   g_underrun_logged_ms;

static int env_int(const char *name, int def, int lo, int hi)
{
    const char *e = getenv(name);
    int v;
    if (!e || !*e) return def;
    v = atoi(e);
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return v;
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int xa2_init(void)
{
    SDL_AudioSpec spec;
    const char *e, *driver;
    char frames[16];
    int dev_frames = 0;
    SDL_AudioSpec dev_spec;

    if (g_initialized) return 1;

    g_buf_samples = env_int("RECOMP_AUDIO_BUF_SAMPLES", SDLA_BUF_SAMPLES_DEFAULT,
                            SDLA_BUF_SAMPLES_MIN, SDLA_BUF_SAMPLES_MAX);
    g_num_bufs = env_int("RECOMP_AUDIO_BUF_COUNT", SDLA_NUM_BUFS_DEFAULT,
                         SDLA_NUM_BUFS_MIN, SDLA_NUM_BUFS_MAX);

    e = getenv("RECOMP_HEADLESS");
    if (e && *e && *e != '0')
        setenv("SDL_AUDIODRIVER", "dummy", 0);

    /* the device buffer, as SDL2's want.samples was: before the device opens */
    snprintf(frames, sizeof frames, "%d", g_buf_samples);
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, frames);

    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            fprintf(stderr, "[SDL3] audio init failed: %s\n", SDL_GetError());
            return 0;
        }
        g_audio_opened = 1;
    }

    memset(&spec, 0, sizeof spec);
    spec.freq     = SDLA_SAMPLE_RATE;
    spec.format   = SDL_AUDIO_S16;
    spec.channels = SDLA_CHANNELS;
    /* the stream converts to whatever the device takes */
    g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!g_stream) {
        fprintf(stderr, "[SDL3] SDL_OpenAudioDeviceStream failed: %s\n", SDL_GetError());
        if (g_audio_opened) { SDL_QuitSubSystem(SDL_INIT_AUDIO); g_audio_opened = 0; }
        return 0;
    }
    if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(g_stream), &dev_spec, &dev_frames) &&
        dev_frames > 0 && dev_frames != g_buf_samples) {
        fprintf(stderr, "[SDL3] device buffer is %d frames (asked %d)\n", dev_frames, g_buf_samples);
        g_buf_samples = dev_frames > SDLA_BUF_SAMPLES_MAX ? SDLA_BUF_SAMPLES_MAX : dev_frames;
    }

    g_frames_written = 0;
    g_samples_queued = 0;
    g_dry = 0;
    g_initialized = 1;
    SDL_ResumeAudioStreamDevice(g_stream);

    driver = SDL_GetCurrentAudioDriver();
    fprintf(stderr, "[SDL3] audio initialized: driver %s (%d Hz stereo 16-bit, %d x %d-sample buffers, %.1f ms queued max)%s\n",
            driver ? driver : "?", SDLA_SAMPLE_RATE, g_num_bufs, g_buf_samples,
            1000.0 * g_num_bufs * g_buf_samples / SDLA_SAMPLE_RATE,
            driver && !strcmp(driver, "dummy") ? " [silent: no device output]" : "");
    return 1;
}

void xa2_shutdown(void)
{
    if (g_stream) {
        SDL_PauseAudioStreamDevice(g_stream);
        SDL_ClearAudioStream(g_stream);
        SDL_DestroyAudioStream(g_stream);
        g_stream = NULL;
    }
    if (g_audio_opened) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        g_audio_opened = 0;
    }
    if (g_initialized)
        fprintf(stderr, "[SDL3] audio shut down (%d periods written, %u underruns)\n",
                g_frames_written, g_underruns);
    g_initialized = 0;
}

int xa2_channels(void) { return 2; }
void xa2_set_channels(int channels) { (void)channels; }   /* stereo only here */

int xa2_is_active(void)
{
    return g_initialized;
}

int xa2_submit_samples(const int16_t *samples, int num_samples)
{
    if (!g_initialized || !g_stream || num_samples <= 0) return 0;
    if (!SDL_PutAudioStreamData(g_stream, samples, num_samples * SDLA_FRAME_BYTES)) {
        fprintf(stderr, "[SDL3] SDL_PutAudioStreamData failed: %s\n", SDL_GetError());
        return 0;
    }
    g_frames_written++;
    g_samples_queued += (uint64_t)num_samples;
    return 1;
}

int xa2_get_buffer_size(void)
{
    return g_buf_samples;
}

int xa2_get_buffer_count(void)
{
    return g_num_bufs;
}

/* Samples queued and not yet pulled by the device; also the underrun detector (apu_sdl2.c's rules). */
int xa2_queued_samples(void)
{
    int bytes;

    if (!g_initialized || !g_stream) return 0;
    bytes = SDL_GetAudioStreamQueued(g_stream);
    if (bytes < 0) bytes = 0;
    if (bytes == 0 && g_frames_written > 0) {
        if (!g_dry) {
            int64_t now = now_ms();
            g_dry = 1;
            g_underruns++;
            if (now - g_underrun_logged_ms >= 1000) {
                g_underrun_logged_ms = now;
                fprintf(stderr, "[SDL3] underrun x%u\n", g_underruns);
            }
        }
    } else {
        g_dry = 0;
    }
    return bytes / SDLA_FRAME_BYTES;
}

void xa2_expect_drain(void)
{
    g_dry = 1;
}

unsigned xa2_underruns(void)
{
    return g_underruns;
}

uint64_t xa2_samples_played(void)
{
    uint64_t queued;
    int bytes;

    if (!g_initialized || !g_stream) return 0;
    bytes = SDL_GetAudioStreamQueued(g_stream);
    queued = bytes > 0 ? (uint64_t)bytes / SDLA_FRAME_BYTES : 0;
    return g_samples_queued > queued ? g_samples_queued - queued : 0;
}

#endif /* !_WIN32 && XBOXRECOMP_SDL3 */
