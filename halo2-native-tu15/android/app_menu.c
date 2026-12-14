/* app_menu.c - the Android app's settings menu (the PC's F1 menu, overlay.c, as an Android dialog: MainActivity.java
 * draws it). Opened by the system Back button (SDL's AC_BACK key) or a controller's Back held with Start pressed
 * (app_android.c's event loop calls app_menu_request). While it is open the game reads a neutral pad
 * (xbox_input_hold, the toolkit's xinput_device.c), and a single-player campaign is paused with its sound muted,
 * as the PC menu does. Settings: <install>/settings.txt, one name=value a line, applied at start (app_menu_boot) and
 * as they change; the resolution change is made on the game's render thread at its next frame (app_menu_frame). */
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <SDL.h>

#ifndef JNIEXPORT
#define JNIEXPORT __attribute__((visibility("default")))
#endif

extern volatile int xbox_input_hold;            /* toolkit xinput_device.c */
extern volatile int g_audio_muted;              /* toolkit apu_core.c */
extern ptrdiff_t g_xbox_mem_offset;             /* guest memory */
void xbox_time_pause_begin(void);
void xbox_time_pause_end(void);
extern int g_h2_fov, g_h2_center_crosshair;     /* h2_interp.c */
void halo2_gpu_set_motion_blur(int on);         /* gpu/vk port part5.c */
float gpu_scale_value(void);                    /* gpu/render_scale.c */
int gpu_scale_set_value(float scale);
void halo2_gpu_set_hires(int on);              /* gpu/vk port part2.c: render thread */
void texpack_set_active(int on);                /* gpu/vk/vk_tex_pack.c */

int g_app_cutscene_fill = 1;                    /* app_android.c halo2_cutscene_view */

typedef struct { const char *name; int value, lo, hi, step; } Setting;
/* resolution: x100 (100 = the Xbox's 640x480 made wider, 200 = twice that each way) */
enum { S_RES, S_HIRES, S_FOV, S_CROSS, S_BLUR, S_CUT, S_COUNT };
static Setting s_set[S_COUNT] = {
    { "resolution", 100, 100, 300, 50 },
    { "hires_textures", 1, 0, 1, 1 },
    { "fov", 70, 60, 120, 5 },
    { "center_crosshair", 1, 0, 1, 1 },
    { "motion_blur", 0, 0, 1, 1 },
    { "cutscene_fill", 1, 0, 1, 1 },
};
static volatile int s_res_pending;              /* x100, 0 = none: made by app_menu_frame */
static volatile int s_hires_pending;            /* 1 off, 2 on: made by app_menu_frame */
static volatile int s_open, s_paused;

static int settings_path(char *out, size_t n)
{
    const char *d = getenv("H2_DIR");
    int w;
    if (!d || !*d) return 0;
    w = snprintf(out, n, "%s/settings.txt", d);
    return w > 0 && (size_t)w < n;
}

