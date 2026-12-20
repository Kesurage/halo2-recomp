/*
 * Where finished frames go in the Vulkan build (vk_output.h).
 *
 *  - In the Android app: a swapchain on the app's window (vkr_output_set_window), the frame scaled to
 *    fit with black bars, FIFO (vsync).
 *  - Headless (no window): every Nth frame saved as a PNG, read back without stalling the GPU.
 *      H2_FRAME_DIR=<dir>     where frames go (none: frames are dropped)
 *      H2_FRAME_EVERY=<n>     every nth frame (default 30, about one a second)
 *
 * Everything here runs on the render thread except vkr_output_set_window (the app's thread).
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef __ANDROID__
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <android/native_window.h>
#include <dlfcn.h>
#endif
#include "vk_core.h"
#include "vk_output.h"
#include "vk_overlay.h"

#define OUT_LOG(...) fprintf(stderr, "[VK-OUT] " __VA_ARGS__)

#ifndef __ANDROID__
/* the Linux desktop game (linux-game/app_linux.c): SDL_Vulkan_CreateSurface and the window's size in pixels.
 * Weak, so the server (no window) links without them. */
__attribute__((weak)) int vkr_desktop_create_surface(void *instance, void *win, void *surface_out)
{
    (void)instance; (void)win; (void)surface_out;
    return 0;
}
__attribute__((weak)) void vkr_desktop_window_size(void *win, int *w, int *h) { (void)win; *w = *h = 0; }
#endif

static uint64_t s_frames;

/* ======================================================================== */
/* the window                                                               */
/* ======================================================================== */
#define MAX_SC 8
static pthread_mutex_t s_win_lock = PTHREAD_MUTEX_INITIALIZER;
static void *s_win_new;             /* set by the app */
static int s_win_changed;
static void *s_win;                 /* the one the surface is on */
static VkSurfaceKHR s_surface;
static VkSwapchainKHR s_sc;
static VkFormat s_sc_format;
static VkExtent2D s_sc_extent;
static VkImage s_sc_img[MAX_SC];
static uint32_t s_sc_n;
static VkSemaphore s_acquired[MAX_SC], s_rendered[MAX_SC];
static uint32_t s_sem_i;
static int s_sc_broken;

void vkr_output_set_window(void *native_window)
{
    pthread_mutex_lock(&s_win_lock);
    s_win_new = native_window;
    s_win_changed = 1;
    pthread_mutex_unlock(&s_win_lock);
}

static void destroy_swapchain(void)
{
    uint32_t i;
    if (!s_sc) return;
    vkr_wait_idle();
    for (i = 0; i < MAX_SC; i++) {
        if (s_acquired[i]) vkDestroySemaphore(vkr.dev, s_acquired[i], NULL);
        if (s_rendered[i]) vkDestroySemaphore(vkr.dev, s_rendered[i], NULL);
        s_acquired[i] = s_rendered[i] = VK_NULL_HANDLE;
    }
    vkDestroySwapchainKHR(vkr.dev, s_sc, NULL);
    s_sc = VK_NULL_HANDLE;
    s_sc_n = 0;
}

static void destroy_surface(void)
{
    destroy_swapchain();
    if (s_surface) vkDestroySurfaceKHR(vkr.inst, s_surface, NULL);
    s_surface = VK_NULL_HANDLE;
    s_win = NULL;
}

static int create_surface(void *win)
{
#ifdef __ANDROID__
    VkAndroidSurfaceCreateInfoKHR ci = { VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR };
    ci.window = (ANativeWindow *)win;
    if (vkCreateAndroidSurfaceKHR(vkr.inst, &ci, NULL, &s_surface) != VK_SUCCESS) {
        OUT_LOG("cannot create the window surface\n");
        s_surface = VK_NULL_HANDLE;
        return 0;
    }
    s_win = win;
    {   /* VKR_FRAME_RATE (default 120, 0 = leave it to the system): the refresh rate asked of the display. At 60 Hz a
         * frame just past the game's 33.3 ms waits to 50 ms; a faster panel shows it at the next 8.3 ms step. The
         * Moto G sat at 60 Hz of its 60-120 (2026-12-11). */
        const char *e = getenv("VKR_FRAME_RATE");
        float hz = e ? (float)atof(e) : 120.0f;
        if (hz > 0.0f) {
            /* looked up: it lives in libnativewindow, which the build does not link */
            typedef int32_t (*SetRate)(ANativeWindow *, float, int8_t);
            void *lib = dlopen("libnativewindow.so", RTLD_NOW);
            SetRate set = lib ? (SetRate)dlsym(lib, "ANativeWindow_setFrameRate") : NULL;
            if (!set && (lib = dlopen("libandroid.so", RTLD_NOW)) != NULL)
                set = (SetRate)dlsym(lib, "ANativeWindow_setFrameRate");
            int r = set ? set((ANativeWindow *)win, hz, 0 /* ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT */) : -1;
            OUT_LOG("asked the display for %.0f Hz (%d)\n", hz, r);
        }
    }
    return 1;
#else
    /* the Linux desktop game: SDL makes the X11 or Wayland surface (app_linux.c) */
    if (!vkr_desktop_create_surface((void *)vkr.inst, win, (void *)&s_surface) || !s_surface) {
        OUT_LOG("cannot create the window surface\n");
        s_surface = VK_NULL_HANDLE;
        return 0;
    }
    s_win = win;
    return 1;
#endif
}

