/* Game-side calls the renderer makes that the Linux/Android build does not otherwise link
 * (the PC build has them in its window and settings code). */
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include "../../settings.h"

static uint64_t s_frame_id;
uint64_t xbox_FramebufferWindowNextFrameId(void) { return ++s_frame_id; }
void halo2_settings_copy(Halo2Settings *s) { memset(s, 0, sizeof *s); }
int halo2_settings_apply(const Halo2Settings *s, int save) { (void)s; (void)save; return 0; }
void halo2_settings_pump(void) {}
/* at a flip (part6.c d3d_flip), between frames: the Android app's menu (app_menu.c; the server has none) */
__attribute__((weak)) void app_menu_flip(void) {}
__attribute__((weak)) unsigned halo2_play_updates(void) { return 0; }   /* the app: server_stubs.c */

/* Hi-res texture packs: vk_tex_pack.c. */