static void settings_save(void)
{
    char p[1024], tmp[1100];
    FILE *f;
    int i;
    if (!settings_path(p, sizeof p)) return;
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    if (!(f = fopen(tmp, "w"))) return;
    for (i = 0; i < S_COUNT; i++)
        fprintf(f, "%s=%d\n", s_set[i].name, s_set[i].value);
    if (fclose(f) == 0) rename(tmp, p);
    else remove(tmp);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static void apply(int id, int boot)
{
    int v = s_set[id].value;
    switch (id) {
    case S_RES:
        if (!boot) s_res_pending = v;
        break;
    case S_HIRES:
        if (boot) texpack_set_active(v);        /* before the first texture */
        else s_hires_pending = v ? 2 : 1;
        break;
    case S_FOV: g_h2_fov = v; break;
    case S_CROSS: g_h2_center_crosshair = v; break;
    case S_BLUR: halo2_gpu_set_motion_blur(v); break;
    case S_CUT: g_app_cutscene_fill = v; break;
    }
}

/* At start, before the game thread: the saved settings. env.txt's test settings win (they are set already):
 * RECOMP_GPU_SCALE, RECOMP_HALO2_CENTER_CROSSHAIR, RECOMP_HALO2_CUTSCENE_FILL. */
void app_menu_boot(void)
{
    char p[1024], line[256];
    FILE *f;
    int i;
    if (settings_path(p, sizeof p) && (f = fopen(p, "r")) != NULL) {
        while (fgets(line, sizeof line, f)) {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = 0;
            for (i = 0; i < S_COUNT; i++)
                if (!strcmp(line, s_set[i].name))
                    s_set[i].value = clampi(atoi(eq + 1), s_set[i].lo, s_set[i].hi);
        }
        fclose(f);
    }
    if (getenv("RECOMP_GPU_SCALE") && atof(getenv("RECOMP_GPU_SCALE")) >= 1.0)
        s_set[S_RES].value = clampi((int)(atof(getenv("RECOMP_GPU_SCALE")) * 100.0 + 0.5), 100, 300);
    else {
        char v[16];
        snprintf(v, sizeof v, "%.2f", s_set[S_RES].value / 100.0);
        setenv("RECOMP_GPU_SCALE", v, 1);
    }
    if (getenv("RECOMP_HALO2_CENTER_CROSSHAIR"))
        s_set[S_CROSS].value = getenv("RECOMP_HALO2_CENTER_CROSSHAIR")[0] != '0';
    if (getenv("RECOMP_HALO2_CUTSCENE_FILL"))
        s_set[S_CUT].value = getenv("RECOMP_HALO2_CUTSCENE_FILL")[0] != '0';
    for (i = 0; i < S_COUNT; i++)
        apply(i, 1);
    fprintf(stderr, "[MENU] settings: resolution %.2fx, hi-res textures %d, field of view %d, centred crosshair %d, "
            "motion blur %d, full-screen cutscenes %d\n", s_set[S_RES].value / 100.0, s_set[S_HIRES].value,
            s_set[S_FOV].value, s_set[S_CROSS].value,
            s_set[S_BLUR].value, s_set[S_CUT].value);
}

/* Between frames on the render thread (part6.c d3d_flip, where the PC applies its settings): hi-res textures on or
 * off. It drops cached textures, so never mid-frame: a draw still holding one crashed (a level, the switch turned
 * off, on and off). */
void app_menu_flip(void)
{
    int hr = s_hires_pending;
    if (hr) {
        s_hires_pending = 0;
        halo2_gpu_set_hires(hr == 2);
        fprintf(stderr, "[MENU] hi-res textures %s\n", hr == 2 ? "on" : "off");
    }
}

/* Every frame on the game's render thread (app_android.c halo2_cutscene_view): a resolution chosen in the menu. The
 * automatic resolution (vk_core.c) takes a new value as the player's and steps down from it if the GPU falls behind. */
void app_menu_frame(void)
{
    int r = s_res_pending;
    if (r) {
        s_res_pending = 0;
        if (gpu_scale_set_value(r / 100.0f))
            fprintf(stderr, "[MENU] resolution %.2fx\n", r / 100.0);
    }
}

/* As the PC menu (overlay.c game_may_pause): only a campaign with one local player and no network pauses. */
static int game_may_pause(void)
{
    const volatile uint8_t *m = (const volatile uint8_t *)g_xbox_mem_offset;
    uint32_t opt;
    int i, local = 0;
    if (!m) return 0;
    opt = *(const volatile uint32_t *)(m + 0x4F3218u);
    if (opt < 0x10000u || opt >= 0x8000000u) return 0;
    for (i = 0; i < 4; i++)
        local += (*(const volatile uint32_t *)(m + 0x55D770u + 0xC74u * i) >> 4) & 1;
    if (local > 1) return 0;
    return *(const volatile int32_t *)(m + opt + 0x08) == 1 &&
           !(*(const volatile int8_t *)(m + opt + 0x0C) >= 2 && *(const volatile int8_t *)(m + opt + 0x0C) <= 5);
}

int halo2_overlay_active(void) { return s_open; }

/* Back pressed, or Back + Start on a controller: MainActivity.openMenu() (it shows the dialog on the UI thread). */
void app_menu_request(void)
{
    JNIEnv *env = (JNIEnv *)SDL_AndroidGetJNIEnv();
    jobject act = (jobject)SDL_AndroidGetActivity();
    jclass cls;
    jmethodID m;
    if (s_open || !env || !act) return;
    cls = (*env)->GetObjectClass(env, act);
    m = cls ? (*env)->GetStaticMethodID(env, cls, "openMenu", "()V") : NULL;
    if (m) (*env)->CallStaticVoidMethod(env, cls, m);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (cls) (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, act);
}

JNIEXPORT void JNICALL Java_org_halo2recomp_game_MainActivity_nativeMenuShown(JNIEnv *env, jclass c, jboolean on)
{
    (void)env; (void)c;
    if (on) {
        s_open = 1;
        xbox_input_hold = 1;
        if (game_may_pause()) {
            s_paused = 1;
            xbox_time_pause_begin();
            g_audio_muted = 1;
        }
        fprintf(stderr, "[MENU] open%s\n", s_paused ? " (campaign paused)" : " (the game keeps running)");
    } else {
        if (s_paused) {
            s_paused = 0;
            g_audio_muted = 0;
            xbox_time_pause_end();
        }
        xbox_input_hold = 2;            /* neutral until the pad is let go */
        s_open = 0;
        fprintf(stderr, "[MENU] closed\n");
    }
}

/* "name=value,lo,hi,step;..." in menu order */
JNIEXPORT jstring JNICALL Java_org_halo2recomp_game_MainActivity_nativeSettingsGet(JNIEnv *env, jclass c)
{
    char out[512];
    size_t n = 0;
    int i;
    (void)c;
    out[0] = 0;
    for (i = 0; i < S_COUNT && n < sizeof out; i++)
        n += (size_t)snprintf(out + n, sizeof out - n, "%s=%d,%d,%d,%d;", s_set[i].name, s_set[i].value,
                              s_set[i].lo, s_set[i].hi, s_set[i].step);
    return (*env)->NewStringUTF(env, out);
}

JNIEXPORT void JNICALL Java_org_halo2recomp_game_MainActivity_nativeSettingSet(JNIEnv *env, jclass c, jstring name,
                                                                               jint value)
{
    const char *k = (*env)->GetStringUTFChars(env, name, NULL);
    int i;
    (void)c;
    if (!k) return;
    for (i = 0; i < S_COUNT; i++)
        if (!strcmp(k, s_set[i].name)) {
            s_set[i].value = clampi((int)value, s_set[i].lo, s_set[i].hi);
            apply(i, 0);
            settings_save();
            fprintf(stderr, "[MENU] %s = %d\n", k, s_set[i].value);
        }
    (*env)->ReleaseStringUTFChars(env, name, k);
}

JNIEXPORT void JNICALL Java_org_halo2recomp_game_MainActivity_nativeQuitGame(JNIEnv *env, jclass c)
{
    SDL_Event e;
    (void)env; (void)c;
    memset(&e, 0, sizeof e);
    e.type = SDL_QUIT;
    SDL_PushEvent(&e);
}
