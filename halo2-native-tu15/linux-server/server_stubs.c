/* server_stubs.c - what the Linux dedicated server keeps of the player-facing files (settings.c, overlay.c,
 * h2_mouse.c, the D3D11 back end): the names the game's hooks and our own files call, with a server's answers --
 * no overlay, no mouse, the default view. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "h2_layout.h"

/* settings.c */
int g_h2_in_live;
float g_h2_wide_fov = 1.0f;
float g_h2_ws_aspect_mul = 4.0f / 3.0f;

/* the install folder: the program's folder (GetModuleFileNameA answers from H2_DIR when it is set, compat/win_shim.c) */
void halo2_install_root(char *buf, size_t n)
{
    char *sl;
    if (!buf || !n) return;
    buf[0] = 0;
    if (!GetModuleFileNameA(NULL, buf, (DWORD)n)) return;
    if ((sl = strrchr(buf, '\\')) != NULL) *sl = 0;
}
__attribute__((weak)) void halo2_cutscene_view(float amount) { (void)amount; }   /* the Android app has its own */

/* overlay.c */
__attribute__((weak)) int halo2_overlay_active(void) { return 0; }   /* the app: app_menu.c */
void halo2_overlay_notice(const char *text, int ms) { (void)ms; if (text) fprintf(stderr, "[NOTICE] %s\n", text); }

/* the D3D11 back end */
#ifndef H2_VULKAN
void halo2_gpu_set_blur_near(float units) { (void)units; }
#endif
/* the Vulkan renderer has no zoomed-blur switch yet (Windows #28 fix): weak so a later port wins */
__attribute__((weak)) void halo2_gpu_set_blur_zoomed(int zoomed) { (void)zoomed; }

/* h2_mouse.c */
void h2_mouse_live_menu(int live) { (void)live; }
#ifdef H2_APP
/* The app: h2_mouse.c's play mark without the mouse. The entry hook of sub_0018A300 (the look-stick turn) runs every
 * frame a player controls a unit; called from the control update (return address 0x189BF3) it counts one update.
 * The renderer (hud_in_play) moves the HUD to the screen's edges only while these keep coming, so menus, intros,
 * cutscenes and the pause menu stay centred. */
#include "gen/recomp_types.h"
static volatile LONG s_play_updates, s_play_tick;
void sub_0018A300_enter(void)
{
    if (MEM32(g_esp) != 0x00189BF3u)
        return;
    InterlockedExchange(&s_play_tick, (LONG)GetTickCount());
    InterlockedIncrement(&s_play_updates);
}
unsigned halo2_play_updates(void) { return (unsigned)s_play_updates; }
int halo2_in_play(void) { return GetTickCount() - (DWORD)s_play_tick < 300; }
#else
void sub_0018A300_enter(void) {}
#endif

/* h2_buttons.c (button prompts) and h2_draw_distance.c: the server draws no text and keeps the map's own model
 * distances, so the hooks in the generated code and h2_interp.c have nothing to do here (the games build the real files) */
#if !defined(H2_APP) || defined(H2_ANDROID)   /* the Android builds don't build h2_buttons.c either */
void h2_btn_char(uint32_t ch, uint32_t font) { (void)ch; (void)font; }
void h2_btn_glyph(uint32_t buf, uint32_t hdr) { (void)buf; (void)hdr; }
void h2_draw_distance_frame(void) {}
#endif
