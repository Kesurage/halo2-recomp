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
__attribute__((weak)) unsigned halo2_play_updates(void) { return 0; }   /* the app: server_stubs.c */

/* Hi-res texture packs (tex_pack.c) are not in the Vulkan build yet: always off. */
int texpack_enabled(void) { return 0; }
void texpack_set_active(int on) { (void)on; }
int texpack_active(void) { return 0; }
int texpack_known(uint64_t hash, unsigned width, unsigned height) { (void)hash; (void)width; (void)height; return 0; }
