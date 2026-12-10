/*
 * The Android app's entry (SDL2's SDLActivity calls SDL_main): opens the full-screen window, hands it to
 * the Vulkan presenter (gpu/vk/vk_output.c), and runs the game (linux-server/server_main.c built with
 * H2_APP: the normal game, not the server) on its own thread. This thread stays SDL's: it pumps events,
 * which also delivers controllers and audio, and follows the window when the app goes to the background
 * and comes back (Android destroys and recreates it).
 *
 * The install folder is the app's external files folder (adb push the game files there):
 *   /sdcard/Android/data/<package>/files/   game_files/ (default.xbe, maps/...), data/ (saves, logs)
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <SDL.h>
#include <SDL_syswm.h>

int h2_game_main(int argc, char **argv);
void vkr_output_set_window(void *native_window);
void vkr_want_window(void);

static SDL_Window *s_window;

static void give_window(void)
{
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (s_window && SDL_GetWindowWMInfo(s_window, &info) && info.subsystem == SDL_SYSWM_ANDROID)
        vkr_output_set_window(info.info.android.window);
}

static void *game_thread(void *arg)
{
    static char *argv[] = { "halo2", "-cli", NULL };
    int rc;
    (void)arg;
    rc = h2_game_main(2, argv);
    fprintf(stderr, "[APP] the game ended (%d)\n", rc);
    exit(rc);
    return NULL;
}

int SDL_main(int argc, char **argv)
{
    const char *ext, *internal;
    char tmp[1024];
    pthread_t t;
    pthread_attr_t attr;
    SDL_Event e;
    (void)argc; (void)argv;

    ext = SDL_AndroidGetExternalStoragePath();
    internal = SDL_AndroidGetInternalStoragePath();
    if (!ext) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Halo 2", "No storage folder for the game files.", NULL);
        return 1;
    }
    setenv("H2_DIR", ext, 1);                   /* GetModuleFileNameA follows it (win_shim.c) */
    snprintf(tmp, sizeof tmp, "%s/tmp", internal ? internal : ext);
    mkdir(tmp, 0700);
    setenv("TMPDIR", tmp, 1);                   /* cache maps; Android's /tmp is a small RAM disk */
    {   /* the log goes to the install's data/logs (h2_diag.c); early lines to a file beside it */
        char early[1024];
        snprintf(early, sizeof early, "%s/app_start.log", ext);
        freopen(early, "w", stderr);
        setvbuf(stderr, NULL, _IONBF, 0);
    }
    fprintf(stderr, "[APP] install folder %s\n", ext);

    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_AUDIO | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "[APP] SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    s_window = SDL_CreateWindow("Halo 2", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 0, 0,
                                SDL_WINDOW_FULLSCREEN | SDL_WINDOW_SHOWN);
    if (!s_window) {
        fprintf(stderr, "[APP] SDL_CreateWindow: %s\n", SDL_GetError());
        return 1;
    }
    vkr_want_window();
    give_window();

    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64u << 20);    /* the game's thread: as a desktop main thread, and more */
    if (pthread_create(&t, &attr, game_thread, NULL) != 0) {
        fprintf(stderr, "[APP] cannot start the game thread\n");
        return 1;
    }
    for (;;) {
        if (!SDL_WaitEvent(&e)) continue;
        switch (e.type) {
        case SDL_QUIT:
            fprintf(stderr, "[APP] quit\n");
            exit(0);
        case SDL_APP_WILLENTERBACKGROUND:
        case SDL_APP_TERMINATING:
            vkr_output_set_window(NULL);
            break;
        case SDL_APP_DIDENTERFOREGROUND:
            give_window();
            break;
        case SDL_WINDOWEVENT:
            if (e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED || e.window.event == SDL_WINDOWEVENT_RESTORED ||
                e.window.event == SDL_WINDOWEVENT_SHOWN)
                give_window();
            break;
        default:
            break;
        }
    }
}