static int create_swapchain(void)
{
    VkSurfaceCapabilitiesKHR caps;
    VkSurfaceFormatKHR fmts[32];
    uint32_t nf = 32, i, n;
    VkSwapchainCreateInfoKHR ci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    VkBool32 ok = VK_FALSE;
    VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };

    vkGetPhysicalDeviceSurfaceSupportKHR(vkr.phys, vkr.qfam, s_surface, &ok);
    if (!ok) { OUT_LOG("the graphics queue cannot present to this window\n"); return 0; }
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vkr.phys, s_surface, &caps);
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        OUT_LOG("the window's images cannot be copied into\n");
        return 0;
    }
    vkGetPhysicalDeviceSurfaceFormatsKHR(vkr.phys, s_surface, &nf, fmts);
    s_sc_format = nf ? fmts[0].format : VK_FORMAT_R8G8B8A8_UNORM;
    for (i = 0; i < nf; i++)
        if (fmts[i].format == VK_FORMAT_R8G8B8A8_UNORM || fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) {
            s_sc_format = fmts[i].format;
            ci.imageColorSpace = fmts[i].colorSpace;
            break;
        }
    if (i == nf && nf) ci.imageColorSpace = fmts[0].colorSpace;
    s_sc_extent = caps.currentExtent;
    if (s_sc_extent.width == 0xFFFFFFFFu) {
#ifdef __ANDROID__
        s_sc_extent.width = (uint32_t)ANativeWindow_getWidth((ANativeWindow *)s_win);
        s_sc_extent.height = (uint32_t)ANativeWindow_getHeight((ANativeWindow *)s_win);
#else
        int dw = 0, dh = 0;
        vkr_desktop_window_size(s_win, &dw, &dh);   /* Wayland leaves the size to the app */
        s_sc_extent.width = dw > 0 ? (uint32_t)dw : 1280;
        s_sc_extent.height = dh > 0 ? (uint32_t)dh : 720;
        if (s_sc_extent.width < caps.minImageExtent.width) s_sc_extent.width = caps.minImageExtent.width;
        if (s_sc_extent.height < caps.minImageExtent.height) s_sc_extent.height = caps.minImageExtent.height;
        if (caps.maxImageExtent.width && s_sc_extent.width > caps.maxImageExtent.width) s_sc_extent.width = caps.maxImageExtent.width;
        if (caps.maxImageExtent.height && s_sc_extent.height > caps.maxImageExtent.height) s_sc_extent.height = caps.maxImageExtent.height;
#endif
    }
    if (!s_sc_extent.width || !s_sc_extent.height) return 0;   /* minimised */
#ifdef __ANDROID__
    {   /* VKR_SC_HEIGHT (default 480 x RECOMP_GPU_SCALE; 0 = the window's own size): the swapchain at the game's
         * height, the window's shape. The display hardware scales it to the window, so the frame is copied as it
         * is instead of drawn up to the screen size first (that pass was 13-24% of the GPU's frame on the
         * Adreno 619 and Mali-G57, 2026-12-11). */
        const char *e = getenv("VKR_SC_HEIGHT"), *sc = getenv("RECOMP_GPU_SCALE");
        long want = e ? strtol(e, NULL, 10) : 480L * (sc && atoi(sc) > 1 ? atoi(sc) : 1);
        if (want > 0 && (uint32_t)want < s_sc_extent.height) {
            uint32_t w = (uint32_t)(((uint64_t)s_sc_extent.width * (uint64_t)want + s_sc_extent.height / 2) /
                                    s_sc_extent.height);
            uint32_t h = (uint32_t)want;
            if (w < caps.minImageExtent.width) w = caps.minImageExtent.width;
            if (h < caps.minImageExtent.height) h = caps.minImageExtent.height;
            if (w && h) { s_sc_extent.width = w; s_sc_extent.height = h; }
        }
    }
