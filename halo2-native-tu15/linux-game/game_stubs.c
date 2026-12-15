/* game_stubs.c - names the toolkit and the game's files call that the Linux game answers differently:
 *  - the toolkit's framebuffer window (video/fb_present_sdl.c, an SDL2 window that shows the guest framebuffer):
 *    the Vulkan renderer presents every frame itself (src/gpu/vk/vk_output.c), so these do nothing;
 *  - h2_mouse.c's Xbox Live rule (Windows): no Xbox Live here, the draw distance setting always applies. */
#include <stdint.h>

void xbox_FramebufferWindowSet(uint32_t fb_va, uint32_t pitch) { (void)fb_va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowPresent(uint32_t fb_va, uint32_t pitch) { (void)fb_va; (void)pitch; }
void xbox_FramebufferWindowSetTitle(const uint16_t *name, int max_chars) { (void)name; (void)max_chars; }
void xbox_FramebufferWindowFrameStats(uint32_t draws) { (void)draws; }

__attribute__((weak)) int h2_mouse_live_rules(void) { return 0; }
