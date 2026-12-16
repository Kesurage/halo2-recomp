/* vk_overlay.h - pictures an app puts over the game's frame (vk_output.c overlay_draw); the Linux settings menu and
 * FPS counter (linux-game/linux_menu.c) draw them. No Vulkan types: the app's side needs none. */
#ifndef VK_OVERLAY_H
#define VK_OVERLAY_H
#include <stdint.h>
#define VKR_OVERLAY_MAX 4     /* the menu or shader build, the FPS counter, the touch gear, the settings hint */
#define VKR_OVERLAY_RECTS 40
/* RGBA8, copied 1:1 into the window image at (x, y) after the frame, in up to VKR_OVERLAY_RECTS rectangles of the
 * picture (none: all of it; a menu's cut corners are left out this way, as a copy cannot blend). dirty: px changed
 * since the last call. */
typedef struct {
    const uint8_t *px;
    uint32_t w, h, pitch;
    int32_t x, y;
    int dirty, nrect;
    int32_t rect[VKR_OVERLAY_RECTS][4];     /* x0, y0, x1, y1 in the picture */
} VkrOverlay;
/* Asked on the presenting thread at every present to a window (sw x sh: the window image); returns how many of
 * o[0..max-1] it filled. Weak in vk_output.c (none). */
int vkr_desktop_overlay(uint32_t sw, uint32_t sh, VkrOverlay *o, int max);
#endif