#endif
    ci.surface = s_surface;
    ci.minImageCount = caps.minImageCount + 1 < 3 ? 3 : caps.minImageCount + 1;
    if (caps.maxImageCount && ci.minImageCount > caps.maxImageCount) ci.minImageCount = caps.maxImageCount;
    ci.imageFormat = s_sc_format;
    ci.imageExtent = s_sc_extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    /* identity: the compositor rotates if the panel's natural orientation differs */
    ci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                          ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
    ci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
                            ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    ci.clipped = VK_TRUE;
    if (vkCreateSwapchainKHR(vkr.dev, &ci, NULL, &s_sc) != VK_SUCCESS) {
        OUT_LOG("cannot create the swapchain\n");
        s_sc = VK_NULL_HANDLE;
        return 0;
    }
    n = MAX_SC;
    vkGetSwapchainImagesKHR(vkr.dev, s_sc, &n, s_sc_img);
    s_sc_n = n;
    for (i = 0; i < MAX_SC; i++) {
        vkCreateSemaphore(vkr.dev, &sci, NULL, &s_acquired[i]);
        vkCreateSemaphore(vkr.dev, &sci, NULL, &s_rendered[i]);
    }
    OUT_LOG("window %ux%u, %u images, format %d\n", s_sc_extent.width, s_sc_extent.height, s_sc_n, (int)s_sc_format);
    return 1;
}

/* the window as the app last set it; 1 when there is a swapchain to present to */
static int window_ready(void)
{
    void *w;
    int changed;
    if (!vkr.has_window) return 0;
    pthread_mutex_lock(&s_win_lock);
    w = s_win_new;
    changed = s_win_changed;
    s_win_changed = 0;
    pthread_mutex_unlock(&s_win_lock);
    if (changed && w != s_win) destroy_surface();
    if (!w) return 0;
    if (!s_surface && !create_surface(w)) return 0;
    if (s_sc_broken) { destroy_swapchain(); s_sc_broken = 0; }
    if (!s_sc && !create_swapchain()) return 0;
    return 1;
}

/* the app's pictures over the frame (vk_overlay.h) */
__attribute__((weak)) int vkr_desktop_overlay(uint32_t sw, uint32_t sh, VkrOverlay *o, int max)
{
    (void)sw; (void)sh; (void)o; (void)max;
    return 0;
}
static VkrImage *s_ov_img[VKR_OVERLAY_MAX];

static void overlay_draw(VkCommandBuffer c, VkImage dst)
{
    VkrOverlay ov[VKR_OVERLAY_MAX];
    int n, k, r;
    memset(ov, 0, sizeof ov);
    n = vkr_desktop_overlay(s_sc_extent.width, s_sc_extent.height, ov, VKR_OVERLAY_MAX);
    for (k = 0; k < VKR_OVERLAY_MAX; k++) {
        VkrOverlay *o = &ov[k];
        VkrImage *im = s_ov_img[k];
        if (k >= n || !o->px || !o->w || !o->h) {
            if (im) { vkr_image_release(im); s_ov_img[k] = NULL; }
            continue;
        }
        if (im && (im->w != o->w || im->h != o->h)) { vkr_image_release(im); im = s_ov_img[k] = NULL; }
        if (!im) {
            im = s_ov_img[k] = vkr_image_create(o->w, o->h, 1, 1, VK_FORMAT_R8G8B8A8_UNORM, VKR_IMG_SAMPLED, 1);
            if (!im) continue;
            o->dirty = 1;
        }
        if (o->dirty) {
            vkr_image_upload(im, 0, 0, 0, 0, o->w, o->h, o->px, o->pitch);
            c = vkr_cmd();
        }
        {
            VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
            mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0,
                                 NULL, 0, NULL);
        }
        for (r = 0; r < (o->nrect ? o->nrect : 1); r++) {
            int32_t x0 = o->nrect ? o->rect[r][0] : 0, y0 = o->nrect ? o->rect[r][1] : 0;
            int32_t x1 = o->nrect ? o->rect[r][2] : (int32_t)o->w, y1 = o->nrect ? o->rect[r][3] : (int32_t)o->h;
            int32_t dx = o->x + x0, dy = o->y + y0;
            VkImageBlit b;
            /* inside the picture and the window */
            if (x0 < 0) x0 = 0;
            if (y0 < 0) y0 = 0;
            if (x1 > (int32_t)o->w) x1 = (int32_t)o->w;
            if (y1 > (int32_t)o->h) y1 = (int32_t)o->h;
            if (dx < 0) { x0 -= dx; dx = 0; }
            if (dy < 0) { y0 -= dy; dy = 0; }
            if (dx + (x1 - x0) > (int32_t)s_sc_extent.width) x1 = x0 + (int32_t)s_sc_extent.width - dx;
            if (dy + (y1 - y0) > (int32_t)s_sc_extent.height) y1 = y0 + (int32_t)s_sc_extent.height - dy;
            if (x1 <= x0 || y1 <= y0) continue;
            memset(&b, 0, sizeof b);
            b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
            b.srcOffsets[0].x = x0; b.srcOffsets[0].y = y0;
            b.srcOffsets[1].x = x1; b.srcOffsets[1].y = y1; b.srcOffsets[1].z = 1;
            b.dstOffsets[0].x = dx; b.dstOffsets[0].y = dy;
            b.dstOffsets[1].x = dx + (x1 - x0); b.dstOffsets[1].y = dy + (y1 - y0); b.dstOffsets[1].z = 1;
            vkCmdBlitImage(c, im->img, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b,
                           VK_FILTER_NEAREST);
        }
        im->busy = vkr_serial();
    }
}

