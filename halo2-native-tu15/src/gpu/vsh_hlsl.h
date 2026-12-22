/* HLSL vertex shaders from NV2A vertex programs; see vsh_hlsl.c.
 * Adapted from Blood Wake's bw_vsh_hlsl.h (MIT; THIRD_PARTY_NOTICES.md). */
#ifndef GPU_VSH_HLSL_H
#define GPU_VSH_HLSL_H

#include <stddef.h>
#include <stdint.h>

#include "nv2a_backend_ext.h"   /* NV2A_XVS_*, nv2a_vsh_field */

/* The second constant buffer the vertex shader reads (register b1).
 * k is the program's c[0..191]. */
typedef struct {
    float k[192][4];
    float vsinfo[4];    /* aa scale x, aa scale y, near-plane clip on, near z */
    float foginfo[4];   /* fog enabled, fog mode (0x800..), param 0, param 1 */
    float zinfo[4];     /* SET_CLIP_MIN, SET_CLIP_MAX, cull on, w-buffer (screen w) */
    float wideinfo[4];  /* widescreen: 2D squeeze across (1 = off), this draw may be 2D, kind (1 marker, 2 zoom overlay), - */
    float viewinfo[4];  /* render target pixels across, down; zeta maximum; - (the w-buffer's screen-space depth) */
    float splitinfo[4]; /* widescreen, clip space (read by the geometry shader only): the point this view's 2D layer is
                         * squeezed about, the view's half width, the view's middle, -. 0, 1, 0 for the whole screen;
                         * a split-screen player's part otherwise (d3d11_backend.c view_columns) */
    float splitinfo2[4]; /* the view's middle row (clip y, up), -, -, - */
    float splitinfo3[4]; /* where Halo lays the HUD out in the view: in from its left, right (of 640), top, bottom (of 480) */
} GpuVshConsts;

/* gpu_vsh_hlsl flags. */
#define GPU_VSH_MULZERO 1u   /* mul/mad: anything times zero is zero (xemu) */

/* The geometry shader (entry point gs_main) that drops triangles with a
 * non-finite vertex, as the CPU path's clipper does. */
extern const char gpu_vsh_gs_hlsl[];

/* Write the vertex shader (entry point vs_main) for the `n` instructions at
 * `prog` (the last one FINAL). The inputs in `input_mask` arrive in
 * ascending order as attributes ATTR0, ATTR1, ...; conv (NULL: all floats)
 * gives each one's Nv2aXVsInput.conv, and the integer formats then arrive
 * raw and are converted as fetch_attr does. Returns the length, or 0 if it
 * did not fit. */
size_t gpu_vsh_hlsl(const uint32_t (*prog)[4], uint32_t n, uint32_t input_mask,
                    const uint8_t *conv, uint32_t flags, char *out, size_t cap);

/* Vulkan VKR_RZ=1 (vk_core.h vkr_rz): w-buffered depth goes out as 0.0009765625 over the depth word, which
 * the rasterizer interpolates exactly (it is linear on screen); set before the first shader. 0 elsewhere. */
extern int gpu_vsh_rz;

/* Halo 2's open-water grid (GitHub issue #32): its screen lookups (oT1, oT2) are screen positions divided by w at
 * each corner, with w = 1. Interpolated with perspective they bend across the far grid's long thin triangles: peaks of
 * the pier and the screen behind it showed in the water and moved with the camera (Outskirts, 2026-12-16). This
 * rewrites a water program's source so they are spread evenly across the screen (the pixel shader divides; marker
 * z = 4096, rc_hlsl.c). Returns the new source (malloc) and its length, or NULL when the program is not shaped so. */
char *gpu_vsh_water_even(const char *src, size_t len, size_t *out_len);

/* The same for the loose-debris program: adds the flashlight from c[188..191] (flash_debris.h). NULL: another program */
char *gpu_vsh_debris_light(const char *src, size_t len, size_t *out_len);

#endif