static void sc_barrier(VkCommandBuffer c, VkImage img, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL,
                         1, &b);
}

/* A cutscene's letterbox bars zoomed out of the window (the PC's gpu_present_set_vzoom, settings.c): the middle
 * 1/z of the frame's height fills the window's. */
static volatile float s_vzoom = 1.0f;
void vkr_output_set_vzoom(float z) { s_vzoom = z >= 1.0f && z <= 2.0f ? z : 1.0f; }
/* Online with consoles (Xbox Live, XLink Kai): a picture wider than 16:9 shows only its middle 16:9, with bars at the
 * sides, so nobody sees more than a widescreen Xbox does (issue #48): the middle 1/z of the frame's width. */
static volatile float s_hcrop = 1.0f;
void vkr_output_set_hcrop(float z) { s_hcrop = z >= 1.0f && z <= 2.0f ? z : 1.0f; }

static int present_window(VkrImage *img, uint32_t w, uint32_t h)
{
    uint32_t idx, i = s_sem_i;
    VkResult r;
    VkCommandBuffer c;
    VkClearColorValue black;
    VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageBlit b;
    VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    float sx, sy, s;
    int32_t ow, oh, ox, oy;

    r = vkAcquireNextImageKHR(vkr.dev, s_sc, UINT64_MAX, s_acquired[i], VK_NULL_HANDLE, &idx);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) { s_sc_broken = 1; return 0; }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return 0;
    vkr_end_pass();
    c = vkr_cmd();
    sc_barrier(c, s_sc_img[idx], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    memset(&black, 0, sizeof black);
    black.float32[3] = 1.0f;
    vkCmdClearColorImage(c, s_sc_img[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
    sc_barrier(c, s_sc_img[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (!img) goto overlays;        /* vkr_output_idle: black with the app's pictures on it */
    /* fit, keeping the frame's shape (cropped across: the shape of its middle part) */
    sx = (float)s_sc_extent.width / ((float)w / s_hcrop);
    sy = (float)s_sc_extent.height / (float)h;
    s = sx < sy ? sx : sy;
    ow = (int32_t)((float)w / s_hcrop * s + 0.5f);
    oh = (int32_t)(h * s + 0.5f);
    ox = ((int32_t)s_sc_extent.width - ow) / 2;
    oy = ((int32_t)s_sc_extent.height - oh) / 2;
    memset(&b, 0, sizeof b);
    b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
    b.srcOffsets[1].x = (int32_t)w; b.srcOffsets[1].y = (int32_t)h; b.srcOffsets[1].z = 1;
    {
        float z = s_vzoom, hz = s_hcrop;
        if (hz > 1.0f) {
            int32_t cut = (int32_t)((float)w * (1.0f - 1.0f / hz) * 0.5f + 0.5f);
            b.srcOffsets[0].x = cut;
            b.srcOffsets[1].x = (int32_t)w - cut;
        }
        if (z > 1.0f) {
            int32_t cut = (int32_t)((float)h * (1.0f - 1.0f / z) * 0.5f + 0.5f);
            b.srcOffsets[0].y = cut;
            b.srcOffsets[1].y = (int32_t)h - cut;
        }
    }
    b.dstOffsets[0].x = ox; b.dstOffsets[0].y = oy;
    b.dstOffsets[1].x = ox + ow; b.dstOffsets[1].y = oy + oh; b.dstOffsets[1].z = 1;
    {
        VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL,
                             0, NULL);
    }
    vkCmdBlitImage(c, img->img, VK_IMAGE_LAYOUT_GENERAL, s_sc_img[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b,
                   VK_FILTER_LINEAR);
    img->busy = vkr_serial();
    sc_barrier(c, s_sc_img[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
overlays:
    overlay_draw(c, s_sc_img[idx]);
    c = vkr_cmd();
    sc_barrier(c, s_sc_img[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    vkr_submit_ex(s_acquired[i], VK_PIPELINE_STAGE_TRANSFER_BIT, s_rendered[i]);
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &s_rendered[i];
    pi.swapchainCount = 1;
    pi.pSwapchains = &s_sc;
    pi.pImageIndices = &idx;
    r = vkQueuePresentKHR(vkr.queue, &pi);
    /* SUBOPTIMAL: on Android an unrotated swapchain on a rotated display; the compositor rotates it, so keep it */
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) s_sc_broken = 1;
    s_sem_i = (s_sem_i + 1) % MAX_SC;
    return 1;
}

/* ======================================================================== */
/* PNG frames (headless)                                                    */
/* ======================================================================== */
static const char *s_dir;
static unsigned s_every = 30;
static int s_png_init;
typedef struct { VkrReadback rb; uint64_t frame; int pending; int bgra; } PngSlot;
static PngSlot s_png[2];

static uint32_t s_crc[256];
static uint32_t crc(uint32_t c, const uint8_t *p, size_t n)
{
    size_t i;
    if (!s_crc[1]) {
        uint32_t k, b, v;
        for (k = 0; k < 256; k++) { v = k; for (b = 0; b < 8; b++) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1; s_crc[k] = v; }
    }
    for (i = 0; i < n; i++) c = s_crc[(c ^ p[i]) & 255] ^ (c >> 8);
    return c;
}
static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t n)
{
    uint8_t h[8];
    uint32_t c;
    be32(h, n);
    memcpy(h + 4, type, 4);
    fwrite(h, 1, 8, f);
    if (n) fwrite(data, 1, n, f);
    c = crc(0xFFFFFFFFu, (const uint8_t *)type, 4);
    c = crc(c, data, n) ^ 0xFFFFFFFFu;
    be32(h, c);
    fwrite(h, 1, 4, f);
}

/* an uncompressed PNG (stored deflate blocks: no zlib needed); bgra: byte order B,G,R,A else R,G,B,A */
static int write_png(const char *path, const uint8_t *px, uint32_t pitch, uint32_t w, uint32_t h, int bgra)
{
    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    uint8_t ihdr[13];
    size_t raw_n = (size_t)(w * 3 + 1) * h, blocks = (raw_n + 65534) / 65535, z_n = 2 + raw_n + blocks * 5 + 4;
    uint8_t *raw = (uint8_t *)malloc(raw_n), *z = (uint8_t *)malloc(z_n), *o;
    uint32_t a = 1, b = 0, x, y;
    int ri = bgra ? 2 : 0, bi = bgra ? 0 : 2;
    size_t i, left;
    FILE *f;
    if (!raw || !z) { free(raw); free(z); return 0; }
    for (y = 0; y < h; y++) {
        uint8_t *r = raw + (size_t)y * (w * 3 + 1);
        const uint8_t *s = px + (size_t)y * pitch;
        r[0] = 0;
        for (x = 0; x < w; x++) { r[1 + x * 3] = s[x * 4 + ri]; r[2 + x * 3] = s[x * 4 + 1]; r[3 + x * 3] = s[x * 4 + bi]; }
    }
    o = z;
    *o++ = 0x78; *o++ = 0x01;
    for (i = 0, left = raw_n; left; ) {
        uint16_t n = (uint16_t)(left > 65535 ? 65535 : left);
        *o++ = left == n ? 1 : 0;
        *o++ = (uint8_t)n; *o++ = (uint8_t)(n >> 8);
        *o++ = (uint8_t)~n; *o++ = (uint8_t)(~n >> 8);
        memcpy(o, raw + i, n);
        o += n; i += n; left -= n;
    }
    for (i = 0; i < raw_n; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
    be32(o, (b << 16) | a);
    o += 4;
    f = fopen(path, "wb");
    if (f) {
        be32(ihdr, w); be32(ihdr + 4, h);
        ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = ihdr[11] = ihdr[12] = 0;
        fwrite(sig, 1, 8, f);
        chunk(f, "IHDR", ihdr, 13);
        chunk(f, "IDAT", z, (uint32_t)(o - z));
        chunk(f, "IEND", NULL, 0);
        fclose(f);
    }
    free(raw);
    free(z);
    return f != NULL;
}

static void png_drain(int wait)
{
    int i;
    for (i = 0; i < 2; i++) {
        PngSlot *p = &s_png[i];
        const uint8_t *px;
        char path[1024];
        if (!p->pending) continue;
        px = vkr_readback_map(&p->rb, !wait);
        if (!px) continue;
        snprintf(path, sizeof path, "%s/frame_%06llu.png", s_dir, (unsigned long long)p->frame);
        write_png(path, px, p->rb.pitch, p->rb.w, p->rb.h, p->bgra);
        p->pending = 0;
    }
}

static void png_frame(VkrImage *img, uint32_t w, uint32_t h)
{
    PngSlot *p;
    int i;
    if (!s_png_init) {
        s_png_init = 1;
        s_dir = getenv("H2_FRAME_DIR");
        if (s_dir && !*s_dir) s_dir = NULL;
        if (getenv("H2_FRAME_EVERY")) s_every = (unsigned)atoi(getenv("H2_FRAME_EVERY"));
        if (!s_every) s_every = 1;
        if (s_dir) {
            mkdir(s_dir, 0755);
            OUT_LOG("saving every %u%s frame to %s\n", s_every, s_every == 1 ? "st" : "th", s_dir);
        }
    }
    if (!s_dir) return;
    png_drain(0);
    if (s_frames % s_every) return;
    for (i = 0; i < 2 && s_png[i].pending; i++) {}
    if (i == 2) return;                             /* both still reading: skip this one */
    p = &s_png[i];
    if (vkr_format_bytes(img->format) != 4) return;
    if (!p->rb.buf || p->rb.size < (VkDeviceSize)w * h * 4) {
        vkr_readback_free(&p->rb);
        if (!vkr_readback_alloc(&p->rb, (VkDeviceSize)w * h * 4)) return;
    }
    vkr_readback_image(&p->rb, img, 0, 0, 0, 0, w, h);
    p->frame = s_frames;
    p->bgra = img->format == VK_FORMAT_B8G8R8A8_UNORM || img->format == VK_FORMAT_B8G8R8A8_SRGB;
    p->pending = 1;
}

/* ======================================================================== */
/* vk_output.h                                                              */
/* ======================================================================== */
int vkr_output_size(uint32_t *width, uint32_t *height)
{
    if (s_sc && s_sc_extent.width) {
        *width = s_sc_extent.width;
        *height = s_sc_extent.height;
        return 1;
    }
    return 0;
}

int vkr_output_ready(void) { return 1; }

static uint64_t s_last_frame_ms;

static uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

#if defined(__linux__) && !defined(__ANDROID__)
/* The Linux game (the toolkit's GPU-command thread, after each pass): while the game is held (the first-start shader
 * build, android/app_menu.c app_menu_hold) or its menu is open, and the game has sent no frame for 100 ms, the window
 * gets black with the app's pictures (the "PREPARING SHADERS" panel) about 20 times a second: a held game presents
 * nothing, and the panel would freeze (2026-12-15). */
int halo2_overlay_active(void);
void xbox_render_idle_tick(void)
{
    static uint64_t last;
    uint64_t now;
    if (!halo2_overlay_active() || !window_ready()) return;
    now = now_ms();
    if (now - s_last_frame_ms < 100 || now - last < 50) return;
    last = now;
    present_window(NULL, 0, 0);
    if (vkr_recorded()) vkr_submit();
}
#endif

int vkr_output_frame(VkrImage *img, uint32_t w, uint32_t h, uint64_t frame_id)
{
    (void)frame_id;
    if (!img || !w || !h) return 0;
    if (w > img->w) w = img->w;
    if (h > img->h) h = img->h;
    s_frames++;
    s_last_frame_ms = now_ms();
    if (window_ready()) {
        if (present_window(img, w, h)) return 1;
    }
    png_frame(img, w, h);
    return 1;
}
